#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <chrono>
#include "Clickpack.hpp"
#include "Mixer.hpp"
#include "Config.hpp"

using namespace geode::prelude;

static Clickpack s_pack;
struct Last { bool down = false; };
// Physical button state is always independent. Timing can optionally be shared by left/right.
static Last s_last[2][3];
static double s_lastTime[2][3] = {};
static bool s_hasLastTime[2][3] = {};
static auto s_levelStart = std::chrono::steady_clock::now(); // PC: level_start (real time since the level started/reset)
static double realElapsed() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - s_levelStart).count();
}

// GD handles every input of a frame back to back. Each queued input knows its physics step,
// so the clicks are spread by their real step spacing instead of all landing at once (no click pile-ups).
struct Pending { int button; bool push, p2; int step; };
static std::vector<Pending> s_pending;
static float s_stepDt = 1.f / 240.f;
static int64_t s_frameReal = 0, s_lastReal = 0;
static int s_frameStep = -1;

static int64_t clickTime(int button, bool down, bool p2) {
    int64_t real = mixer::nowNs();
    if (real - s_lastReal > 2'000'000) { s_frameReal = real; s_frameStep = -1; }
    s_lastReal = real;
    for (size_t i = 0; i < s_pending.size(); i++) {
        auto& p = s_pending[i];
        if (p.button != button || p.push != down || p.p2 != p2) continue;
        if (s_frameStep < 0) s_frameStep = p.step;
        double offset = std::clamp((p.step - s_frameStep) * static_cast<double>(s_stepDt), 0.0, 0.08);
        s_pending.erase(s_pending.begin() + i);
        return s_frameReal + static_cast<int64_t>(offset * 1e9);
    }
    return real;
}

std::filesystem::path packRoot() { return std::filesystem::path(Mod::get()->getConfigDir().string()) / "clickpacks"; }

int soundCount() {
    size_t total = 0;
    for (auto& p : s_pack.slots) for (auto& s : p) total += s.count();
    return static_cast<int>(total);
}

static float randomRange(float a, float b) {
    if (a > b) std::swap(a, b);
    return a + (b - a) * (utils::random::generate(0, 10001) / 10000.f);
}

void applyAudioConfig() {
    mixer::setSoftClip(g_config.softClip);
    mixer::setBurst(g_config.burst);
}

void updateNoise() {
    bool want = g_config.noise && s_pack.noise && (g_config.enabled || g_config.noiseAlways);
    if (!want) return mixer::setNoise(nullptr, 0.f, 1.f);
    applyAudioConfig();
    mixer::setNoise(s_pack.noise, g_config.noiseVolume, g_config.noiseSpeed);
}

void reloadPack() {
    std::error_code ec;
    std::filesystem::create_directories(packRoot() / "default", ec);
    mixer::setNoise(nullptr, 0.f, 1.f);
    mixer::cutAll();
    s_pack = Clickpack {};
    if (!g_config.pack.empty()) s_pack.load(packRoot() / g_config.pack);
    for (int i = 1; i <= 6; i++) {
        auto const& name = g_config.slotPack[i - 1];
        if (!name.empty()) s_pack.loadSlot(packRoot() / name, i);
    }
    applyAudioConfig();
    mixer::start();
    updateNoise();
}

// "All" replaces everything (like ZCB Live), the other targets only replace their own slot
void selectPack(std::string const& name) {
    auto& c = g_config;
    if (c.loadFor == 0) {
        c.pack = name;
        for (auto& s : c.slotPack) s.clear();
    }
    else c.slotPack[c.loadFor - 1] = name;
    c.save();
    reloadPack();
}

void unloadPack() {
    auto& c = g_config;
    if (c.loadFor == 0) {
        c.pack.clear();
        for (auto& s : c.slotPack) s.clear();
    }
    else c.slotPack[c.loadFor - 1].clear();
    c.save();
    reloadPack();
}

static void resetTimes() {
    for (auto& p : s_last) for (auto& l : p) l = {};
    for (auto& p : s_lastTime) for (auto& t : p) t = 0.0;
    for (auto& p : s_hasLastTime) for (auto& has : p) has = false;
    s_pending.clear();
    s_frameStep = -1;
    s_lastReal = 0;
    s_frameReal = 0;
    s_levelStart = std::chrono::steady_clock::now();
}

static void onAction(GJBaseGameLayer* layer, bool down, int button, bool isPlayer1) {
    auto& c = g_config;
    if (!c.enabled || button < 1 || button > 3 || soundCount() == 0) return;
    auto player = isPlayer1 ? layer->m_player1 : layer->m_player2;
    if (button != 1 && (!player || !player->m_isPlatformer)) return;

    int b = button - 1;
    // platformer buttons stay silent if the pack has no platformer sounds (unless forced). no sounds, no problem.
    if (b != 0 && !c.forcePlatformer && !s_pack.hasPlatformer()) return;

    auto playLayer = PlayLayer::get();
    int p = !isPlayer1 && playLayer && ((layer->m_levelSettings && layer->m_levelSettings->m_twoPlayerMode) || c.forceP2);
    // Physical state is per button; only the spam-strength clock may be shared.
    auto& state = s_last[p][b];
    if (state.down == down) return; // repeated state or unmatched release

    int timingSlot = b == 0 ? 0 : (c.decouple ? b : 1);
    double now = (c.gameTime && playLayer && playLayer->m_currentTime != 0.0)
        ? playLayer->m_currentTime : realElapsed();
    double gap = s_hasLastTime[p][timingSlot]
        ? std::abs(now - s_lastTime[p][timingSlot]) : std::max(0.0, now);

    // Always consume the transition, even when its sound is ignored or unavailable.
    state.down = down;
    s_lastTime[p][timingSlot] = now;
    s_hasLastTime[p][timingSlot] = true;
    // Consume the matching queued input even when its sound is ignored or missing.
    int64_t timestamp = clickTime(button, down, !isPlayer1);

    int strength = gap > c.hard ? 0 : gap > c.regular ? 1 : gap > c.soft ? 2 : 3;
    int type = strength * 2 + (down ? 0 : 1);
    if (c.ignored[type]) return;

    auto sample = s_pack.pick(static_cast<ClickType>(type), p, b);
    if (!sample) return;
    g_lastClicks.insert(g_lastClicks.begin(), { gap, type, p, b });
    if (g_lastClicks.size() > 10) g_lastClicks.pop_back();

    float volume = 1.f + randomRange(-c.volumeVar, c.volumeVar);
    if (c.spam && (down || c.spamReleases) && gap < c.spamTime) {
        volume -= std::min(static_cast<float>(c.spamTime - gap) * c.spamFactor, c.spamMax);
    }
    if (b != 0) volume *= c.platformerFactor;
    volume *= c.volume;

    if (c.cut && (down || c.cutByRelease)) mixer::cutAll();

    float speed = (c.pitchOn ? randomRange(c.pitchMin, c.pitchMax) : 1.f) * c.speed *
        (c.syncSpeed ? CCDirector::get()->getScheduler()->getTimeScale() : 1.f);
    mixer::play(std::move(sample), std::max(0.f, volume), speed, timestamp);
}

class $modify(GJBaseGameLayer) {
    void processQueuedButtons(float dt, bool clearInputQueue) {
        s_pending.clear();
        for (auto const& cmd : m_queuedButtons) {
            s_pending.push_back({ static_cast<int>(cmd.m_button), cmd.m_isPush, cmd.m_isPlayer2, cmd.m_step });
        }
        if (dt > 0.f) s_stepDt = dt;
        GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
    }
    // PC: clicks keep working after the player died (until the level resets). you can not stop the clicking.
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        bool wasDied = m_playerDied;
        m_playerDied = false;
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        // Keep the temporary "alive" state for queued input processing, but never erase
        // a death transition that the original implementation raised during this call.
        bool diedDuringCall = m_playerDied;
        m_playerDied = wasDied || diedDuringCall;
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (!g_config.altHook) onAction(this, down, button, isPlayer1); // before the game, like PC (sound first, game second)
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    bool init() {
        resetTimes(); // PC: on_init
        return GJBaseGameLayer::init();
    }
};

class $modify(PlayerObject) {
    bool pushButton(PlayerButton button) {
        auto layer = PlayLayer::get();
        if (g_config.altHook && layer && (this == layer->m_player1 || this == layer->m_player2))
            onAction(layer, true, static_cast<int>(button), this == layer->m_player1);
        return PlayerObject::pushButton(button);
    }
    bool releaseButton(PlayerButton button) {
        auto layer = PlayLayer::get();
        if (g_config.altHook && layer && (this == layer->m_player1 || this == layer->m_player2))
            onAction(layer, false, static_cast<int>(button), this == layer->m_player1);
        return PlayerObject::releaseButton(button);
    }
};

class $modify(PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        resetTimes();
        if (!PlayLayer::init(level, dontCreateObjects)) return false;
        if (soundCount() == 0) reloadPack();
        else updateNoise();
        return true;
    }
    void resetLevel() {
        resetTimes();
        PlayLayer::resetLevel();
    }
    void onQuit() {
        resetTimes(); // PC: on_exit (the noise keeps playing in menus, like on PC)
        PlayLayer::onQuit();
    }
};

$on_mod(Loaded) {
    g_config.load();
}
