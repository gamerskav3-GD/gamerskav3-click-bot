#include "Clickpack.hpp"
#include <cctype>
#include <cstdint>
#include <cstring>
#include <cmath>

using namespace geode::prelude;
namespace fs = std::filesystem;

static std::string pathToUtf8(fs::path const& path) {
    auto value = path.u8string();
    return std::string(reinterpret_cast<char const*>(value.data()), value.size());
}

// "soft_clicks", "Soft Click" -> "softclick" (we are not picky about folder names, ZCB packs are chaos)
static std::string normalize(fs::path const& path) {
    std::string out;
    for (unsigned char c : pathToUtf8(path.filename())) {
        if (std::isalpha(c)) out += static_cast<char>(std::tolower(c));
    }
    if (!out.empty() && out.back() == 's') out.pop_back();
    return out;
}

// turns any audio file into plain float stereo frames. FMOD only decodes here, it never plays anything (we have our own mixer, thank you)
static SamplePtr decode(fs::path const& path) {
    auto system = FMODAudioEngine::sharedEngine()->m_system;
    FMOD::Sound* snd = nullptr;
    auto pathString = pathToUtf8(path);
    if (system->createSound(pathString.c_str(), FMOD_CREATESAMPLE | FMOD_LOOP_OFF, nullptr, &snd) != FMOD_OK || !snd) return nullptr;

    FMOD_SOUND_TYPE type;
    FMOD_SOUND_FORMAT format;
    int channels = 0, bits = 0;
    float freq = 48000.f;
    unsigned int frames = 0, bytes = 0;
    if (snd->getFormat(&type, &format, &channels, &bits) != FMOD_OK ||
        snd->getDefaults(&freq, nullptr) != FMOD_OK ||
        snd->getLength(&frames, FMOD_TIMEUNIT_PCM) != FMOD_OK ||
        snd->getLength(&bytes, FMOD_TIMEUNIT_PCMBYTES) != FMOD_OK) {
        snd->release();
        return nullptr;
    }
    static_cast<void>(type);
    static_cast<void>(bits);
    if (channels < 1 || channels > 32 || frames == 0 || frames > 20'000'000u ||
        bytes == 0 || !std::isfinite(freq) || freq <= 0.f) {
        snd->release();
        return nullptr;
    }

    void *p1 = nullptr, *p2 = nullptr;
    unsigned int l1 = 0, l2 = 0;
    if (snd->lock(0, bytes, &p1, &p2, &l1, &l2) != FMOD_OK ||
        (!p1 && l1 != 0) || (!p2 && l2 != 0) || (static_cast<uint64_t>(l1) + static_cast<uint64_t>(l2) == 0)) {
        snd->release();
        return nullptr;
    }

    auto out = std::make_shared<Sample>();
    out->rate = static_cast<int>(freq);
    out->frames.resize(static_cast<size_t>(frames) * 2);
    auto const* raw1 = static_cast<unsigned char const*>(p1);
    auto const* raw2 = static_cast<unsigned char const*>(p2);
    const size_t available = static_cast<size_t>(l1) + static_cast<size_t>(l2);
    auto byteAt = [&](size_t offset) -> unsigned char {
        if (offset >= available) return 0;
        return offset < l1 ? raw1[offset] : raw2[offset - l1];
    };
    auto read = [&](size_t i) -> float {
        switch (format) {
            case FMOD_SOUND_FORMAT_PCM8:
                return i < available ? static_cast<int8_t>(byteAt(i)) / 128.f : 0.f;
            case FMOD_SOUND_FORMAT_PCM16: {
                size_t off = i * 2;
                if (off + 1 >= available) return 0.f;
                uint16_t bits = static_cast<uint16_t>(byteAt(off)) |
                    (static_cast<uint16_t>(byteAt(off + 1)) << 8);
                return static_cast<int16_t>(bits) / 32768.f;
            }
            case FMOD_SOUND_FORMAT_PCM24: {
                size_t off = i * 3;
                if (off + 2 >= available) return 0.f;
                uint32_t bits = static_cast<uint32_t>(byteAt(off)) |
                    (static_cast<uint32_t>(byteAt(off + 1)) << 8) |
                    (static_cast<uint32_t>(byteAt(off + 2)) << 16);
                int32_t value = (bits & 0x00800000u)
                    ? static_cast<int32_t>(bits) - 0x01000000
                    : static_cast<int32_t>(bits);
                return static_cast<float>(value) / 8388608.f;
            }
            case FMOD_SOUND_FORMAT_PCM32: {
                size_t off = i * 4;
                if (off + 3 >= available) return 0.f;
                uint32_t bits = static_cast<uint32_t>(byteAt(off)) |
                    (static_cast<uint32_t>(byteAt(off + 1)) << 8) |
                    (static_cast<uint32_t>(byteAt(off + 2)) << 16) |
                    (static_cast<uint32_t>(byteAt(off + 3)) << 24);
                int32_t value;
                std::memcpy(&value, &bits, sizeof(value));
                return static_cast<float>(static_cast<double>(value) / 2147483648.0);
            }
            case FMOD_SOUND_FORMAT_PCMFLOAT: {
                size_t off = i * 4;
                if (off + 3 >= available) return 0.f;
                uint32_t bits = static_cast<uint32_t>(byteAt(off)) |
                    (static_cast<uint32_t>(byteAt(off + 1)) << 8) |
                    (static_cast<uint32_t>(byteAt(off + 2)) << 16) |
                    (static_cast<uint32_t>(byteAt(off + 3)) << 24);
                float value;
                std::memcpy(&value, &bits, sizeof(value));
                return std::isfinite(value) ? value : 0.f;
            }
            default: return 0.f;
        }
    };
    for (size_t f = 0; f < frames; f++) {
        float left = read(f * channels);
        float right = channels > 1 ? read(f * channels + 1) : left;
        out->frames[f * 2] = left;
        out->frames[f * 2 + 1] = right;
    }
    snd->unlock(p1, p2, l1, l2);
    snd->release();
    return out;
}

static void loadFiles(fs::path const& dir, std::vector<SamplePtr>& out) {
    std::error_code ec;
    for (auto const& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (auto sample = decode(entry.path())) out.push_back(std::move(sample));
        else log::warn("Could not load {}", pathToUtf8(entry.path()));
    }
}

void PlayerSounds::load(fs::path const& dir) {
    static constexpr std::array<char const*, 8> names = {
        "hardclick", "hardrelease", "click", "release",
        "softclick", "softrelease", "microclick", "microrelease"
    };
    std::error_code ec;
    for (auto const& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_directory(ec)) continue;
        auto name = normalize(entry.path());
        for (size_t i = 0; i < names.size(); i++) {
            if (name == names[i]) loadFiles(entry.path(), groups[i]);
        }
    }
}

void PlayerSounds::clear() {
    for (auto& group : groups) group.clear();
}

bool PlayerSounds::empty() const {
    for (auto const& group : groups) {
        if (!group.empty()) return false;
    }
    return true;
}

size_t PlayerSounds::count() const {
    size_t total = 0;
    for (auto const& group : groups) total += group.size();
    return total;
}

// same order as ZCB Live's ClickType::preferred(): same direction first (strength order per type),
// then the other direction in the same strength order. copied the homework, but from the best student
SamplePtr PlayerSounds::pick(ClickType type) const {
    static constexpr int order[4][4] = { { 0, 1, 2, 3 }, { 1, 0, 2, 3 }, { 2, 3, 1, 0 }, { 3, 2, 1, 0 } };
    int t = static_cast<int>(type);
    int dir = t % 2, strength = t / 2;
    for (int d : { dir, 1 - dir }) {
        for (int i = 0; i < 4; i++) {
            auto const& group = groups[order[strength][i] * 2 + d];
            if (group.empty()) continue;
            return group[utils::random::generate(size_t(0), group.size())];
        }
    }
    return nullptr;
}

// same source order as ZCB Live's get_random_click (button 0 = jump, 1 = left, 2 = right). if a sound is missing we ask the next one
SamplePtr Clickpack::pick(ClickType type, bool player2, int button) const {
    int me = player2 ? 1 : 0, other = 1 - me;
    std::array<std::pair<int, int>, 6> chain;
    if (button == 0) chain = { { { me, 0 }, { other, 0 }, { me, 1 }, { me, 2 }, { other, 1 }, { other, 2 } } };
    else if (button == 1) chain = { { { me, 1 }, { me, 2 }, { me, 0 }, { other, 1 }, { other, 2 }, { other, 0 } } };
    else chain = { { { me, 2 }, { me, 1 }, { me, 0 }, { other, 2 }, { other, 1 }, { other, 0 } } };
    for (auto const& [p, b] : chain) {
        if (auto sample = slots[p][b].pick(type)) return sample;
    }
    return nullptr;
}

bool Clickpack::hasPlatformer() const {
    return !slots[0][1].empty() || !slots[0][2].empty() || !slots[1][1].empty() || !slots[1][2].empty();
}

// some zips wrap everything in one extra folder, because of course they do
static fs::path findRoot(fs::path const& dir) {
    std::error_code ec;
    auto root = dir;
    for (int depth = 0; depth < 3; depth++) {
        std::vector<fs::path> dirs;
        for (auto const& e : fs::directory_iterator(root, ec)) {
            if (e.is_directory(ec)) dirs.push_back(e.path());
        }
        if (dirs.size() != 1) break;
        auto n = normalize(dirs[0]);
        if (n.ends_with("click") || n.ends_with("release") || n.starts_with("player")) break;
        root = dirs[0];
    }
    return root;
}

static SamplePtr findNoise(fs::path const& root) {
    std::error_code ec;
    for (auto const& e : fs::directory_iterator(root, ec)) {
        if (!e.is_regular_file(ec) || normalize(e.path().stem()).find("noise") == std::string::npos) continue;
        return decode(e.path());
    }
    return nullptr;
}

void Clickpack::load(fs::path const& dir) {
    for (auto& player : slots) for (auto& slot : player) slot.clear();
    noise = nullptr;

    std::error_code ec;
    auto root = findRoot(dir);

    auto sub = [&](char const* name) { return root / name; };
    slots[0][0].load(fs::is_directory(sub("player1"), ec) ? sub("player1") : root);
    slots[1][0].load(sub("player2"));
    slots[0][1].load(sub(fs::exists(sub("left1"), ec) ? "left1" : "left"));
    slots[0][2].load(sub(fs::exists(sub("right1"), ec) ? "right1" : "right"));
    slots[1][1].load(sub("left2"));
    slots[1][2].load(sub("right2"));

    // loose files only: just assume they are clicks, nobody has time for more
    if (slots[0][0].empty()) loadFiles(root, slots[0][0].groups[2]);

    noise = findNoise(root);
}

// like ZCB Live: the pack replaces ONLY that slot. It looks in all six sub folders (player1 ... right2)
// and merges them, and if there is nothing it takes the pack folder itself. no folder left behind
void Clickpack::loadSlot(fs::path const& dir, int target) {
    static constexpr std::array<std::pair<int, int>, 6> where = { { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 }, { 0, 2 }, { 1, 2 } } };
    if (target < 1 || target > 6) return;
    auto [p, b] = where[target - 1];
    auto& slot = slots[p][b];
    slot.clear();
    noise = nullptr; // ZCB Live drops the noise on every slot load too, so we do the same (no judging)

    std::error_code ec;
    auto root = findRoot(dir);
    for (char const* name : { "player1", "player2", "left1", "left2", "right1", "right2", "left", "right" }) {
        if (fs::is_directory(root / name, ec)) slot.load(root / name);
    }
    if (slot.empty()) slot.load(root);
    if (slot.empty()) loadFiles(root, slot.groups[2]);

    noise = findNoise(root);
}
