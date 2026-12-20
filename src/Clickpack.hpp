#pragma once
#include <Geode/Geode.hpp>
#include <array>
#include <filesystem>
#include <vector>
#include "Mixer.hpp"

// Same order as ZCB: hard, regular, soft, micro (click then release). hard = "wow, I have not clicked in a while"
enum class ClickType { HardClick, HardRelease, Click, Release, SoftClick, SoftRelease, MicroClick, MicroRelease };

struct PlayerSounds {
    std::array<std::vector<SamplePtr>, 8> groups;

    void load(std::filesystem::path const& dir);
    void clear();
    bool empty() const;
    size_t count() const;
    SamplePtr pick(ClickType type) const;
};

struct Clickpack {
    // index: player (0, 1), then jump / left / right. think of it as a tiny spreadsheet
    std::array<std::array<PlayerSounds, 3>, 2> slots;
    SamplePtr noise;

    void load(std::filesystem::path const& dir);                 // "All" (the big one, it replaces everything)
    void loadSlot(std::filesystem::path const& dir, int target); // target 1..6 = Player1, Player2, Left1, Left2, Right1, Right2 (one slot, no drama)
    SamplePtr pick(ClickType type, bool player2, int button) const;
    bool hasPlatformer() const;
};
