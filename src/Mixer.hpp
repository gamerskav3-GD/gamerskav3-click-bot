#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// A decoded click: stereo float frames at the file's own sample rate.
struct Sample {
    std::vector<float> frames; // interleaved L R (left, right, left, right...)
    int rate = 48000;
    size_t length() const { return frames.size() / 2; }
};
using SamplePtr = std::shared_ptr<const Sample>;

// Own software mixer, like kittyaudio on PC: every click is a voice mixed into ONE
// low-latency Android (AAudio) stream. It never uses the game's sound channels,
// so fast spam can't steal slots from the level music (the music stays, the clicks queue up).
namespace mixer {
    bool start();                                              // open the stream (safe to call often, it will not mind)
    void stop();
    void play(SamplePtr sample, float volume, float speed, int64_t timeNs = 0); // add a click voice (timeNs = steady clock, 0 = now)
    int64_t nowNs();
    void cutAll();                                             // stop every click (noise keeps playing, it is a night owl)
    void setNoise(SamplePtr sample, float volume, float speed); // looping noise, null = stop
    void setSoftClip(bool on);                                 // smooth peaks instead of hard clipping
    void setBurst(int bursts);                                 // buffer size in device bursts (1 = lowest delay)
    std::string status();

    namespace detail { void render(float* out, int frames); void setRate(int rate); }
}
