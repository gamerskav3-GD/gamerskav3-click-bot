#pragma once
#include <Geode/Geode.hpp>
#include <array>
#include <algorithm>
#include <cmath>

struct Config {
    bool enabled = true, pitchOn = true, spam = true, spamReleases = false;
    bool noise = false, noiseAlways = false, cut = false, cutByRelease = false, forceP2 = false;
    bool syncSpeed = false, decouple = false, gameTime = false, altHook = false, forcePlatformer = false;
    float volume = 1.f, volumeVar = 0.2f, noiseVolume = 1.f, noiseSpeed = 1.f, platformerFactor = 1.f;
    float pitchMin = 0.98f, pitchMax = 1.02f, speed = 1.f;
    float hard = 2.f, regular = 0.15f, soft = 0.025f;
    float spamTime = 0.3f, spamFactor = 1.3f, spamMax = 0.6f;
    bool ignored[8] = {};
    bool softClip = false;
    int burst = 2;
    int loadFor = 0;   // "Select clickpack for": 0 All, 1 Player1, 2 Player2, 3 Left1, 4 Left2, 5 Right1, 6 Right2 (yes the order is weird, ask the PC version)
    std::array<std::string, 6> slotPack; // pack chosen for each of Player1..Right2 (empty = nobody home)
    int toast = 0;     // 0 always visible, 1 visible in menu, 2 never visible (for people who hate popups)
    std::string pack = "default";

    template <class F> void each(F&& f) {
        f("enabled", enabled); f("pitch", pitchOn); f("spam", spam); f("spam-releases", spamReleases);
        f("noise", noise); f("noise-always", noiseAlways); f("cut", cut); f("cut-release", cutByRelease);
        f("force-p2", forceP2); f("decouple", decouple); f("game-time", gameTime);
        f("alt-hook", altHook); f("sync-speed", syncSpeed); f("force-platformer", forcePlatformer);
        f("volume", volume); f("volume-var", volumeVar); f("noise-volume", noiseVolume);
        f("noise-speed", noiseSpeed); f("platformer-volume", platformerFactor);
        f("pitch-min", pitchMin); f("pitch-max", pitchMax); f("speed", speed);
        f("hard", hard); f("regular", regular); f("soft", soft);
        f("spam-time", spamTime); f("spam-factor", spamFactor); f("spam-max", spamMax);
        static constexpr char const* keys[] = { "i0", "i1", "i2", "i3", "i4", "i5", "i6", "i7" };
        for (int i = 0; i < 8; i++) f(keys[i], ignored[i]);
        f("pack", pack); f("soft-clip", softClip); f("burst", burst);
        f("load-for", loadFor); f("toast", toast);
        static constexpr char const* packKeys[] = { "pack-p1", "pack-p2", "pack-l1", "pack-l2", "pack-r1", "pack-r2" };
        for (int i = 0; i < 6; i++) f(packKeys[i], slotPack[i]);
    }
    // prefix "" = live config, "profile.<name>." = a named profile (aka a save slot)
    void sanitize() {
        auto clampFloat = [](float& value, float fallback, float low, float high) {
            if (!std::isfinite(value)) value = fallback;
            value = std::clamp(value, low, high);
        };
        clampFloat(volume, 1.f, 0.f, 5.f);
        clampFloat(volumeVar, 0.2f, 0.f, 1.f);
        clampFloat(noiseVolume, 1.f, 0.f, 5.f);
        clampFloat(noiseSpeed, 1.f, 0.01f, 3.f);
        clampFloat(platformerFactor, 1.f, 0.f, 2.f);
        clampFloat(pitchMin, 0.98f, 0.01f, 2.f);
        clampFloat(pitchMax, 1.02f, 0.01f, 2.f);
        if (pitchMin > pitchMax) std::swap(pitchMin, pitchMax);
        clampFloat(speed, 1.f, 0.01f, 3.f);
        clampFloat(hard, 2.f, 0.f, 10.f);
        clampFloat(regular, 0.15f, 0.f, 1.f);
        clampFloat(soft, 0.025f, 0.f, 0.2f);
        clampFloat(spamTime, 0.3f, 0.f, 1.f);
        clampFloat(spamFactor, 1.3f, 0.f, 5.f);
        clampFloat(spamMax, 0.6f, 0.f, 2.f);
        burst = std::clamp(burst, 1, 8);
        loadFor = std::clamp(loadFor, 0, 6);
        toast = std::clamp(toast, 0, 2);

        auto cleanName = [](std::string& name) {
            name.erase(std::remove_if(name.begin(), name.end(), [](unsigned char c) {
                return c == '/' || c == '\\' || c == ':' || c == '\0';
            }), name.end());
            if (name == "." || name == "..") name.clear();
            if (name.size() > 80) name.resize(80);
        };
        cleanName(pack);
        for (auto& name : slotPack) cleanName(name);
    }
    void load(std::string const& prefix = "") {
        each([&](char const* key, auto& v) { v = geode::Mod::get()->getSavedValue(prefix + key, v); });
        sanitize();
    }
    void save(std::string const& prefix = "") {
        sanitize();
        each([&](char const* key, auto& v) { geode::Mod::get()->setSavedValue(prefix + key, v); });
    }
};

inline Config g_config;

std::filesystem::path packRoot();
void reloadPack();
int soundCount();
void updateNoise();
void drawClickpackDb();
struct LastClick { double gap; int type; int player, button; };
inline std::vector<LastClick> g_lastClicks;
void applyAudioConfig();
void selectPack(std::string const& name);  // applies a pack to whatever "Select clickpack for" says. the menu's favorite helper
void unloadPack();
void showToast(std::string const& text, geode::NotificationIcon icon);
