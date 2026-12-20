#include "Mixer.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <array>
#include <limits>

#if defined(__ANDROID__) && !defined(MIXER_TEST)
#include <aaudio/AAudio.h>
#include <dlfcn.h>
#define MIXER_AAUDIO 1
#endif

namespace {
    struct Cmd {
        enum Type { Play, Cut, Noise } type = Play;
        SamplePtr sample;
        float volume = 1.f, speed = 1.f;
        int64_t timeNs = 0;
    };

    struct Voice {
        SamplePtr sample;
        double pos = 0, step = 1;
        float volume = 1.f;
        int delay = 0;
        bool noise = false, active = false;
    };

    constexpr size_t kRing = 512, kMaxVoices = 256, kRetired = 1024;
    Cmd g_ring[kRing];
    std::atomic<size_t> g_head { 0 }, g_tail { 0 };
    std::array<Voice, kMaxVoices> g_voices {};
    std::array<SamplePtr, kRetired> g_retired {};
    std::atomic<size_t> g_retiredHead { 0 }, g_retiredTail { 0 };
    std::atomic<bool> g_softClip { false };
    std::atomic<int> g_rate { 48000 }, g_burstMul { 2 }, g_bufferFrames { 0 }, g_burstFrames { 0 };
    std::atomic<bool> g_exclusive { false };
    int64_t g_prevCb = 0;

    void push(Cmd&& cmd) {
        size_t h = g_head.load(std::memory_order_relaxed);
        size_t next = (h + 1) % kRing;
        if (next == g_tail.load(std::memory_order_acquire)) return; // full: drop (sorry, the queue is not a bottomless pit)
        g_ring[h] = std::move(cmd);
        g_head.store(next, std::memory_order_release);
    }

    void collectRetired() {
        size_t tail = g_retiredTail.load(std::memory_order_relaxed);
        size_t head = g_retiredHead.load(std::memory_order_acquire);
        while (tail != head) {
            g_retired[tail].reset();
            tail = (tail + 1) % kRetired;
        }
        g_retiredTail.store(tail, std::memory_order_release);
    }

    bool retireSample(SamplePtr& sample) {
        if (!sample) return true;
        size_t head = g_retiredHead.load(std::memory_order_relaxed);
        size_t next = (head + 1) % kRetired;
        if (next == g_retiredTail.load(std::memory_order_acquire)) return false;
        g_retired[head] = std::move(sample);
        g_retiredHead.store(next, std::memory_order_release);
        return true;
    }

    void retireVoice(Voice& voice) {
        voice.active = false;
        retireSample(voice.sample);
    }

    Voice* findFreeVoice() {
        for (auto& voice : g_voices) {
            if (!voice.active && !voice.sample) return &voice;
        }
        return nullptr;
    }

    double stepFor(Sample const& s, float speed) {
        return static_cast<double>(s.rate) / std::max(1, g_rate.load()) * std::max(0.01f, speed);
    }
}

int64_t mixer::nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void mixer::detail::setRate(int rate) { g_rate = std::max(1, rate); }

void mixer::detail::render(float* out, int n) {
    if (!out || n <= 0) return;
    std::fill(out, out + static_cast<size_t>(n) * 2, 0.f);
    int rate = std::max(1, g_rate.load(std::memory_order_relaxed));
    int64_t t = mixer::nowNs();
    int64_t prev = g_prevCb ? g_prevCb : t - static_cast<int64_t>(1e9 * n / rate);
    g_prevCb = t;

    size_t tail = g_tail.load(std::memory_order_relaxed);
    size_t head = g_head.load(std::memory_order_acquire);
    while (tail != head) {
        Cmd& c = g_ring[tail];
        if (c.type == Cmd::Cut) {
            for (auto& voice : g_voices) if (voice.active && !voice.noise) retireVoice(voice);
        }
        else if (c.type == Cmd::Noise) {
            Voice* old = nullptr;
            for (auto& voice : g_voices) if (voice.active && voice.noise) old = &voice;
            if (!c.sample) {
                if (old) retireVoice(*old);
            }
            else if (old && old->sample == c.sample) {
                old->volume = c.volume;
                old->step = stepFor(*c.sample, c.speed);
            }
            else {
                if (old) retireVoice(*old);
                if (auto* voice = findFreeVoice()) {
                    voice->sample = std::move(c.sample);
                    voice->volume = c.volume;
                    voice->step = stepFor(*voice->sample, c.speed);
                    voice->pos = 0;
                    voice->delay = 0;
                    voice->noise = true;
                    voice->active = true;
                }
            }
        }
        else if (c.sample && c.sample->length() > 1) {
            if (auto* voice = findFreeVoice()) {
                voice->sample = std::move(c.sample);
                voice->volume = c.volume;
                voice->step = stepFor(*voice->sample, c.speed);
                voice->pos = 0;
                voice->noise = false;
                voice->active = true;
                double offset = std::max<int64_t>(0, c.timeNs - prev) * 1e-9 * rate;
                voice->delay = std::clamp(static_cast<int>(offset), 0, rate / 5);
            }
        }
        retireSample(c.sample);
        tail = (tail + 1) % kRing;
    }
    g_tail.store(tail, std::memory_order_release);

    for (auto& voice : g_voices) {
        if (!voice.active && voice.sample) retireSample(voice.sample);
        if (!voice.active || !voice.sample) continue;

        float const* d = voice.sample->frames.data();
        size_t len = voice.sample->length();
        if (len == 0) { retireVoice(voice); continue; }
        if (voice.delay >= n) { voice.delay -= n; continue; }
        for (int i = voice.delay; i < n; i++) {
            size_t idx = static_cast<size_t>(voice.pos);
            if (idx >= len) {
                if (!voice.noise) { retireVoice(voice); break; }
                voice.pos = std::fmod(voice.pos, static_cast<double>(len));
                idx = static_cast<size_t>(voice.pos);
            }
            size_t nxt = idx + 1 < len ? idx + 1 : (voice.noise ? 0 : idx);
            float f = static_cast<float>(voice.pos - static_cast<double>(idx));
            out[i * 2] += (d[idx * 2] + (d[nxt * 2] - d[idx * 2]) * f) * voice.volume;
            out[i * 2 + 1] += (d[idx * 2 + 1] + (d[nxt * 2 + 1] - d[idx * 2 + 1]) * f) * voice.volume;
            voice.pos += voice.step;
        }
        voice.delay = 0;
        if (voice.active && !voice.noise && static_cast<size_t>(voice.pos) >= len) retireVoice(voice);
    }

    bool soft = g_softClip.load(std::memory_order_relaxed);
    for (int i = 0; i < n * 2; i++) out[i] = soft ? std::tanh(out[i]) : std::clamp(out[i], -1.f, 1.f);
}

void mixer::play(SamplePtr sample, float volume, float speed, int64_t timeNs) {
    if (!sample) return;
    collectRetired();
    if (!std::isfinite(volume)) volume = 0.f;
    if (!std::isfinite(speed)) speed = 1.f;
    volume = std::clamp(volume, 0.f, 10.f);
    speed = std::clamp(speed, 0.01f, 8.f);
    start();
    Cmd c; c.type = Cmd::Play; c.sample = std::move(sample); c.volume = volume; c.speed = speed; c.timeNs = timeNs ? timeNs : nowNs();
    push(std::move(c));
}

void mixer::cutAll() {
    collectRetired();
    Cmd c; c.type = Cmd::Cut; push(std::move(c));
}

void mixer::setNoise(SamplePtr sample, float volume, float speed) {
    collectRetired();
    if (!std::isfinite(volume)) volume = 0.f;
    if (!std::isfinite(speed)) speed = 1.f;
    volume = std::clamp(volume, 0.f, 10.f);
    speed = std::clamp(speed, 0.01f, 8.f);
    if (sample) start();
    Cmd c; c.type = Cmd::Noise; c.sample = std::move(sample); c.volume = volume; c.speed = speed;
    push(std::move(c));
}

void mixer::setSoftClip(bool on) { g_softClip = on; }

#ifdef MIXER_AAUDIO
namespace {
    using CreateBuilder = aaudio_result_t (*)(AAudioStreamBuilder**);
    using BuilderSetInt = void (*)(AAudioStreamBuilder*, int32_t);
    using BuilderSetData = void (*)(AAudioStreamBuilder*, AAudioStream_dataCallback, void*);
    using BuilderSetErr = void (*)(AAudioStreamBuilder*, AAudioStream_errorCallback, void*);
    using BuilderOpen = aaudio_result_t (*)(AAudioStreamBuilder*, AAudioStream**);
    using BuilderDelete = aaudio_result_t (*)(AAudioStreamBuilder*);
    using StreamCall = aaudio_result_t (*)(AAudioStream*);
    using StreamGet = int32_t (*)(AAudioStream*);
    using StreamSetBuf = int32_t (*)(AAudioStream*, int32_t);

    struct Api {
        CreateBuilder create = nullptr; BuilderSetInt setDirection = nullptr, setPerf = nullptr, setShare = nullptr,
            setFormat = nullptr, setChannels = nullptr;
        BuilderSetData setData = nullptr; BuilderSetErr setErr = nullptr; BuilderOpen open = nullptr;
        BuilderDelete del = nullptr; StreamCall start = nullptr, stop = nullptr, close = nullptr;
        StreamGet getRate = nullptr, getBurst = nullptr; StreamSetBuf setBuf = nullptr;
        bool ok = false;
    } g_api;

    AAudioStream* g_stream = nullptr;
    std::atomic<bool> g_dead { false };

    void loadApi() {
        static bool tried = false;
        if (tried) return;
        tried = true;
        void* lib = dlopen("libaaudio.so", RTLD_NOW);
        if (!lib) return;
        auto sym = [&](char const* name) { return dlsym(lib, name); };
        g_api.create = (CreateBuilder)sym("AAudio_createStreamBuilder");
        g_api.setDirection = (BuilderSetInt)sym("AAudioStreamBuilder_setDirection");
        g_api.setPerf = (BuilderSetInt)sym("AAudioStreamBuilder_setPerformanceMode");
        g_api.setShare = (BuilderSetInt)sym("AAudioStreamBuilder_setSharingMode");
        g_api.setFormat = (BuilderSetInt)sym("AAudioStreamBuilder_setFormat");
        g_api.setChannels = (BuilderSetInt)sym("AAudioStreamBuilder_setChannelCount");
        g_api.setData = (BuilderSetData)sym("AAudioStreamBuilder_setDataCallback");
        g_api.setErr = (BuilderSetErr)sym("AAudioStreamBuilder_setErrorCallback");
        g_api.open = (BuilderOpen)sym("AAudioStreamBuilder_openStream");
        g_api.del = (BuilderDelete)sym("AAudioStreamBuilder_delete");
        g_api.start = (StreamCall)sym("AAudioStream_requestStart");
        g_api.stop = (StreamCall)sym("AAudioStream_requestStop");
        g_api.close = (StreamCall)sym("AAudioStream_close");
        g_api.getRate = (StreamGet)sym("AAudioStream_getSampleRate");
        g_api.getBurst = (StreamGet)sym("AAudioStream_getFramesPerBurst");
        g_api.setBuf = (StreamSetBuf)sym("AAudioStream_setBufferSizeInFrames");
        g_api.ok = g_api.create && g_api.setDirection && g_api.setPerf && g_api.setShare && g_api.setFormat &&
            g_api.setChannels && g_api.setData && g_api.setErr && g_api.open && g_api.del && g_api.start &&
            g_api.stop && g_api.close && g_api.getRate && g_api.getBurst && g_api.setBuf;
    }

    aaudio_data_callback_result_t onData(AAudioStream*, void*, void* data, int32_t frames) {
        mixer::detail::render(static_cast<float*>(data), frames);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    void onError(AAudioStream*, void*, aaudio_result_t) { g_dead = true; }

    void applyBurst() {
        if (!g_stream) return;
        int burst = g_burstFrames.load();
        g_bufferFrames = g_api.setBuf(g_stream, burst * std::max(1, g_burstMul.load()));
    }
}

bool mixer::start() {
    collectRetired();
    loadApi();
    if (!g_api.ok) return false;
    if (g_stream && !g_dead) return true;
    stop();
    g_dead = false;
    g_prevCb = 0;
    for (int sharing : { AAUDIO_SHARING_MODE_EXCLUSIVE, AAUDIO_SHARING_MODE_SHARED }) {
        AAudioStreamBuilder* b = nullptr;
        if (g_api.create(&b) != AAUDIO_OK) return false;
        g_api.setDirection(b, AAUDIO_DIRECTION_OUTPUT);
        g_api.setPerf(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        g_api.setShare(b, sharing);
        g_api.setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
        g_api.setChannels(b, 2);
        g_api.setData(b, onData, nullptr);
        g_api.setErr(b, onError, nullptr);
        auto result = g_api.open(b, &g_stream);
        g_api.del(b);
        if (result == AAUDIO_OK) {
            g_exclusive = sharing == AAUDIO_SHARING_MODE_EXCLUSIVE;
            break;
        }
        g_stream = nullptr;
    }
    if (!g_stream) return false;
    g_rate = g_api.getRate(g_stream);
    g_burstFrames = std::max(1, g_api.getBurst(g_stream));
    applyBurst();
    auto started = g_api.start(g_stream);
    if (started != AAUDIO_OK) {
        g_api.close(g_stream);
        g_stream = nullptr;
        return false;
    }
    return true;
}

void mixer::stop() {
    if (!g_stream) return;
    g_api.stop(g_stream);
    g_api.close(g_stream);
    g_stream = nullptr;
}

void mixer::setBurst(int bursts) {
    g_burstMul = std::clamp(bursts, 1, 8);
    applyBurst();
}

std::string mixer::status() {
    if (!g_stream) return "Audio output: not started yet (starts with your first click)";
    int rate = std::max(1, g_rate.load());
    return std::string("AAudio ") + (g_exclusive ? "exclusive" : "shared") + ", " + std::to_string(rate) + " Hz, buffer " +
        std::to_string(g_bufferFrames.load()) + " frames (" + std::to_string(g_bufferFrames.load() * 1000.0 / rate).substr(0, 4) + " ms)";
}
#else
bool mixer::start() { return false; }
void mixer::stop() {}
void mixer::setBurst(int bursts) { g_burstMul = std::clamp(bursts, 1, 8); }
std::string mixer::status() { return "Audio output unavailable on this platform"; }
#endif
