#include <Geode/Geode.hpp>
#include <Geode/modify/CCTouchDispatcher.hpp>
#include <imgui-cocos.hpp>
#include "Config.hpp"
#include "Mixer.hpp"

using namespace geode::prelude;

static std::string pathToUtf8(std::filesystem::path const& path) {
    auto value = path.u8string();
    return std::string(reinterpret_cast<char const*>(value.data()), value.size());
}

static bool s_open = false;
static ImVec2 s_btnPos = { -1, -1 };      // centre of the round button (frame coordinates, the pixel kind)
static ImVec4 s_menuRect = { 0, 0, 0, 0 }; // x, y, width, height of the open menu (stored in x, y, z, w, because ImVec4 has no manners)
static bool s_btnVisible = false;
static ImTextureID s_logoTex = 0;   // GCB Mobile logo for the floating button
static bool s_logoTried = false;
static float s_scrollVel = 0.f;      // kinetic scrolling, in lines per second (the "wheeee" after you let go)
static bool s_clearHover = false;
static bool s_touching = false;
static float s_wheelAccum = 0.f;    // finger scroll collected between frames, sent as ONE event per frame (no event spam, please)
static float s_titleH = 40.f;       // height of the menu title bar (our drag area)
static bool s_hasScrollbar = false; // true when the menu is long enough to need a scrollbar
static float s_scrollbarX = 0.f;    // x of the scrollbar centre (frame coordinates)
static float s_scrollbarW = 30.f;   // width of the scrollbar
static ImVec2 s_winPos = { 0.f, 0.f };  // top-left of the menu window. we own it, ImGui just has to live with that
static bool s_winPosInit = false;       // centre the window only the very first time (not every time, learned that the hard way)
static ImVec2 s_winGrab = { 0.f, 0.f }; // finger offset from the window top-left while dragging
static ImVec2 s_fingerPos = { 0.f, 0.f }; // where the finger is right now (frame coordinates)
static bool s_dragScroll = false;       // the finger is dragging the scroll slider, so we do the scrolling ourselves
static float s_scrollTarget = 0.f;
static float s_scrollMax = 0.f, s_trackTop = 0.f, s_trackH = 1.f, s_gripH = 40.f; // scroll slider geometry (where it starts, how tall it is, how big the handle is)
static float s_wheelStepPx = 100.f;     // what ImGui scrolls per wheel unit, measured inside a frame (outside of it, it lies)

// ImGui scrolls 5 text sizes per wheel unit. The font size must be read INSIDE the window
// (outside a frame it says 13 instead of 21, so the menu scrolled 1.6x too fast. fun bug.)
static float wheelStep() {
    return std::max(10.f, s_wheelStepPx);
}
// finger height -> scroll position, so the handle stays exactly under the finger (magic, but with maths)
static float scrollFromY(float y) {
    float t = std::clamp((y - s_trackTop - s_gripH * 0.5f) / std::max(1.f, s_trackH - s_gripH), 0.f, 1.f);
    return t * s_scrollMax;
}
// toast visibility, like the original ZCB Live (0 always, 1 only while the menu is open, 2 never). popups, but polite
void showToast(std::string const& text, NotificationIcon icon) {
    if (g_config.toast == 2 || (g_config.toast == 1 && !s_open)) return;
    Notification::create(text, icon)->show();
}

static std::vector<std::string> s_packs; // cached folder list (no disk access every frame, the phone says thanks)
static double s_lastScan = -10.0;

// On Android the game reports a fake "mouse" and the ImGui library pushes it into ImGui on EVERY frame,
// which fought our touch positions (the menu was stuck in a corner like a sad screensaver). So the game's mouse
// position is simply kept on the finger: the library's per-frame position then agrees with ours.
static void followFinger(CCTouch* touch) {
    geode::cocos::setMousePos(touch->getLocation());
}

static float btnRadius() {
    return std::max(30.f, ImGui::GetIO().DisplaySize.y * 0.06f);
}

static void clampBtn() {
    auto size = ImGui::GetIO().DisplaySize;
    float r = btnRadius();
    s_btnPos.x = std::clamp(s_btnPos.x, r, size.x - r);
    s_btnPos.y = std::clamp(s_btnPos.y, r, size.y - r);
}
// Set to true to also make kLogoKey (0xRRGGBB) transparent.
static constexpr bool kLogoKeyEnabled = false;
static constexpr uint32_t kLogoKey = 0xFFFFFF;
static constexpr int kLogoKeyTolerance = 0;

static ImTextureID loadKeyedLogo(std::string const& path) {
    auto* img = new CCImage();
    if (!img->initWithImageFile(path.c_str())) { img->release(); return 0; }

    int w = img->getWidth(), h = img->getHeight();
    unsigned char const* src = img->getData();
    int bpp = img->hasAlpha() ? 4 : 3;

    int kr = (kLogoKey >> 16) & 0xFF, kg = (kLogoKey >> 8) & 0xFF, kb = kLogoKey & 0xFF;
    std::vector<unsigned char> px(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; i++) {
        unsigned char r = src[i * bpp], g = src[i * bpp + 1], b = src[i * bpp + 2];
        unsigned char a = bpp == 4 ? src[i * bpp + 3] : 255;
        if (kLogoKeyEnabled &&
            std::abs(r - kr) <= kLogoKeyTolerance &&
            std::abs(g - kg) <= kLogoKeyTolerance &&
            std::abs(b - kb) <= kLogoKeyTolerance) a = 0;
        px[i * 4] = r; px[i * 4 + 1] = g; px[i * 4 + 2] = b; px[i * 4 + 3] = a;
    }
    img->release();

    auto* tex = new CCTexture2D();
    if (!tex->initWithData(px.data(), kCCTexture2DPixelFormat_RGBA8888, w, h, CCSize(w, h))) {
        tex->release();
        return 0;
    }
    return (ImTextureID)(intptr_t)tex->getName();
}

static void draw() {
    auto play = PlayLayer::get();
    // keep the screen clear while playing (nobody wants a menu in the middle of a run)
    s_btnVisible = !(play && !play->m_isPaused);
    if (!s_btnVisible) { s_menuRect = { 0, 0, 0, 0 }; return; }

    if (s_btnPos.x < 0) {
        s_btnPos = { Mod::get()->getSavedValue<float>("btn-x", 70.f), Mod::get()->getSavedValue<float>("btn-y", ImGui::GetIO().DisplaySize.y * 0.3f) };
    }
    clampBtn();

        // the floating button is only the logo image (resources/logo.png)
    auto* list = ImGui::GetForegroundDrawList();
    float r = btnRadius();

       if (!s_logoTried) {
        s_logoTried = true;
                s_logoTex = loadKeyedLogo(utils::string::pathToString(Mod::get()->getResourcesDir() / "logo.png"));
       }
    if (s_logoTex) {
        ImVec2 pmin = { s_btnPos.x - r, s_btnPos.y - r };
        ImVec2 pmax = { s_btnPos.x + r, s_btnPos.y + r };
              list->AddImageRounded(s_logoTex, pmin, pmax, ImVec2(0, 0), ImVec2(1, 1),
            IM_COL32(255, 255, 255, s_open ? 255 : 230), r * 0.42f);
    }
    
    if (!s_open) { s_menuRect = { 0, 0, 0, 0 }; return; }

    auto& io = ImGui::GetIO();
    // one wheel event per frame (lots of tiny events made the scrolling lag behind the finger)
    float wheel = s_wheelAccum;
    s_wheelAccum = 0.f;
    if (!s_touching) {
        // keep scrolling for a moment after the finger is lifted (momentum, like a shopping cart)
        if (std::abs(s_scrollVel) > 0.5f) {
            wheel += s_scrollVel * io.DeltaTime;
            s_scrollVel *= std::exp(-5.f * io.DeltaTime);
        }
        else {
            s_scrollVel = 0.f;
            if (s_clearHover && !io.MouseDown[0]) {
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                geode::cocos::setMousePos({ -10000.f, -10000.f }); // move the library's mouse off screen too, out of sight out of mind
                s_clearHover = false;
            }
        }
    }
    if (wheel != 0.f) io.AddMouseWheelEvent(0.f, wheel);
    // The widgets (sliders, buttons) read the mouse position from here on. The ImGui library keeps pushing a
    // wrong mouse position every frame, so while a finger is down the widgets use the finger instead. Problem solved.
    if (s_touching) io.MousePos = s_fingerPos;
    if (ImGui::GetTime() - s_lastScan > 1.0) {
        s_lastScan = ImGui::GetTime();
        s_packs.clear();
        std::error_code ec;
        for (auto const& entry : std::filesystem::directory_iterator(packRoot(), ec)) {
            if (entry.is_directory(ec)) s_packs.push_back(pathToUtf8(entry.path().filename()));
        }
        std::sort(s_packs.begin(), s_packs.end());
    }

    auto size = io.DisplaySize;
    float winW = size.x * 0.6f, winH = size.y * 0.8f;
    // only centre the window the very first time (the old "x < 0" check teleported it back when you dragged it left. oops)
    if (!s_winPosInit) {
        s_winPos = { (size.x - winW) * 0.5f, (size.y - winH) * 0.5f };
        s_winPosInit = true;
    }
    // the position is always the one we control, so ImGui can never fight the finger
    ImGui::SetNextWindowSize({ winW, winH }, ImGuiCond_Always);
    ImGui::SetNextWindowPos(s_winPos, ImGuiCond_Always);
    ImGui::Begin("GCB Mobile", &s_open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);
    s_wheelStepPx = std::min(5.f * ImGui::GetFontSize(), 0.67f * ImGui::GetWindowHeight());
    s_titleH = ImGui::GetFrameHeight() * 1.4f;
    s_hasScrollbar = ImGui::GetScrollMaxY() > 0.f;
    {   // geometry of the scroll slider; while the finger drags it we set the scroll ourselves
        float titleBar = ImGui::GetFrameHeight();
        s_scrollMax = ImGui::GetScrollMaxY();
        s_trackTop = ImGui::GetWindowPos().y + titleBar;
        s_trackH = ImGui::GetWindowHeight() - titleBar - ImGui::GetStyle().WindowBorderSize;
        s_gripH = std::clamp(s_trackH * s_trackH / (s_trackH + s_scrollMax), ImGui::GetStyle().GrabMinSize, s_trackH);
        if (s_dragScroll) ImGui::SetScrollY(s_scrollTarget);
    }
    s_scrollbarW = ImGui::GetStyle().ScrollbarSize;
    s_scrollbarX = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - s_scrollbarW * 0.5f - ImGui::GetStyle().WindowBorderSize;
    s_menuRect = { ImGui::GetWindowPos().x, ImGui::GetWindowPos().y, ImGui::GetWindowSize().x, ImGui::GetWindowSize().y };
    auto& c = g_config;
    bool changed = false;
    auto check = [&](char const* label, bool& v) { changed |= ImGui::Checkbox(label, &v); };
    auto slider = [&](char const* label, float& v, float max) {
        changed |= ImGui::SliderFloat(label, &v, 0.f, max, "%.3f");
    };

    check("Enable clickbot", c.enabled);
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Clickpack")) {
            ImGui::TextUnformatted("Select clickpack for:");
            static constexpr char const* forNames[] = { "All", "Player1", "Player2", "Left1", "Left2", "Right1", "Right2" };
            for (int i = 0; i < 7; i++) {
                if (i > 0) {
                    float w = ImGui::CalcTextSize(forNames[i]).x + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::GetStyle().ItemSpacing.x;
                    float limit = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::GetStyle().ScrollbarSize;
                    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + w < limit) ImGui::SameLine();
                }
                changed |= ImGui::RadioButton(forNames[i], &c.loadFor, i);
            }
            auto const& selected = c.loadFor == 0 ? c.pack : c.slotPack[c.loadFor - 1];
            ImGui::Text("Selected for %s: %s", forNames[c.loadFor], selected.empty() ? "(none)" : selected.c_str());
            for (int i = 0; i < 6 && c.loadFor == 0; i++) {
                if (!c.slotPack[i].empty()) ImGui::Text("  %s: %s", forNames[i + 1], c.slotPack[i].c_str());
            }
            ImGui::Separator();
            for (auto const& name : s_packs) {
                if (ImGui::Selectable(name.c_str(), name == selected)) selectPack(name);
            }
            if (ImGui::Button("Unload")) unloadPack();
            ImGui::Text("%d sounds loaded", soundCount());
            if (ImGui::Button("Reload")) reloadPack();
            ImGui::SameLine();
            if (ImGui::Button("Open folder")) utils::file::openFolder(pathToUtf8(packRoot()));
            drawClickpackDb();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Audio")) {
            slider("Volume", c.volume, 5.f);
            slider("Volume variation", c.volumeVar, 1.f);
            slider("Platformer volume", c.platformerFactor, 2.f);
            check("Pitch variation", c.pitchOn);
            slider("Speed", c.speed, 3.f);
            slider("Pitch min", c.pitchMin, 2.f);
            slider("Pitch max", c.pitchMax, 2.f);
            bool before = changed;
            changed = false;
            check("Play noise", c.noise);
            check("Noise when disabled", c.noiseAlways);
            slider("Noise volume", c.noiseVolume, 5.f);
            slider("Noise speed", c.noiseSpeed, 3.f);
            if (changed) updateNoise();
            changed |= before;
            ImGui::SeparatorText("Output (low latency)");
            check("Soft clip peaks (smooth sound at extreme CPS)", c.softClip);
            changed |= ImGui::SliderInt("Buffer size (1 = lowest delay)", &c.burst, 1, 8);
            ImGui::TextWrapped("%s", mixer::status().c_str());
            ImGui::Separator();
            check("Cut sounds", c.cut);
            check("Cut by releases", c.cutByRelease);
            ImGui::SeparatorText("Spam volume changes");
            check("Lower volume on spam", c.spam);
            check("Change releases volume", c.spamReleases);
            slider("Spam time", c.spamTime, 1.f);
            slider("Spam factor", c.spamFactor, 5.f);
            slider("Max offset", c.spamMax, 2.f);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Options")) {
            ImGui::TextUnformatted("Toast visibility:");
            static constexpr char const* toastNames[] = { "Always visible", "Visible in menu", "Never visible" };
            for (int i = 0; i < 3; i++) {
                if (i > 0) ImGui::SameLine();
                changed |= ImGui::RadioButton(toastNames[i], &c.toast, i);
            }
            check("Force player 2 sounds", c.forceP2);
            check("Use jump sounds for left/right", c.forcePlatformer);
            check("Separate timing per button", c.decouple);
            check("Use in-game time", c.gameTime);
            check("Sync speed with game", c.syncSpeed);
            check("Use alternate hook", c.altHook);
            ImGui::SeparatorText("Timings (seconds)");
            slider("Hard", c.hard, 10.f);
            slider("Regular", c.regular, 1.f);
            slider("Soft", c.soft, 0.2f);
            ImGui::SeparatorText("Ignored click types");
            static constexpr char const* names[] = {
                "Hardclicks", "Hardreleases", "Clicks", "Releases",
                "Softclicks", "Softreleases", "Microclicks", "Microreleases"
            };
            for (int i = 0; i < 8; i++) check(names[i], c.ignored[i]);
            static char profile[32] = "default";
            ImGui::SeparatorText("Config profiles");
            ImGui::InputText("Name", profile, sizeof(profile));
            if (ImGui::Button("Save profile")) c.save(std::string("profile.") + profile + ".");
            ImGui::SameLine();
            if (ImGui::Button("Load profile")) { c.load(std::string("profile.") + profile + "."); changed = true; reloadPack(); }
            ImGui::SeparatorText("Debug (last clicks)");
            for (auto const& l : g_lastClicks) {
                static constexpr char const* t[] = { "hardclick", "hardrelease", "click", "release", "softclick", "softrelease", "microclick", "microrelease" };
                ImGui::Text("%.3fs | %s | p%d b%d", l.gap, t[l.type], l.player + 1, l.button);
            }
            if (ImGui::Button("Reset all settings")) {
                c = Config {};
                changed = true;
                reloadPack();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
    static bool dirty = false;
    if (changed) { applyAudioConfig(); dirty = true; }
    if (dirty && !ImGui::GetIO().MouseDown[0]) { c.save(); dirty = false; }
}

$on_mod(Loaded) {
    g_config.load();
    ImGuiCocos::get().setup([] {
        ImGui::GetIO().FontGlobalScale = 1.6f;
        ImGui::GetStyle().ScaleAllSizes(1.6f);
        ImGui::GetStyle().ScrollbarSize = 36.f; // easy to grab with a finger (fat-finger friendly)
        ImGui::GetStyle().GrabMinSize = 40.f;
        ImGui::GetIO().ConfigScrollbarScrollByPage = false; // touch: the scroll slider follows the finger from anywhere on the bar
    }).draw(draw);
}

// our own touch handling: the round button is tapped/dragged here, and touches inside the open
// menu are fed to ImGui (and hidden from the game, so the level does not jump while you scroll)
class $modify(GcbTouchDispatcher, CCTouchDispatcher) {
    void touches(CCSet* touches, CCEvent* event, unsigned int type) {
        auto touch = touches ? static_cast<CCTouch*>(touches->anyObject()) : nullptr;
        if (!touch || !ImGuiCocos::get().isInitialized()) return CCTouchDispatcher::touches(touches, event, type);

        // Menu touches are decided first, then sent (we think before we tap):
        //  - tap (no movement)         -> click at the touch point
        //  - drag sideways             -> press at the start point and drag (sliders)
        //  - drag up/down              -> scroll the menu, nothing under the finger is touched
        //  - touch on the title bar    -> drag = we move the window ourselves, tap = click (close button)
        enum Mode { None, Button, MenuPending, MenuScroll, MenuPress, MenuDrag, MenuBar };
        static Mode mode = None;
        static ImVec2 start, last, grab;
        static bool onScrollbar = false;
        static bool moved = false;
        static CCTouch* activeTouch = nullptr;

        // This UI intentionally tracks one finger. Ignore additional fingers rather
        // than letting an unrelated touch hijack a drag or release the wrong widget.
        if (type == CCTOUCHBEGAN && mode != None) return;
        if (type != CCTOUCHBEGAN && activeTouch && touch != activeTouch) return;

        auto& io = ImGui::GetIO();
        followFinger(touch);
        auto pos = ImGuiCocos::cocosToFrame(touch->getLocation());
        s_fingerPos = pos;

        if (type == CCTOUCHBEGAN) {
            float r = btnRadius() * 1.15f;
            float dx = pos.x - s_btnPos.x, dy = pos.y - s_btnPos.y;
            bool inMenu = s_open && pos.x >= s_menuRect.x && pos.x <= s_menuRect.x + s_menuRect.z &&
                pos.y >= s_menuRect.y && pos.y <= s_menuRect.y + s_menuRect.w;
                        if (s_btnVisible && std::abs(dx) <= r && std::abs(dy) <= r) {
                mode = Button; activeTouch = touch; start = last = pos; moved = false;
                grab = { s_btnPos.x - pos.x, s_btnPos.y - pos.y }; // keep the button under the finger, no jump
                return;
            }
            if (s_btnVisible && inMenu) {
                activeTouch = touch;
                start = last = pos;
                s_scrollVel = 0.f; s_wheelAccum = 0.f; s_clearHover = false; s_touching = true;
                io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                io.AddMousePosEvent(pos.x, pos.y); // hover, so scrolling reaches this window
                onScrollbar = s_hasScrollbar && pos.x >= s_scrollbarX - s_scrollbarW * 1.3f && pos.y > s_menuRect.y + s_titleH;
                if (onScrollbar) {
                    mode = MenuBar; // we scroll ourselves, 1:1 with the finger (ImGui's mouse is not used)
                    s_dragScroll = true;
                    s_scrollTarget = scrollFromY(pos.y);
                }
                else if (pos.y <= s_menuRect.y + s_titleH) {
                    mode = MenuDrag; // moved by us, 1:1 with the finger, once the finger really moves
                    moved = false;
                }
                else mode = MenuPending;
                return;
            }
            mode = None;
            return CCTouchDispatcher::touches(touches, event, type);
        }

        if (mode == None) return CCTouchDispatcher::touches(touches, event, type);

        if (type == CCTOUCHMOVED) {
            if (mode == Button) {
                float dx = pos.x - start.x, dy = pos.y - start.y;
                if (dx * dx + dy * dy > 15.f * 15.f) moved = true;
                if (moved) { s_btnPos = { pos.x + grab.x, pos.y + grab.y }; clampBtn(); }
                last = pos;
                return;
            }
            if (mode == MenuBar) { s_scrollTarget = scrollFromY(pos.y); last = pos; return; }
            if (mode == MenuDrag) {
                float dx = pos.x - start.x, dy = pos.y - start.y;
                if (!moved) {
                    if (dx * dx + dy * dy < 12.f * 12.f) return; // still a tap on the title bar
                    moved = true;
                    s_winGrab = { s_winPos.x - pos.x, s_winPos.y - pos.y }; // no jump when the drag starts
                }
                s_winPos = { pos.x + s_winGrab.x, pos.y + s_winGrab.y };
                auto size = io.DisplaySize; // keep the title bar reachable (no hiding the menu in outer space)
                s_winPos.x = std::clamp(s_winPos.x, -size.x * 0.6f * 0.4f, size.x - size.x * 0.6f * 0.6f);
                s_winPos.y = std::clamp(s_winPos.y, 0.f, size.y - 60.f);
                last = pos;
                return;
            }
            if (mode == MenuPending) {
                float dx = pos.x - start.x, dy = pos.y - start.y;
                if (dx * dx + dy * dy < 12.f * 12.f) return; // still a tap
                if (std::abs(dx) > std::abs(dy) * 1.2f) {
                    // sideways drag: grab the item under the START point (slider)
                    mode = MenuPress;
                    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                    io.AddMousePosEvent(start.x, start.y);
                    io.AddMouseButtonEvent(0, true);
                }
                else mode = MenuScroll;
            }
            if (mode == MenuPress) {
                io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
                io.AddMousePosEvent(onScrollbar ? s_scrollbarX : pos.x, pos.y);
            }
            else if (mode == MenuScroll) {
                float lines = (pos.y - last.y) / wheelStep(); // 1 unit = exactly what ImGui scrolls per wheel step
                s_wheelAccum += lines;
                if (io.DeltaTime > 0.f) s_scrollVel = 0.6f * (lines / io.DeltaTime) + 0.4f * s_scrollVel;
            }
            last = pos;
            return;
        }

        // ended or cancelled
        if (mode == Button) {
            if (!moved && type == CCTOUCHENDED) s_open = !s_open;
            if (moved) {
                Mod::get()->setSavedValue("btn-x", s_btnPos.x);
                Mod::get()->setSavedValue("btn-y", s_btnPos.y);
            }
        } else {
            io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
            if ((mode == MenuPending || (mode == MenuDrag && !moved)) && type == CCTOUCHENDED) {
                // a tap: click at the touch point (this also lets the close button on the title bar work)
                io.AddMousePosEvent(start.x, start.y);
                io.AddMouseButtonEvent(0, true);
                io.AddMouseButtonEvent(0, false);
            }
            else if (mode == MenuPress) io.AddMouseButtonEvent(0, false);
            s_dragScroll = false;
            s_touching = false;
            s_clearHover = true; // hover is cleared once kinetic scrolling is done
        }
        mode = None;
        activeTouch = nullptr;
    }
};
