// After vf3-recomp's src/host/menu.cpp (MIT License, Copyright (c) 2026
// mr-finster: https://github.com/mr-finster/vf3-recomp), drawn through
// RmlUi's SDL GPU renderer (third_party/rmlui_sdl_gpu) instead of an SDL
// renderer, with its page, style and fonts embedded.
#include "ui/menu.hpp"

#include "ui/assets.hpp"

#include "RmlUi_Renderer_SDL_GPU.h"
#include "qrcodegen.hpp"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <chrono>
#include <map>
#include <set>

namespace ui {

namespace {

// A progress bar's fill, glossy: its light top half and darker bottom half (styled .gt, .gb).
constexpr const char* kGloss = "<span class=\"gt\"></span><span class=\"gb\"></span>";

std::string escape(const std::string& s) {
    std::string o;
    for (char c : s) {
        if (c == '&') o += "&amp;";
        else if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else o += c;
    }
    return o;
}

int first_selectable(const MenuPage& p) {
    for (size_t i = 0; i < p.items.size(); i++)
        if (!p.items[i].info) return static_cast<int>(i);
    return 0;
}

Rml::Span<const Rml::byte> bytes(const Asset& a) { return {a.data, a.size}; }

// A file read from a UTF-8 path (a save's picture in the data folder, which has the user's name in it, in any
// language: Windows' fopen takes its code page).
std::FILE* open_utf8(const std::string& path) {
#ifdef _WIN32
    return _wfopen(std::filesystem::path(std::u8string(path.begin(), path.end())).wstring().c_str(), L"rb");
#else
    return std::fopen(path.c_str(), "rb");
#endif
}

// RmlUi's files: the flags' picture (flags.rcss's "src: flags.png") from the program itself, anything else
// from the disk as RmlUi's own would.
struct AssetFiles : Rml::FileInterface {
    struct Open {
        const Asset* asset = nullptr;
        std::FILE* file = nullptr;
        std::size_t at = 0;
    };
    static const Asset* pad_picture(const Rml::String& path) { // (the iPad's own screen's: Menu::set_pad)
        const std::size_t at = path.rfind("pad-");
        if (at == std::string::npos) return nullptr;
        const std::string_view name = std::string_view(path).substr(at);
        return name == "pad-fire.png" ? &assets::pad_fire_png : name == "pad-logo.png" ? &assets::pad_logo_png
               : name == "pad-button.png" ? &assets::pad_button_png : name == "pad-button-down.png" ? &assets::pad_button_down_png
               : name == "pad-base.png" ? &assets::pad_base_png : name == "pad-pause.png" ? &assets::pad_pause_png : nullptr;
    }
    Rml::FileHandle Open(const Rml::String& path) override {
        auto* f = new struct Open;
        if (path.size() >= 9 && path.compare(path.size() - 9, 9, "flags.png") == 0) f->asset = &assets::flags_png;
        else if (path.size() >= 13 && path.compare(path.size() - 13, 13, "platforms.png") == 0) f->asset = &assets::platforms_png;
        else if (path.size() >= 14 && path.compare(path.size() - 14, 14, "touch-disc.png") == 0) f->asset = &assets::touch_disc_png;
        else if (path.size() >= 14 && path.compare(path.size() - 14, 14, "touch-ring.png") == 0) f->asset = &assets::touch_ring_png;
        else if (path.size() >= 20 && path.compare(path.size() - 20, 20, "touch-ring-thick.png") == 0) f->asset = &assets::touch_ring_thick_png;
        else if (path.size() >= 13 && path.compare(path.size() - 13, 13, "touch-mic.png") == 0) f->asset = &assets::touch_mic_png;
        else if (const Asset* a = pad_picture(path)) f->asset = a;
        else if (!(f->file = open_utf8(path))) return delete f, 0;
        return reinterpret_cast<Rml::FileHandle>(f);
    }
    void Close(Rml::FileHandle h) override {
        auto* f = reinterpret_cast<struct Open*>(h);
        if (f->file) std::fclose(f->file);
        delete f;
    }
    size_t Read(void* buffer, size_t size, Rml::FileHandle h) override {
        auto* f = reinterpret_cast<struct Open*>(h);
        if (f->file) return std::fread(buffer, 1, size, f->file);
        const std::size_t n = std::min(size, f->asset->size - std::min(f->at, f->asset->size));
        std::memcpy(buffer, f->asset->data + f->at, n);
        f->at += n;
        return n;
    }
    bool Seek(Rml::FileHandle h, long offset, int origin) override {
        auto* f = reinterpret_cast<struct Open*>(h);
        if (f->file) return std::fseek(f->file, offset, origin) == 0;
        const long base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<long>(f->at) : static_cast<long>(f->asset->size);
        if (base + offset < 0) return false;
        f->at = static_cast<std::size_t>(base + offset);
        return true;
    }
    size_t Tell(Rml::FileHandle h) override {
        auto* f = reinterpret_cast<struct Open*>(h);
        return f->file ? static_cast<size_t>(std::ftell(f->file)) : f->at;
    }
};

// The two-letter codes flags.rcss has a flag for ("flag-au: ...").
std::set<std::string> flag_codes() {
    std::set<std::string> out;
    const std::string_view s = assets::flags_rcss.text();
    for (std::size_t at = s.find("flag-"); at != std::string_view::npos; at = s.find("flag-", at + 1))
        if (at + 7 < s.size() && s[at + 7] == ':') out.emplace(s.substr(at + 5, 2));
    return out;
}

} // namespace

// The mouse over a row selects it; a click selects and uses it.
struct MenuListener : Rml::EventListener {
    Menu* menu = nullptr;
    void ProcessEvent(Rml::Event& ev) override {
        Rml::Element* e = ev.GetTargetElement();
        if (!menu->stack_.empty() && menu->stack_.back().code) { // a code page's on-screen key
            while (e && !e->IsClassSet("ckey")) e = e->GetParentNode();
            if (!e) return;
            const int k = std::atoi(e->GetId().c_str() + 1);
            if (ev.GetId() == Rml::EventId::Click) {
                menu->code_press(k);
            } else if (menu->mouse_moved_ && menu->stack_.back().code->key != k) { // (not a key redrawn under a still pointer)
                menu->select_key(k);
            }
            return;
        }
        Rml::Element* slider = e; // (a slider under the pointer: pressed or dragged, the level there)
        while (slider && !slider->IsClassSet("slider")) slider = slider->GetParentNode();
        while (e && !e->IsClassSet("row")) e = e->GetParentNode();
        if (!e || e->IsClassSet("info")) return;
        const int i = std::atoi(e->GetId().c_str() + 1);
        // (a finger held on a slider too: SDL's mouse made from a touch needn't keep the button's state)
        const bool held = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0 || menu->touch_slider_;
        if (ev.GetId() == Rml::EventId::Mousemove && !(slider && held)) return; // (only a drag on a slider)
        // (a row made again under a still pointer, four times a second in a network game: the keys' or the pad's choice kept)
        if (ev.GetId() == Rml::EventId::Mouseover && !menu->mouse_moved_) return;
        menu->select(i);
        const MenuItem& it = menu->stack_.back().items[static_cast<size_t>(i)];
        if (slider && it.set && it.slider_max > 0) {
            if (ev.GetId() == Rml::EventId::Mousedown || ev.GetId() == Rml::EventId::Mousemove) {
                const float x0 = slider->GetAbsoluteOffset(Rml::BoxArea::Border).x;
                const float w = std::max(1.0f, slider->GetBox().GetSize(Rml::BoxArea::Border).x);
                const float share = std::clamp((ev.GetParameter<float>("mouse_x", x0) - x0) / w, 0.0f, 1.0f);
                const int level = static_cast<int>(std::lround(share * static_cast<float>(it.slider_max)));
                if (level != it.level()) {
                    it.set(level);
                    menu->build();
                }
            }
            return; // (its click is the press above)
        }
        if (ev.GetId() == Rml::EventId::Click) {
            const Rml::Element* t = ev.GetTargetElement();
            if (it.activate) menu->activate();
            else if (it.toggle && it.change && menu->press_touch_)
                menu->click_change(+1); // (a switch, which has no value's halves: a finger's tap on its row turns it over: the owner's iPad, 2026-12-16)
            else if (it.change && menu->press_touch_) {
                // (a finger: the value's left half down, its right half up; the rest of the row only picks it. A tap on
                // the row was "up" as a mouse's click is, wherever it was: the owner's iPad, 2026-12-08)
                Rml::Element* v = ev.GetTargetElement();
                while (v && !v->IsClassSet("value")) v = v->GetParentNode();
                if (!v) return;
                const float x0 = v->GetAbsoluteOffset(Rml::BoxArea::Border).x;
                const float w = v->GetBox().GetSize(Rml::BoxArea::Border).x;
                menu->click_change(ev.GetParameter<float>("mouse_x", x0) < x0 + w / 2 ? -1 : +1);
            } else if (it.change)
                menu->click_change(t && t->IsClassSet("back") ? -1 : +1); // the "<": down
        }
    }
};

struct Menu::Impl {
    SDL_Window* window = nullptr;
    std::unique_ptr<RenderInterface_SDL_GPU> gfx;
    Rml::Context* ctx = nullptr;
    Rml::ElementDocument* doc = nullptr;
    Rml::ElementDocument* fps = nullptr; // the frame rate (Menu::set_fps)
    Rml::ElementDocument* touch = nullptr; // a touch screen's controls (Menu::set_touch), under the others
    MenuListener listener;
    AssetFiles files;
    std::set<std::string> flags = flag_codes();
    float ratio = 1; // (the dp scale, the window's height / 720: set as it's drawn)
    // An iPad's own screen, the game on a monitor (Menu::set_pad): its page, its height, and the part of the menu's
    // page it shows (from x, y; pixels to each of the page's). `game_scale`: the same for the monitor.
    Rml::Context* pad_ctx = nullptr;
    Rml::ElementDocument* pad = nullptr;
    int pad_height = 0;
    float pad_x = 0, pad_y = 0, pad_scale = 1, game_scale = 1;
    // (the seat list's round-trip times: by seat, how many digit places each keeps, and since when it has had fewer)
    struct MsWidth {
        std::size_t places = 0;
        std::chrono::steady_clock::time_point shorter_since{};
    };
    std::map<std::string, MsWidth> ms_width;
    // A length in whole pixels (the signal bars: at a scale that isn't whole, each bar's dp rounded where it lies
    // made them differ in width).
    std::string px(double dp) const { return std::to_string(std::max(1L, std::lround(dp * ratio))) + "px"; }
};

Menu::Menu() : impl_(std::make_unique<Impl>()) {}

Menu::~Menu() { shutdown(); }

void Menu::shutdown() {
    if (impl_->ctx) {
        Rml::RemoveContext(impl_->ctx->GetName());
        impl_->ctx = nullptr;
        impl_->doc = nullptr;
        impl_->fps = nullptr;
        impl_->touch = nullptr;
    }
    if (impl_->pad_ctx) {
        Rml::RemoveContext(impl_->pad_ctx->GetName());
        impl_->pad_ctx = nullptr;
        impl_->pad = nullptr;
    }
    pad_on_ = false;
    pad_rml_.clear(), pad_state_.clear();
    touch_shown_ = false;
    touch_rml_.clear();
    if (impl_->gfx) {
        Rml::Shutdown();
        impl_->gfx->Shutdown();
        impl_->gfx.reset();
    }
    open_ = false;
}

bool Menu::init(SDL_GPUDevice* device, SDL_Window* window) {
    impl_->window = window;
    impl_->gfx = std::make_unique<RenderInterface_SDL_GPU>(device, window);
    Rml::SetRenderInterface(impl_->gfx.get());
    Rml::SetFileInterface(&impl_->files);
    if (!Rml::Initialise()) {
        error_ = "RmlUi didn't start";
        return false;
    }
    if (!Rml::LoadFontFace(bytes(assets::font_medium), "Barlow Condensed", Rml::Style::FontStyle::Normal,
                           Rml::Style::FontWeight(500)) ||
        !Rml::LoadFontFace(bytes(assets::font_semibold), "Barlow Condensed", Rml::Style::FontStyle::Normal,
                           Rml::Style::FontWeight(600)) ||
        !Rml::LoadFontFace(bytes(assets::font_bold_italic), "Barlow Condensed", Rml::Style::FontStyle::Italic,
                           Rml::Style::FontWeight::Bold)) {
        error_ = "the menu's fonts didn't load";
        return false;
    }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    impl_->ctx = Rml::CreateContext("menu", Rml::Vector2i(w, h));
    if (!impl_->ctx) {
        error_ = "no RmlUi context";
        return false;
    }
    // The page with its style sheet inside (both embedded).
    std::string page(assets::menu_rml.text());
    const size_t head = page.find("</head>");
    if (head != std::string::npos)
        page.insert(head, "<style>" + std::string(assets::menu_rcss.text()) + std::string(assets::flags_rcss.text()) +
                              std::string(assets::platforms_rcss.text()) + "</style>");
    impl_->doc = impl_->ctx->LoadDocumentFromMemory(page);
    if (!impl_->doc) {
        error_ = "the menu's page didn't load";
        return false;
    }
    impl_->listener.menu = this;
    impl_->doc->AddEventListener(Rml::EventId::Mouseover, &impl_->listener);
    impl_->doc->AddEventListener(Rml::EventId::Click, &impl_->listener);
    impl_->doc->AddEventListener(Rml::EventId::Mousedown, &impl_->listener); // (a slider: pressed and dragged)
    impl_->doc->AddEventListener(Rml::EventId::Mousemove, &impl_->listener);
    // The frame rate, top right, over the game (and the menu), and a network
    // game's seats under it in the same style (each player's flag from
    // flags.rcss's sprite sheet).
    impl_->fps = impl_->ctx->LoadDocumentFromMemory(
        "<rml><head><style>" + std::string(assets::flags_rcss.text()) + std::string(assets::platforms_rcss.text()) +
        // (no pointer: it covers the window, over the menu too, and shown each time a network game's seats were set it took
        // every touch and click from the menu: the owner's iPad, 2026-12-11)
        // (z-index: always over the menu. Without one RmlUi pulls a page to the front as it takes the focus, and a tap on
        // the menu put its see-through background over the frame rate, dimmed: the owner's iPad, 2026-12-16)
        "body { width: 100%; height: 100%; font-family: \"Barlow Condensed\"; font-weight: 600; pointer-events: none; z-index: 10; } "
        "#corner { position: absolute; right: 16dp; top: 10dp; } "
        "#fps { display: block; text-align: right; font-size: 26dp; color: #ffd34a; font-effect: outline(2dp #000000); } "
        "#net { position: absolute; right: 16dp; top: 35%; } " // (the seats down at the side, a little above the middle: the owner's choice)
        ".head { display: flex; justify-content: flex-end; align-items: center; height: 24dp; margin-bottom: 8dp; font-size: 20dp; color: #ffd34a; font-effect: outline(2dp #000000); } "
        ".seat { display: flex; justify-content: flex-end; align-items: flex-end; height: 24dp; font-size: 20dp; "
        "color: #ffd34a; font-effect: outline(2dp #000000); } "
        ".seat.player { color: #ffffff; } .seat.fresh { color: #7fe07f; } .seat.dim { color: #9a9a9a; } "
        ".seat .p { margin-right: 6dp; } .seat .name { white-space: nowrap; } " // (right-aligned, each as wide as it is: a long name the row out to the left)
        ".seat .st { margin-left: 8dp; white-space: nowrap; } "
        // (the progress bars, glossy (the owner's choice, 2026-11-17): a sunken track, the fill two halves, a light top
        // and a darker bottom (RmlUi's gradients here have two colours); yellow, the seat list's green)
        ".seat .pbar { display: inline-block; width: 60dp; height: 10dp; margin: 0 0 3dp 8dp; decorator: vertical-gradient(#08090c #262a33); "
        "border: 1dp #000000; border-radius: 5dp; } .seat .pfill { display: block; height: 100%; } "
        // (every bar's fill: its far end flat, the owner's choice; rounded only once full)
        ".seat .pfill .gt { border-radius: 4dp 0dp 0dp 0dp; } .seat .pfill .gb { border-radius: 0dp 0dp 0dp 4dp; } "
        ".seat .pfill.full .gt { border-radius: 4dp 4dp 0dp 0dp; } .seat .pfill.full .gb { border-radius: 0dp 0dp 4dp 4dp; } "
        ".gt { display: block; height: 50%; decorator: vertical-gradient(#fff6c8 #ffe06a); } "
        ".gb { display: block; height: 50%; decorator: vertical-gradient(#e8a800 #ffcf3a); } "
        ".green .gt { decorator: vertical-gradient(#d8ffd8 #8fe88f); } .green .gb { decorator: vertical-gradient(#3fae3f #6fd46f); } "
        ".red .gt { decorator: vertical-gradient(#ffd8d0 #ff8a7a); } .red .gb { decorator: vertical-gradient(#c03028 #e85a4a); } "
        // (an arcade link game's speed: a line and a bar under the seats, right-aligned; the fill grows from the right)
        ".sline { display: flex; justify-content: flex-end; height: 22dp; margin-top: 4dp; font-size: 17dp; "
        "font-effect: outline(2dp #000000); } .sline.g { color: #7fe07f; } .sline.y { color: #ffd34a; } .sline.r { color: #ff7a6a; } "
        ".sbar { display: block; width: 140dp; height: 10dp; decorator: vertical-gradient(#08090c #262a33); border: 1dp #000000; "
        "border-radius: 5dp; } .sbar .pfill { display: block; height: 100%; margin-left: auto; } " // (shrinking towards the right)
        // (its fill against the right end, so its start is the right: rounded there, its moving left end flat until full,
        // as every bar's)
        ".sbar .pfill .gt { border-radius: 0dp 4dp 0dp 0dp; } .sbar .pfill .gb { border-radius: 0dp 0dp 4dp 0dp; } "
        ".sbar .pfill.full .gt { border-radius: 4dp 4dp 0dp 0dp; } .sbar .pfill.full .gb { border-radius: 0dp 0dp 4dp 4dp; } "
        ".conn { display: flex; justify-content: flex-end; align-items: flex-end; margin-left: 8dp; } "
        ".bars { display: flex; align-items: flex-end; height: 16dp; margin-bottom: 3dp; margin-left: 5dp; } "
        ".bar { width: 3dp; margin-left: 1dp; background-color: #4a4a4a; border: 1dp #000000; } "
        ".g .on { background-color: #5fd35f; } .y .on { background-color: #ffd34a; } .r .on { background-color: #e05555; } "
        ".ms { text-align: right; white-space: nowrap; } " // (as wide as it is, against the bars: the gap after the name the same at any time; the owner's choice)
        ".dg { display: inline-block; width: 10dp; text-align: center; } " // (a digit's place: as wide as the widest)
        ".flag { width: 20dp; height: 15dp; margin: 0 6dp 3dp 0; border: 1dp #000000; } " // (as tall as the 20dp text's capitals, on their middle: measured)
        ".noflag { width: 22dp; height: 15dp; margin: 0 6dp 3dp 0; } "
        ".head .eye { width: 22dp; height: 22dp; margin: 0 3dp 0 10dp; image-color: #ffd34a; } " // (the spectators' count)
        // (the room's difficulty, a pill after the room line: the easiest green, normal grey, the hardest red)
        ".head .diff { font-size: 15dp; line-height: 18dp; height: 18dp; padding: 0 8dp; margin-left: 8dp; border-radius: 9dp; "
        "border: 1dp #000000; font-effect: none; } "
        ".diff.d0 { background-color: #5fd35f; color: #0d2a0d; } .diff.d1 { background-color: #b5e06a; color: #1f2a0d; } "
        ".diff.d2 { background-color: #c8ccd4; color: #15171c; } .diff.d3 { background-color: #ff9a3c; color: #2a1400; } "
        ".diff.d4 { background-color: #e05555; color: #ffffff; } "
        // (a spectator's banner: bottom middle, over the game, its keys as key caps)
        "#watchb { display: none; position: absolute; left: 0; width: 100%; bottom: 28dp; text-align: center; } "
        "#watchb { font-size: 22dp; color: #ffffff; font-effect: outline(2dp #000000); } "
        "#watchb .key { font-size: 15dp; padding: 0 6dp; margin: 0 2dp; border: 1dp #c8ccd4; border-radius: 4dp; "
        "background-color: #2a2e38; font-effect: none; } "
        "#watchb .pill { display: inline-block; padding: 4dp 14dp; background-color: #0b0d12d9; border: 1dp #000000; border-radius: 16dp; } "
        ".mic { width: 15dp; height: 15dp; margin: 0 0 3.5dp 5dp; } " // (team voice, after the name: as the platform's icon, the capitals' height on their line)
        ".plat { width: 15dp; height: 15dp; margin: 0 6dp 3.5dp 0; } .noplat { width: 15dp; height: 15dp; margin: 0 6dp 3.5dp 0; } " // (as the flag: the capitals' height, on their line)
        ".badges { display: flex; justify-content: flex-end; height: 19dp; margin-bottom: 3dp; } " // (a seat's badges, under it)
        ".badge { font-size: 13dp; line-height: 16dp; height: 16dp; padding: 0 6dp; margin-left: 4dp; border-radius: 8dp; "
        "border: 1dp #000000; font-effect: none; } .badge.mode { background-color: #3a3f4a; color: #ffffff; } "
        ".badge.g { background-color: #5fd35f; color: #0d2a0d; } .badge.y { background-color: #ffd34a; color: #2a2000; } "
        ".badge.r { background-color: #e05555; color: #ffffff; } "
        ".pills { display: flex; justify-content: flex-end; height: 22dp; margin: 2dp 0 4dp 0; } "
        ".pill { font-size: 15dp; line-height: 18dp; height: 18dp; padding: 0 8dp; margin-left: 5dp; border-radius: 9dp; "
        "border: 1dp #000000; } "
        ".pill.delay { background-color: #3a3f4a; color: #ffffff; } "
        // (a spectator's switch taking a while: the game dimmed, still running, the new player named over it)
        "#swcover { display: none; position: absolute; left: 0; top: 0; width: 100%; height: 100%; background-color: #000000cc; } "
        // (a long line wrapped, clear of the seat list at the right, in a 4:3 window too)
        "#swcover .t { position: absolute; left: 26%; width: 48%; top: 44%; text-align: center; font-size: 40dp; color: #ffd34a; "
        "font-effect: outline(2dp #000000); } "
        // (every other player lost at once: the game held under it, Menu::set_lost; its button fills as it's held)
        "#lost { display: none; position: absolute; left: 0; top: 0; width: 100%; height: 100%; background-color: #000000cc; } "
        "#lost .box { position: absolute; left: 0; width: 100%; top: 30%; text-align: center; } "
        "#lost .title { display: block; font-size: 40dp; color: #ffd34a; font-effect: outline(2dp #000000); } "
        "#lost .line { display: block; margin-top: 12dp; font-size: 24dp; color: #ffffff; font-effect: outline(2dp #000000); } "
        // (a pill that is itself the loading bar, its track and its glossy fill: the owner's choice, 2026-12-21)
        "#lobtn { display: block; position: relative; width: 460dp; height: 44dp; margin: 32dp auto 0 auto; "
        "border: 2dp #5d636e; border-radius: 24dp; decorator: vertical-gradient(#08090c #262a33); } "
        "#lofill { position: absolute; left: 0; top: 0; height: 100%; width: 0%; } "
        "#lofill .gt { border-radius: 22dp 0dp 0dp 0dp; } #lofill .gb { border-radius: 0dp 0dp 0dp 22dp; } "
        "#lofill.full .gt { border-radius: 22dp 22dp 0dp 0dp; } #lofill.full .gb { border-radius: 0dp 0dp 22dp 22dp; } "
        "#lolabel { position: absolute; left: 0; top: 0; width: 100%; line-height: 44dp; text-align: center; font-size: 24dp; "
        "color: #ffffff; font-effect: outline(2dp #000000); } "
        "#lolabel .key { font-size: 17dp; padding: 1dp 8dp; margin: 0 3dp; border: 1dp #c8ccd4; border-radius: 5dp; "
        "background-color: #2a2e38; font-effect: none; } "
        "#lonote { display: block; width: 760dp; margin: 16dp auto 0 auto; font-size: 19dp; color: #c8ccd4; font-effect: outline(2dp #000000); } "
        "#loading { display: none; position: absolute; left: 0; top: 0; width: 100%; height: 100%; background-color: #0b0d12; } "
        "#loading .box { position: absolute; left: 0; width: 100%; top: 42%; text-align: center; } "
        "#loading .title { display: block; font-size: 44dp; color: #ffd34a; font-effect: outline(2dp #000000); } "
        "#loading .detail { display: block; margin-top: 10dp; font-size: 22dp; color: #c8ccd4; } "
        "#lbar { display: block; width: 420dp; height: 22dp; margin: 18dp auto 0 auto; decorator: vertical-gradient(#08090c #262a33); "
        "border: 2dp #000000; border-radius: 11dp; } "
        "#lfill { display: block; height: 100%; width: 0%; } "
        "#lfill .gt { border-radius: 9dp 0dp 0dp 0dp; } #lfill .gb { border-radius: 0dp 0dp 0dp 9dp; } "
        "#lfill.full .gt { border-radius: 9dp 9dp 0dp 0dp; } #lfill.full .gb { border-radius: 0dp 0dp 9dp 9dp; } "
        "#lpct { display: block; margin-top: 8dp; font-size: 26dp; color: #ffffff; font-effect: outline(2dp #000000); } "
        "#lsub { display: block; margin-top: 4dp; font-size: 20dp; color: #8d939e; } "
        "#lsteps { display: block; margin-top: 22dp; font-size: 20dp; color: #5d636e; } "
        "#lsteps .done { color: #5fd35f; } #lsteps .now { color: #ffffff; } #lsteps .sep { color: #3d424c; padding: 0 10dp; } "
        // (the loading screen as a question, Menu::set_loading_buttons: the start's ROM set; the reason in red)
        "#loading .detail.problem { color: #ff7a6a; } "
        "#lbtns { display: block; margin-top: 26dp; } "
        "#lbtns .b { display: block; width: 360dp; margin: 10dp auto 0 auto; padding: 7dp 0; font-size: 26dp; color: #c8ccd4; "
        "border: 2dp #3a3f4a; border-radius: 8dp; background-color: #14171e; } "
        "#lbtns .b.sel { color: #0b0d12; background-color: #ffd34a; border-color: #000000; } "
        "</style></head><body><div id=\"loading\"><div class=\"box\"><span class=\"title\" id=\"ltitle\"></span>"
        "<span id=\"lsub\"></span>"
        "<div id=\"lbar\"><div id=\"lfill\"><div class=\"gt\"></div><div class=\"gb\"></div></div></div><span id=\"lpct\"></span>"
        "<span class=\"detail\" id=\"ldetail\"></span><div id=\"lsteps\"></div><div id=\"lbtns\"></div></div></div>"
        "<div id=\"lost\"><div class=\"box\"><span class=\"title\" id=\"lotitle\"></span><span class=\"line\" id=\"loline\"></span>"
        "<div id=\"lobtn\"><div id=\"lofill\"><div class=\"gt\"></div><div class=\"gb\"></div></div><div id=\"lolabel\"></div></div>"
        "<span id=\"lonote\"></span></div></div>"
        "<div id=\"swcover\"><span class=\"t\" id=\"swtext\"></span></div><div id=\"corner\"><div id=\"fps\"></div></div><div id=\"net\"></div><div id=\"watchb\"></div></body></rml>");
    // A touch screen's controls (Menu::set_touch): discs placed in the window's pixels, see-through; the menu's button
    // the owner's "B", an orange ring with two bars as the menu's own orange.
    impl_->touch = impl_->ctx->LoadDocumentFromMemory(
        "<rml><head><style>"
        "body { width: 100%; height: 100%; font-family: \"Barlow Condensed\"; font-weight: 600; pointer-events: none; } "
        // (each disc a smooth white disc and ring, tinted: .f the inside, .r the ring; RmlUi's round borders are jagged)
        ".d { position: absolute; display: block; text-align: center; color: #ffffff; } "
        ".d img { position: absolute; display: block; } "
        ".t { position: absolute; display: block; left: 0; top: 0; width: 100%; } "
        ".btn .f { image-color: #10131a80; } .btn .r { image-color: #ffffffa0; } .btn { color: #ffffffd0; } "
        ".btn.down .f { image-color: #ff7a2ed0; } .btn.down .r { image-color: #ffffff; } .btn.down { color: #ffffff; } "
        ".small .f { image-color: #10131a80; } .small .r { image-color: #ffffff80; } .small { color: #ffffffc0; } "
        ".small.down .f { image-color: #ff7a2ed0; } .small.down { color: #ffffff; } "
        ".m { image-color: #ffffffc0; } .down .m { image-color: #ffffff; } "
        ".base .f { image-color: #ffffff14; } .base .r { image-color: #ffffff50; } "
        ".base.down .f { image-color: #ffffff22; } .base.down .r { image-color: #ffffff80; } "
        ".knob .f { image-color: #ffffff40; } .knob .r { image-color: #ffffff90; } "
        ".knob.down .f { image-color: #ff7a2eb0; } .knob.down .r { image-color: #ffffff; } "
        ".pause .f { image-color: #140a058c; } .pause .r { image-color: #ff7a2e; } .pause.down .f { image-color: #ff7a2e60; } "
        ".bar { position: absolute; display: block; background-color: #ff7a2e; } "
        // (arranging the buttons: the game dimmed under them, the bar's words)
        ".text { color: #ffffffe8; white-space: nowrap; } "
        "</style></head><body></body></rml>");
    if (impl_->touch) impl_->touch->PushToBack();
    return true;
}

void Menu::set_touch(const std::vector<TouchDisc>& discs) {
    if (!impl_->touch) return;
    // (in the window's pixels: the context's px are its pixels)
    auto px = [](float v) { return std::to_string(static_cast<int>(std::lround(v))) + "px"; };
    std::string rml;
    for (const TouchDisc& d : discs) {
        if (d.kind == TouchDisc::shade) {
            const Rml::Vector2i size = impl_->ctx->GetDimensions();
            rml += "<div class=\"d shade\" style=\"width: " + px(static_cast<float>(size.x)) + "; height: " +
                   px(static_cast<float>(size.y)) + "; background-color: #00000090;\"></div>";
            continue;
        }
        if (d.kind == TouchDisc::text) {
            const float f = d.font > 0 ? d.font : d.r * 0.3f;
            rml += "<div class=\"d text\" style=\"left: " + px(d.x - d.r) + "; top: " + px(d.y - f * 0.7f) + "; width: " +
                   px(2 * d.r) + "; height: " + px(f * 1.4f) + "; line-height: " + px(f * 1.4f) + "; font-size: " + px(f) +
                   ";\">" + escape(d.label) + "</div>";
            continue;
        }
        const char* kind = d.kind == TouchDisc::button ? "btn" : d.kind == TouchDisc::small ? "small"
                           : d.kind == TouchDisc::stick_base ? "base" : d.kind == TouchDisc::stick_knob ? "knob" : "pause";
        // The ring: 10% of the radius on the pause button, 5% on the others (assets/ui/touch-ring-thick.png and
        // touch-ring.png); the inside a disc filling the ring's hole, overlapping it a little so no gap shows
        const bool thick = d.kind == TouchDisc::pause;
        const float side = 2 * d.r, inset = d.r * (thick ? 0.1f : 0.05f) * 0.5f;
        rml += "<div class=\"d " + std::string(kind) + (d.down ? " down" : "") + "\" style=\"left: " + px(d.x - d.r) +
               "; top: " + px(d.y - d.r) + "; width: " + px(side) + "; height: " + px(side) + ";\">"
               "<img class=\"f\" src=\"touch-disc.png\" style=\"left: " + px(inset) + "; top: " + px(inset) + "; width: " +
               px(side - 2 * inset) + "; height: " + px(side - 2 * inset) + ";\"/>"
               "<img class=\"r\" src=\"" + (thick ? "touch-ring-thick.png" : "touch-ring.png") + "\" style=\"left: 0px; top: 0px; width: " +
               px(side) + "; height: " + px(side) + ";\"/>";
        if (d.kind == TouchDisc::pause) { // (two bars in the ring)
            const float bw = d.r * 0.2f, bh = d.r * 0.8f, gap = d.r * 0.18f, top = (side - bh) / 2;
            rml += "<div class=\"bar\" style=\"left: " + px(side / 2 - gap / 2 - bw) + "; top: " + px(top) + "; width: " + px(bw) +
                   "; height: " + px(bh) + ";\"></div><div class=\"bar\" style=\"left: " + px(side / 2 + gap / 2) + "; top: " +
                   px(top) + "; width: " + px(bw) + "; height: " + px(bh) + ";\"></div>";
        } else if (d.mic) {
            const float m = d.r * 1.05f;
            rml += "<img class=\"m\" src=\"touch-mic.png\" style=\"left: " + px(d.r - m / 2) + "; top: " + px(d.r - m / 2) + "; width: " +
                   px(m) + "; height: " + px(m) + ";\"/>";
        } else if (!d.label.empty()) {
            rml += "<div class=\"t\" style=\"height: " + px(side) + "; line-height: " + px(side) + "; font-size: " +
                   px(d.font > 0 ? d.font : d.r * (d.kind == TouchDisc::small ? 0.5f : 0.42f)) + ";\">" + escape(d.label) + "</div>";
        }
        rml += "</div>";
    }
    if (rml != touch_rml_) {
        touch_rml_ = rml;
        impl_->touch->SetInnerRML(rml); // (the document is its body)
    }
    // The frame rate's corner (top right) moved left of the menu's button while that is drawn (it sat on it)
    float corner_right = -1;
    for (const TouchDisc& d : discs)
        if (d.kind == TouchDisc::pause) corner_right = static_cast<float>(impl_->ctx->GetDimensions().x) - (d.x - d.r) + d.r * 0.4f;
    if (corner_right != corner_right_ && impl_->fps) {
        corner_right_ = corner_right;
        if (Rml::Element* corner = impl_->fps->GetElementById("corner")) {
            if (corner_right < 0) corner->RemoveProperty("right");
            else corner->SetProperty("right", px(corner_right));
        }
    }
    const bool shown = !discs.empty();
    if (shown != touch_shown_) {
        touch_shown_ = shown;
        if (shown) impl_->touch->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
        else impl_->touch->Hide();
        impl_->touch->PushToBack(); // (under the menu and the corner's)
    }
}

void Menu::set_pad(bool on) {
    if (on && !impl_->pad_ctx && impl_->ctx) { // (made when first needed: its pictures only on a device that shows them)
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(impl_->window, &w, &h);
        impl_->pad_ctx = Rml::CreateContext("pad", Rml::Vector2i(w, h));
        if (!impl_->pad_ctx) return;
        impl_->pad = impl_->pad_ctx->LoadDocumentFromMemory(
            "<rml><head><style>"
            "body { width: 100%; height: 100%; font-family: \"Barlow Condensed\"; font-weight: 600; pointer-events: none; } "
            "div, img { display: block; position: absolute; } "
            "#fire { left: 0; top: 0; width: 100%; height: 100%; decorator: image( pad-fire.png cover center center ); } "
            "#logo { left: 50%; top: 36%; width: 378dp; height: 378dp; margin-left: -189dp; margin-top: -189dp; } "
            "#dark { display: none; left: 0; top: 0; width: 100%; height: 100%; background-color: #000000dc; } "
            "#controls { left: 0; top: 0; width: 100%; height: 100%; } "
            "body.dim #dark { display: block; } "
            "body.menu #logo, body.menu #controls { display: none; } "
            ".d { text-align: center; color: #f1ece8; } "
            ".t { left: 0; top: 0; width: 100%; font-effect: shadow(0dp 1dp #000000); } "
            ".down { color: #ffffff; } "
            ".bar { background-color: #ff8a35; } .down .bar { background-color: #ffffff; } "
            ".text { color: #ffffffe8; white-space: nowrap; } "
            ".shade { left: 0; top: 0; width: 100%; height: 100%; background-color: #00000090; } "
            "</style></head><body><div id=\"fire\"></div><img id=\"logo\" src=\"pad-logo.png\"/><div id=\"dark\"></div>"
            "<div id=\"controls\"></div></body></rml>");
        if (!impl_->pad) return;
        impl_->pad->Show();
    }
    pad_on_ = on && impl_->pad;
    pad_changed_ = true;
    if (pad_on_) set_touch({}); // (none over the game)
}

void Menu::set_pad_controls(const std::vector<TouchDisc>& discs, bool dim) {
    if (!pad_on_) return;
    if (const std::string state = open_ ? "menu" : dim ? "dim" : ""; state != pad_state_) {
        pad_state_ = state;
        impl_->pad->SetClassNames(state);
        pad_changed_ = true;
    }
    auto px = [](float v) { return std::to_string(static_cast<int>(std::lround(v))) + "px"; };
    auto box = [&](float x, float y, float w, float h) {
        return "left: " + px(x) + "; top: " + px(y) + "; width: " + px(w) + "; height: " + px(h) + ";";
    };
    std::string rml;
    for (const TouchDisc& d : discs) {
        if (d.kind == TouchDisc::shade) {
            rml += "<div class=\"shade\"></div>";
            continue;
        }
        if (d.kind == TouchDisc::text) {
            const float f = d.font > 0 ? d.font : d.r * 0.3f;
            rml += "<div class=\"d text\" style=\"" + box(d.x - d.r, d.y - f * 0.7f, 2 * d.r, f * 1.4f) + " line-height: " +
                   px(f * 1.4f) + "; font-size: " + px(f) + ";\">" + escape(d.label) + "</div>";
            continue;
        }
        const float side = 2 * d.r, half = d.r * 200 / 130; // (the picture: its disc's radius 130 of 400 x 400)
        const char* picture = d.kind == TouchDisc::pause ? "pad-pause.png" : d.kind == TouchDisc::stick_base ? "pad-base.png"
                              : d.down ? "pad-button-down.png" : "pad-button.png";
        rml += std::string("<div class=\"d") + (d.down ? " down" : "") + "\" style=\"" + box(d.x - d.r, d.y - d.r, side, side) +
               "\"><img src=\"" + picture + "\" style=\"" + box(d.r - half, d.r - half, 2 * half, 2 * half) + "\"/>";
        if (d.kind == TouchDisc::pause) { // (two bars in the ring)
            const float bw = d.r * 0.2f, bh = d.r * 0.8f, gap = d.r * 0.18f, top = (side - bh) / 2;
            rml += "<div class=\"bar\" style=\"" + box(d.r - gap / 2 - bw, top, bw, bh) + "\"></div><div class=\"bar\" style=\"" +
                   box(d.r + gap / 2, top, bw, bh) + "\"></div>";
        } else if (d.mic) {
            const float m = d.r * 1.05f;
            rml += "<img src=\"touch-mic.png\" style=\"" + box(d.r - m / 2, d.r - m / 2, m, m) + "\"/>";
        } else if (!d.label.empty()) {
            rml += "<div class=\"t\" style=\"height: " + px(side) + "; line-height: " + px(side) + "; font-size: " +
                   px(d.font > 0 ? d.font : d.r * (d.kind == TouchDisc::small ? 0.5f : 0.42f)) + ";\">" + escape(d.label) + "</div>";
        }
        rml += "</div>";
    }
    if (rml == pad_rml_) return;
    pad_rml_ = rml;
    if (Rml::Element* controls = impl_->pad->GetElementById("controls")) controls->SetInnerRML(rml);
    pad_changed_ = true;
}

bool Menu::pad_due() const { return pad_on_ && (pad_changed_ || open_ || SDL_GetTicks() - pad_drawn_at_ >= 1000); }

void Menu::render_pad(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swapchain, uint32_t width, uint32_t height) {
    if (!pad_on_ || width == 0 || height == 0) return;
    pad_changed_ = false;
    pad_drawn_at_ = SDL_GetTicks();
    impl_->pad_height = static_cast<int>(height);
    impl_->pad_ctx->SetDimensions(Rml::Vector2i(static_cast<int>(width), static_cast<int>(height)));
    impl_->pad_ctx->SetDensityIndependentPixelRatio(static_cast<float>(height) / 720.0f);
    impl_->pad_ctx->Update();
    impl_->gfx->BeginFrame(cmd, swapchain, width, height);
    impl_->pad_ctx->Render();
    impl_->gfx->EndFrame();
    if (!open_) return;
    // The menu over it: the page as the monitor has it, as tall as this screen, its left side (where the menu is; this
    // screen is narrower); smaller only where the menu and what stands beside it (its left margin and 900dp) don't fit.
    const Rml::Vector2i page = impl_->ctx->GetDimensions();
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const float pw = static_cast<float>(page.x), ph = static_cast<float>(page.y);
    const float needed = std::min(pw, 0.09f * pw + 840.0f * ph / 720.0f);
    impl_->pad_scale = std::min(h / ph, w / needed);
    impl_->pad_x = 0;
    impl_->pad_y = (ph - h / impl_->pad_scale) / 2;
    impl_->gfx->BeginFrame(cmd, swapchain, width, height, impl_->pad_x, impl_->pad_y, impl_->pad_scale);
    impl_->ctx->Render();
    impl_->gfx->EndFrame();
}

void Menu::to_page(SDL_WindowID window, float& x, float& y) const {
    SDL_Window* other = pad_on_ && window != SDL_GetWindowID(impl_->window) ? SDL_GetWindowFromID(window) : nullptr;
    const float d = SDL_GetWindowPixelDensity(other ? other : impl_->window);
    x *= d, y *= d;
    if (!pad_on_) return;
    if (other) x /= impl_->game_scale, y /= impl_->game_scale;
    else x = impl_->pad_x + x / impl_->pad_scale, y = impl_->pad_y + y / impl_->pad_scale;
}

void Menu::show_corner() {
    if (!impl_->fps) return;
    // (the seat list not over the joining and the lost connection screens, which say it themselves, or while it isn't
    // known who's there; back as soon as they go: the owner's choice, 2026-12-21)
    if (Rml::Element* e = impl_->fps->GetElementById("net")) e->SetProperty("display", loading_shown_ || lost_shown_ ? "none" : "block");
    if (fps_shown_ || net_shown_ || loading_shown_ || banner_shown_ || cover_shown_ || lost_shown_)
        impl_->fps->Show(Rml::ModalFlag::None, Rml::FocusFlag::None); // (the focus left with the menu)
    else impl_->fps->Hide();
}

// (the arcade's difficulty levels as the game's test menu names them: tools::ArcadeSettings::kDifficultyNames)
constexpr const char* kDifficultyPills[] = {"EASIEST", "EASY", "NORMAL", "HARD", "HARDEST"};

void Menu::set_net(const std::vector<NetRow>& rows, const std::string& header, const NetPills& pills) {
    if (!impl_->fps) return;
    // (the spectators: an eye and their count after the header, in its colour; the input delay: each player's own now,
    // in their badges)
    // (a row centred on the text's middle: the eye on it, not on the baseline; text in spans, as a flex box draws no
    // loose text)
    std::string rml = header.empty() ? std::string()
                                     : "<div class=\"head\"><span>" + escape(header) + "</span>" +
                                           (pills.watchers > 0 ? "<img class=\"eye\" sprite=\"eye\"/><span>" + std::to_string(pills.watchers) + "</span>"
                                                               : std::string()) +
                                           (pills.difficulty >= 0 && pills.difficulty < 5
                                                ? "<span class=\"diff d" + std::to_string(pills.difficulty) + "\">" +
                                                      std::string(kDifficultyPills[pills.difficulty]) + "</span>"
                                                : std::string()) +
                                           "</div>";
    // (a platform's icon, then a flag, between the seat and the name; the icon in the row's colour, as its text; each
    // row right-aligned, its parts as wide as they are)
    auto has_flag = [&](const NetRow& r) { return impl_->flags.count(r.country) != 0; };
    for (const NetRow& r : rows) {
        static const char* const kLooks[] = {"you", "player", "fresh", "dim"};
        static const char* const kTints[] = {"#ffd34a", "#ffffff", "#7fe07f", "#9a9a9a"};
        rml += "<div class=\"seat " + std::string(kLooks[static_cast<int>(r.look)]) + "\"><span class=\"p\">" + escape(r.seat) + "</span>";
        if (!r.platform.empty())
            rml += "<img class=\"plat\" sprite=\"platform-" + escape(r.platform) + "\" style=\"image-color: " +
                   kTints[static_cast<int>(r.look)] + ";\"/>";
        if (has_flag(r)) rml += "<img class=\"flag\" sprite=\"flag-" + r.country + "\"/>";
        rml += "<span class=\"name\">" + escape(r.name) + "</span>";
        // (team voice: the microphone after the name, before the time (whose width stays as it is): the owner's choices)
        if (r.mic >= 0)
            rml += std::string("<img class=\"mic\" sprite=\"") + (r.mic == 0 ? "mic-off" : "mic") + "\" style=\"image-color: " +
                   (r.mic == 2 ? "#5fd35f" : r.mic == 1 ? "#ffffff" : "#9a9a9a") + ";\"/>";
        if (!r.status.empty()) { // (our own row: none, its name at the right edge as the others' bars)
            rml += "<span class=\"st\">" + escape(r.status) + "</span>";
            if (r.progress >= 0)
                rml += "<span class=\"pbar green\"><span class=\"pfill" + std::string(r.progress >= 100 ? " full" : "") +
                       "\" style=\"width: " + std::to_string(std::clamp(r.progress, 0, 100)) + "%;\">" + kGloss + "</span></span>";
        } else if (r.bars >= 0) {
            // (the time against the bars, the gap after the name the same at any time; each digit as wide as any (the
            // font's aren't), and as many digit places as it has had until it has had fewer for 5 s: the name moves
            // only when the time keeps another number of digits a while, never back and forth: the owner's choice)
            std::string time;
            if (r.ms >= 0) {
                const std::string digits = std::to_string(r.ms);
                Impl::MsWidth& w = impl_->ms_width[r.seat];
                const auto now = std::chrono::steady_clock::now();
                if (digits.size() >= w.places) {
                    w.places = digits.size(), w.shorter_since = {};
                } else if (w.shorter_since == std::chrono::steady_clock::time_point{}) {
                    w.shorter_since = now;
                } else if (now - w.shorter_since > std::chrono::seconds(5)) {
                    w.places = digits.size(), w.shorter_since = {};
                }
                for (std::size_t k = digits.size(); k < w.places; ++k) time += "<span class=\"dg\"></span>";
                for (const char d : digits) time += std::string("<span class=\"dg\">") + d + "</span>";
                time += "&nbsp;ms";
            }
            rml += "<div class=\"conn\"><span class=\"ms\">" + time + "</span><div class=\"bars " + (r.bars >= 3 ? "g" : r.bars == 2 ? "y" : "r") + "\">";
            for (int b = 0; b < 4; ++b) // (whole pixels: Impl::px)
                rml += "<div class=\"bar" + std::string(b < r.bars ? " on" : "") + "\" style=\"height: " + impl_->px(5 + 3 * b) +
                       "; width: " + impl_->px(3) + "; margin-left: " + impl_->px(1) + "; border-width: " + impl_->px(1) + ";\"></div>";
            rml += "</div></div>";
        }
        rml += "</div>";
        // (its badges on a line of their own under it: how its machine plays, and how often it was gone back for lately
        // (few green, some yellow, many red: the bands to be tuned with real networks))
        if (!r.mode.empty() || r.rollbacks >= 0 || r.talking) {
            rml += "<div class=\"badges\">";
            if (r.talking) rml += "<span class=\"badge g\">TALKING</span>";
            if (!r.mode.empty()) rml += "<span class=\"badge mode\">" + escape(r.mode) + "</span>";
            if (r.rollbacks >= 0)
                rml += "<span class=\"badge " + std::string(r.rollbacks <= 2 ? "g" : r.rollbacks <= 15 ? "y" : "r") + "\">RB " +
                       std::to_string(r.rollbacks) + "</span>";
            rml += "</div>";
        }
    }
    // (an arcade link game: the game's speed under the seats, a line and the same glossy bar as the others, its colour
    // by how it goes)
    if (!pills.speed_text.empty()) {
        const char* look = pills.speed_look == 'r' ? "r" : pills.speed_look == 'y' ? "y" : "g";
        rml += "<div class=\"sline " + std::string(look) + "\"><span>" + escape(pills.speed_text) + "</span></div>";
        if (pills.speed_pct >= 0) // (the glossy bar, its fill against the right end: the owner's choices, 2026-11-18)
            rml += "<div class=\"sline\"><span class=\"sbar" + std::string(pills.speed_look == 'r' ? " red" : pills.speed_look == 'y' ? "" : " green") +
                   "\"><span class=\"pfill" + std::string(pills.speed_pct >= 100 ? " full" : "") + "\" style=\"width: " +
                   std::to_string(std::clamp(pills.speed_pct, 0, 100)) + "%;\">" + kGloss +
                   "</span></span></div>";
    }
    net_shown_ = !rows.empty() || !header.empty();
    if (rml != net_rml_) {
        net_rml_ = rml;
        if (Rml::Element* e = impl_->fps->GetElementById("net")) e->SetInnerRML(rml);
    }
    show_corner();
}

void Menu::set_loading(const std::string& title, int percent, const std::string& detail, const std::string& sub,
                       const std::vector<std::string>& steps, int step) {
    if (!impl_->fps) return;
    const bool shown = !title.empty();
    if (Rml::Element* e = impl_->fps->GetElementById("loading")) e->SetProperty("display", shown ? "block" : "none");
    if (shown) {
        const int p = std::clamp(percent, 0, 100);
        if (Rml::Element* e = impl_->fps->GetElementById("ltitle")) e->SetInnerRML(escape(title));
        if (Rml::Element* e = impl_->fps->GetElementById("lbar")) e->SetProperty("display", percent >= 0 ? "block" : "none");
        if (Rml::Element* e = impl_->fps->GetElementById("lfill")) {
            e->SetProperty("width", std::to_string(p) + "%");
            e->SetClass("full", p >= 100); // (its end rounded only once full)
        }
        if (Rml::Element* e = impl_->fps->GetElementById("lpct"))
            e->SetInnerRML(percent >= 0 ? std::to_string(p) + "%" : std::string());
        if (Rml::Element* e = impl_->fps->GetElementById("ldetail")) e->SetInnerRML(escape(detail));
        if (Rml::Element* e = impl_->fps->GetElementById("lsub")) e->SetInnerRML(escape(sub));
        if (Rml::Element* e = impl_->fps->GetElementById("lsteps")) {
            std::string rml;
            for (std::size_t i = 0; i < steps.size(); ++i) {
                if (i) rml += "<span class=\"sep\">&gt;</span>";
                const int n = static_cast<int>(i);
                rml += std::string("<span class=\"") + (n < step ? "done" : n == step ? "now" : "next") + "\">" +
                       escape(steps[i]) + "</span>";
            }
            e->SetInnerRML(rml);
        }
    }
    loading_shown_ = shown;
    show_corner();
}

void Menu::set_loading_buttons(const std::vector<std::string>& buttons, int selected, bool problem) {
    if (!impl_->fps) return;
    if (Rml::Element* e = impl_->fps->GetElementById("ldetail")) e->SetClass("problem", problem);
    if (Rml::Element* e = impl_->fps->GetElementById("lbtns")) {
        std::string rml;
        for (std::size_t i = 0; i < buttons.size(); ++i)
            rml += std::string("<div class=\"b") + (static_cast<int>(i) == selected ? " sel" : "") + "\">" + escape(buttons[i]) + "</div>";
        e->SetInnerRML(rml);
    }
}

int Menu::loading_button_at(float x, float y) const {
    if (!impl_->fps || !loading_shown_) return -1;
    Rml::Element* list = impl_->fps->GetElementById("lbtns");
    if (!list) return -1;
    const float d = SDL_GetWindowPixelDensity(impl_->window); // (the context's pixels: the window's points times it)
    for (int i = 0; i < list->GetNumChildren(); ++i) {
        Rml::Element* b = list->GetChild(i);
        const Rml::Vector2f o = b->GetAbsoluteOffset(Rml::BoxArea::Border), s = b->GetBox().GetSize(Rml::BoxArea::Border);
        if (x * d >= o.x && y * d >= o.y && x * d < o.x + s.x && y * d < o.y + s.y) return i;
    }
    return -1;
}

void Menu::set_switch_cover(const std::string& text) {
    if (!impl_->fps) return;
    if (Rml::Element* e = impl_->fps->GetElementById("swtext")) e->SetInnerRML(escape(text));
    if (Rml::Element* e = impl_->fps->GetElementById("swcover")) e->SetProperty("display", text.empty() ? "none" : "block");
    cover_shown_ = !text.empty();
    show_corner();
}

void Menu::set_lost(const LostScreen& s) {
    if (!impl_->fps) return;
    const bool shown = !s.title.empty();
    if (!shown && !lost_shown_) return;
    auto text = [&](const char* id, const std::string& rml) {
        if (Rml::Element* e = impl_->fps->GetElementById(id)) e->SetInnerRML(rml);
    };
    if (shown && (s.title != lost_.title || s.line != lost_.line || !lost_shown_)) text("lotitle", escape(s.title)), text("loline", escape(s.line));
    if (shown && (s.key != lost_.key || s.button != lost_.button || !lost_shown_))
        text("lolabel", "Hold <span class=\"key\">" + escape(s.key) + "</span> " + escape(s.button));
    if (shown && (s.note != lost_.note || !lost_shown_)) text("lonote", escape(s.note));
    if (Rml::Element* e = impl_->fps->GetElementById("lofill")) {
        const int p = static_cast<int>(std::clamp(s.held, 0.0f, 1.0f) * 100.0f);
        e->SetProperty("width", std::to_string(p) + "%");
        e->SetClass("full", p >= 100);
        e->SetProperty("display", p > 0 ? "block" : "none");
    }
    if (shown != lost_shown_) {
        if (Rml::Element* e = impl_->fps->GetElementById("lost")) e->SetProperty("display", shown ? "block" : "none");
        lost_shown_ = shown;
        show_corner();
    }
    lost_ = s;
}

bool Menu::lost_button_at(float x, float y) const {
    Rml::Element* b = impl_->fps && lost_shown_ ? impl_->fps->GetElementById("lobtn") : nullptr;
    if (!b) return false;
    const float d = SDL_GetWindowPixelDensity(impl_->window);
    const Rml::Vector2f o = b->GetAbsoluteOffset(Rml::BoxArea::Border), z = b->GetBox().GetSize(Rml::BoxArea::Border);
    return x * d >= o.x && y * d >= o.y && x * d < o.x + z.x && y * d < o.y + z.y;
}

void Menu::set_watch_banner(const std::string& who, const std::string& note) {
    if (!impl_->fps) return;
    const bool shown = !who.empty() || !note.empty();
    if (Rml::Element* e = impl_->fps->GetElementById("watchb")) {
        if (!note.empty())
            e->SetInnerRML("<span class=\"pill\">" + escape(note) + "</span>");
        else if (!who.empty())
            e->SetInnerRML("<span class=\"pill\">WATCHING " + escape(who) + "&nbsp;&nbsp;<span class=\"key\">LEFT</span><span class=\"key\">RIGHT</span>"
                           " / <span class=\"key\">LB</span><span class=\"key\">RB</span>&nbsp;another player</span>");
        e->SetProperty("display", shown ? "block" : "none");
    }
    banner_shown_ = shown;
    show_corner();
}

void Menu::set_footer(const std::string& text) {
    if (impl_->doc)
        if (Rml::Element* e = impl_->doc->GetElementById("ver")) e->SetInnerRML(escape(text));
}

void Menu::set_fps(const std::string& text) {
    if (!impl_->fps) return;
    if (Rml::Element* e = impl_->fps->GetElementById("fps")) {
        e->SetInnerRML(escape(text));
        e->SetProperty("display", text.empty() ? "none" : "block");
    }
    fps_shown_ = !text.empty();
    show_corner();
}

// ---- A touch device's Back button (set_touch_back) ----
void Menu::set_touch_back(bool on) {
    touch_back_ = on;
    if (open_) show_back();
}

void Menu::show_back() {
    Rml::Element* b = impl_->doc ? impl_->doc->GetElementById("back") : nullptr;
    if (!b) return;
    // (not on the main page, the one with no name, whose first row is Resume; nor on a page with a Back or a Cancel of its
    // own, among its rows or an on-screen keyboard's keys: the owner, one is enough)
    back_shown_ = touch_back_ && !stack_.empty();
    if (back_shown_ && !capture_) {
        const MenuPage& p = stack_.back();
        const bool own = p.code || std::any_of(p.items.begin(), p.items.end(), [](const MenuItem& i) {
                             return !i.info && (i.label == "Back" || i.label == "Cancel");
                         });
        back_shown_ = !own && (stack_.size() > 1 || !p.name.empty());
    }
    if (!back_shown_) back_down_ = false;
    b->SetProperty("display", back_shown_ ? "block" : "none");
    b->SetClass("down", back_down_);
    b->SetInnerRML(capture_ ? "CANCEL" : "<span>&lt;</span>&nbsp;&nbsp;BACK");
}

bool Menu::back_at(float x, float y) const {
    Rml::Element* b = back_shown_ ? impl_->doc->GetElementById("back") : nullptr;
    if (!b) return false;
    const float more = 6 * impl_->ratio; // (a little round it too, for a finger: nothing else there takes a tap)
    const Rml::Vector2f o = b->GetAbsoluteOffset(Rml::BoxArea::Border), s = b->GetBox().GetSize(Rml::BoxArea::Border);
    return x >= o.x - more && y >= o.y - more && x < o.x + s.x + more && y < o.y + s.y + more;
}

// Its press: taken before the page's own (a capture and a text page take or leave the pointer as they like); acts as it's
// let go on it, so a finger can slide off.
bool Menu::back_event(const SDL_Event& e) {
    const bool motion = e.type == SDL_EVENT_MOUSE_MOTION;
    if (!motion && ((e.type != SDL_EVENT_MOUSE_BUTTON_DOWN && e.type != SDL_EVENT_MOUSE_BUTTON_UP) || e.button.button != SDL_BUTTON_LEFT))
        return false;
    if (e.type != SDL_EVENT_MOUSE_BUTTON_DOWN && !back_down_) return false;
    float x = motion ? e.motion.x : e.button.x, y = motion ? e.motion.y : e.button.y;
    to_page(motion ? e.motion.windowID : e.button.windowID, x, y);
    const bool on = back_at(x, y);
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && !on) {
        back_down_ = false;
        return false;
    }
    if (e.type != SDL_EVENT_MOUSE_BUTTON_UP) {
        back_down_ = true;
        impl_->doc->GetElementById("back")->SetClass("down", on);
        return true;
    }
    back_down_ = false;
    impl_->ctx->ProcessMouseMove(-1, -1, 0); // (a finger lifted: no pointer stays behind)
    if (on && !capture_) {
        pop();
    } else {
        if (on) capture_ = nullptr;
        build();
    }
    return true;
}

void Menu::open(MenuPage root) {
    if (!impl_->doc) return;
    back_down_ = false;
    stack_ = {std::move(root)};
    selected_stack_.clear();
    selected_ = first_selectable(stack_.back());
    build();
    impl_->doc->Show();
    open_ = true;
    SDL_ShowCursor();
}

void Menu::close() {
    if (!impl_->doc) return;
    capture_ = nullptr;
    impl_->doc->Hide();
    open_ = false;
    pressed_ = false, refresh_due_ = false, held_page_.reset();
    back_down_ = false;
    stack_.clear();
    if (text_input_on_) SDL_StopTextInput(impl_->window), text_input_on_ = false;
    SDL_HideCursor();
}

void Menu::push(MenuPage page) {
    back_down_ = false; // (another page: not the one pressed)
    selected_stack_.push_back(selected_);
    stack_.push_back(std::move(page));
    selected_ = first_selectable(stack_.back());
    build();
}

void Menu::pop() {
    capture_ = nullptr;
    back_down_ = false;
    if (stack_.size() <= 1) {
        close();
        return;
    }
    stack_.pop_back();
    selected_ = selected_stack_.back();
    selected_stack_.pop_back();
    build();
}

void Menu::replace(MenuPage page) {
    if (stack_.empty()) return;
    if (pressing()) { // (a row being pressed: put in place once it's let go, if its page is still the one shown)
        held_page_ = std::move(page), held_depth_ = stack_.size(), held_name_ = stack_.back().name;
        return;
    }
    held_page_.reset(); // (an older one still held: this is newer)
    stack_.back() = std::move(page);
    const MenuPage& p = stack_.back();
    const int rows = static_cast<int>(p.items.size());
    if (selected_ >= rows) selected_ = rows - 1;
    while (selected_ > 0 && p.items[static_cast<std::size_t>(selected_)].info) --selected_; // (a row that can be chosen)
    if (selected_ < 0 || (rows && p.items[static_cast<std::size_t>(selected_)].info)) selected_ = first_selectable(p);
    if (open_) build();
}

void Menu::refresh() {
    if (!open_) return;
    if (pressing()) {
        refresh_due_ = true;
        return;
    }
    // (the page left where a finger scrolled it, not back at the selected row)
    Rml::Element* rows = impl_->doc->GetElementById("rows");
    const float top = rows->GetScrollTop();
    build();
    if (!stack_.back().text && !stack_.back().code) rows->SetScrollTop(top);
}

// A finger or the button down on a row: the rows made again under it (a network game's page, four times a second) would
// lose the press, so they wait until it's let go (a few seconds at most, a release that never comes).
bool Menu::pressing() const { return pressed_ && SDL_GetTicks() - pressed_at_ < 3000; }

void Menu::released() {
    if (!open_ || stack_.empty()) {
        held_page_.reset(), refresh_due_ = false;
        return;
    }
    if (held_page_) {
        MenuPage page = std::move(*held_page_);
        held_page_.reset();
        if (stack_.size() == held_depth_ && stack_.back().name == held_name_) replace(std::move(page)), refresh_due_ = false;
    }
    if (std::exchange(refresh_due_, false)) refresh();
}

void Menu::build() {
    const MenuPage& p = stack_.back();
    show_back();
    std::string crumb;
    for (size_t i = 1; i < stack_.size(); i++) crumb += (i > 1 ? "  /  " : "") + stack_[i].name;
    impl_->doc->GetElementById("crumb")->SetInnerRML(escape(crumb));
    if (!p.side || p.text || p.code) { // (a page with a QR code fills it below; one with a side picture keeps its box)
        impl_->doc->GetElementById("qrbox")->SetInnerRML("");
        side_on_ = false;
    }
    // (SDL's text input on only on a text page: elsewhere a key is a key; on a Steam Deck it brings up the keyboard)
    if (p.text && !text_input_on_) SDL_StartTextInput(impl_->window), text_input_on_ = true;
    else if (!p.text && text_input_on_) SDL_StopTextInput(impl_->window), text_input_on_ = false;
    if (p.text) {
        build_text();
        return;
    }
    if (p.code) {
        build_code();
        return;
    }
    std::string rml;
    for (size_t i = 0; i < p.items.size(); i++) {
        const MenuItem& it = p.items[i];
        // (a save's row: its picture from the disk, as RmlUi joins a path: a drive's path whole; elsewhere one more '/',
        // as it takes one off an absolute path)
        std::string picture;
        if (it.tall) {
            std::string src = it.image;
            for (char& ch : src)
                if (ch == '\\') ch = '/';
#ifndef _WIN32
            if (!src.empty() && src[0] == '/') src = "/" + src;
#endif
            picture = src.empty() ? "<div class=\"thumb none\"></div>" : "<img class=\"thumb\" src=\"" + escape(src) + "\"/>";
        }
        if (it.button) { // (a button: a pill in the middle, its label only)
            // (a long label, "WAITING FOR <a 12-letter name> TO BE READY", in a smaller font: the pill's width holds ~34
            // capitals at its own size)
            rml += "<div class=\"row btn" + std::string(it.button_on ? " on" : "") + (it.dim ? " dim" : "") + (it.info ? " info" : "") +
                   (it.label.size() > 28 ? " long" : "") +
                   (static_cast<int>(i) == selected_ ? " selected" : "") + "\" id=\"r" + std::to_string(i) + "\"><span class=\"label\">" +
                   escape(it.label) + "</span></div>";
            continue;
        }
        rml += "<div class=\"row" + std::string(it.info ? " info" : "") + (it.meter ? " metered" : "") + (it.tall ? " tall" : "") + (it.dim ? " dim" : "") +
               (static_cast<int>(i) == selected_ ? " selected" : "") + "\" id=\"r" + std::to_string(i) + "\">" + picture +
               "<span class=\"label\">" +
               (impl_->flags.count(it.country) ? "<img class=\"flag\" sprite=\"flag-" + it.country + "\"/>" : std::string()) +
               (it.tall ? "<span class=\"line\">" + escape(it.label) + "</span><span class=\"detail\">" + escape(it.detail) + "</span>"
                        : escape(it.label)) +
               (it.watchers > 0 ? "<img class=\"eye\" sprite=\"eye\"/>" + std::to_string(it.watchers) : std::string()) + "</span>";
        if (it.estimate_ms >= 0) { // (the same bars as the seat list's, by the same bands)
            const int ms = it.estimate_ms, bars = ms < 40 ? 4 : ms < 80 ? 3 : ms < 140 ? 2 : 1;
            rml += "<span class=\"speed\"><span class=\"bars " + std::string(bars >= 3 ? "g" : bars == 2 ? "y" : "r") + "\">";
            for (int b = 0; b < 4; ++b)
                rml += "<span class=\"bar" + std::string(b < bars ? " on" : "") + "\" style=\"height: " + impl_->px(4 + 4 * b) +
                       "; width: " + impl_->px(4) + "; margin-left: " + impl_->px(2) + "; border-width: " + impl_->px(1) + ";\"></span>";
            rml += "</span><span>~" + std::to_string(ms) + " ms</span></span>"; // (its own span: loose text in a flex box isn't drawn)
        }
        // (a bar: its fill as wide as the share done; its end flat until it's full; an arcade link room's links coloured
        // by their grade, shorter beside a pill)
        const char* look = it.progress_look == 'g' ? " green" : it.progress_look == 'r' ? " red" : "";
        const std::string shorter = it.badge.empty() ? "" : " short";
        // (rounded once its end is in the track's rounded end (5dp: 2-5% of the bar), not only at 100: a link of 0.1 ms, 99%,
        // showed a flat end and a dark sliver there, the owner, 2026-12-15)
        const int round_from = shorter.empty() ? 97 : 95;
        if (it.progress >= 0)
            rml += "<span class=\"pbar" + shorter + look + "\"><span class=\"pfill" + std::string(it.progress >= round_from ? " full" : "") +
                   "\" style=\"width: " + std::to_string(std::clamp(it.progress, 0, 100)) + "%;\">" + kGloss + "</span></span>";
        const bool slider = it.slider_max > 0 && it.level;
        if (slider) { // (the bar's look; past the mark (100%) the fill orange)
            auto share = [&](int v) { return std::to_string(std::clamp(v * 100 / it.slider_max, 0, 100)); };
            const int level = std::clamp(it.level(), 0, it.slider_max), mark = it.slider_mark;
            const bool over = mark >= 0 && level > mark, full = level >= it.slider_max;
            rml += "<span class=\"pbar slider\"><span class=\"pfill" + std::string(full && !over ? " full" : "") +
                   "\" style=\"width: " + share(over ? mark : level) + "%;\">" + kGloss + "</span>";
            if (over)
                rml += "<span class=\"pfill over" + std::string(full ? " full" : "") + "\" style=\"left: " + share(mark) +
                       "%; width: " + share(level - mark) + "%;\">" + kGloss + "</span>";
            rml += "</span>";
        }
        if (it.meter) { // (a level meter: separate segments, lit green, yellow, red)
            const int lit = it.meter();
            rml += "<span class=\"meter\">";
            for (int s = 0; s < it.meter_segments; ++s)
                rml += std::string("<span class=\"seg") +
                       (s >= lit ? "" : s >= it.meter_red ? " r" : s >= it.meter_yellow ? " y" : " g") + "\"></span>";
            rml += "</span>";
        }
        if (it.toggle && it.value) { // (a switch: its knob at the right and green when on)
            const bool on = it.value() == "On";
            rml += std::string("<span class=\"switch") + (on ? " on\">" : "\">") +
                   "<span class=\"shade\"></span><span class=\"knob\">" + std::string(kGloss) + "</span></span>"; // (a groove: its flat fill, the shadow of its top edge, the knob glossy as the bars)
        } else if (it.value) {
            rml += slider || it.meter ? "<span class=\"value svalue\">" : it.progress >= 0 ? "<span class=\"value pvalue" + shorter + "\">" : "<span class=\"value\">"; // (beside a bar: a fixed width)
            if (it.change) rml += "<span class=\"arrow back\">&lt;&nbsp;&nbsp;</span>";
            rml += escape(it.value());
            if (it.change) rml += "<span class=\"arrow\">&nbsp;&nbsp;&gt;</span>";
            rml += "</span>";
        }
        if (!it.badge.empty()) // (a pill at the end: READY, WAITING)
            rml += "<span class=\"rbadge" + std::string(it.badge_look ? std::string(" ") + it.badge_look : std::string()) + "\">" +
                   escape(it.badge) + "</span>";
        rml += "</div>";
    }
    // (a QR code beside the rows, never under them (a short window would cut it): its modules as squares, a light
    // border of two around them)
    std::string qr;
    if (!p.qr.empty()) {
        const qrcodegen::QrCode code = qrcodegen::QrCode::encodeText(p.qr.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
        for (int y = -2; y < code.getSize() + 2; ++y) {
            qr += "<div class=\"qrrow\">";
            for (int x = -2; x < code.getSize() + 2; ++x) qr += code.getModule(x, y) ? "<span class=\"qm\"></span>" : "<span class=\"ql\"></span>";
            qr += "</div>";
        }
    }
    if (p.side) show_side();
    else impl_->doc->GetElementById("qrbox")->SetInnerRML(qr);
    impl_->doc->GetElementById("rows")->SetInnerRML(rml);
    scroll_to_selected();
    show_help();
}

// ---- A code page (MenuPage::code) ----
// The code's box, then the on-screen keyboard: its letters kCodeColumns a
// row, and a row of Back, Delete and Join (each a third of the width; Back: a mouse or a finger had no way back but Esc /
// B, the owner, 2026-12-15).
namespace {
constexpr int kCodeColumns = 8;
}

void Menu::build_code() {
    const CodeInput& c = *stack_.back().code;
    const int letters = static_cast<int>(c.alphabet.size());
    std::string rml = "<div id=\"codebox\">";
    for (std::size_t i = 0; i < c.length; ++i)
        rml += std::string("<span class=\"slot") + (i == c.text.size() ? " cur" : "") + "\">" +
               (i < c.text.size() ? escape(std::string(1, c.text[i])) : std::string("&nbsp;")) + "</span>";
    rml += "</div>";
    auto key = [&](int k, const std::string& text, const char* more) {
        rml += std::string("<span class=\"ckey") + more + (k == c.key ? " sel" : "") + "\" id=\"k" + std::to_string(k) + "\">" +
               escape(text) + "</span>";
    };
    for (int k = 0; k < letters; ++k) {
        if (k % kCodeColumns == 0) rml += "<div class=\"krow\">";
        const char letter = c.alphabet[static_cast<std::size_t>(k)];
        key(k, letter == ' ' ? std::string("SPACE") : std::string(1, letter), letter == ' ' ? " space" : "");
        if (k % kCodeColumns == kCodeColumns - 1 || k == letters - 1) rml += "</div>";
    }
    rml += "<div class=\"krow\">";
    key(letters + 2, "BACK", " third");
    key(letters, "DELETE", " third");
    key(letters + 1, c.done_label, c.text.size() >= c.min_length ? " third ready" : " third");
    rml += "</div>";
    impl_->doc->GetElementById("rows")->SetInnerRML(rml);
    impl_->doc->GetElementById("note")->SetInnerRML(escape(stack_.back().note));
}

// Another on-screen key selected, the keys left as they are: made again (build_code) as a finger went down on one, the
// key it pressed was gone before it lifted, so the first touch only selected and a second typed (the owner's iPad,
// 2026-12-11).
void Menu::select_key(int k) {
    CodeInput& c = *stack_.back().code;
    if (auto* old = impl_->doc->GetElementById("k" + std::to_string(c.key))) old->SetClass("sel", false);
    c.key = k;
    if (auto* e = impl_->doc->GetElementById("k" + std::to_string(k))) e->SetClass("sel", true);
}

void Menu::code_move(int dx, int dy) {
    CodeInput& c = *stack_.back().code;
    c.arrows = true;
    const int letters = static_cast<int>(c.alphabet.size());
    const int rows = (letters + kCodeColumns - 1) / kCodeColumns + 1; // (the last: Back, Delete, Join)
    const int last[3] = {letters + 2, letters, letters + 1};           // (its keys, left to right)
    const int under[3] = {1, kCodeColumns / 2, kCodeColumns - 2};      // (the letters' column above each)
    int row = c.key < letters ? c.key / kCodeColumns : rows - 1;
    int at = c.key == letters + 2 ? 0 : c.key == letters ? 1 : 2; // (in the last row)
    int col = c.key < letters ? c.key % kCodeColumns : under[at];
    if (row == rows - 1 && dx) at = (at + dx + 3) % 3, col = under[at];
    else col = (col + dx + kCodeColumns) % kCodeColumns;
    row = (row + dy + rows) % rows;
    if (row == rows - 1) c.key = last[dy ? col * 3 / kCodeColumns : at];
    else c.key = std::min(row * kCodeColumns + col, letters - 1);
    build_code();
}

void Menu::code_type(const std::string& typed) {
    CodeInput& c = *stack_.back().code;
    for (char ch : typed) {
        const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (c.text.size() < c.length && c.alphabet.find(up) != std::string::npos) c.text += up;
    }
    if (c.text.size() == c.length) c.key = static_cast<int>(c.alphabet.size()) + 1; // (full: on to the done key, for a pad)
    build_code();
}

void Menu::code_press(int k) {
    std::shared_ptr<CodeInput> c = stack_.back().code; // (kept: Join may pop the page)
    const int letters = static_cast<int>(c->alphabet.size());
    c->key = k;
    if (k == letters + 2) { // (Back)
        pop();
        return;
    }
    if (k < letters) {
        code_type(std::string(1, c->alphabet[static_cast<std::size_t>(k)]));
    } else if (k == letters) {
        if (!c->text.empty()) c->text.pop_back();
        build_code();
    } else if (c->text.size() >= c->min_length && c->done) {
        auto f = c->done;
        f(c->text);
    } else {
        build_code();
    }
}

// ---- A text page (MenuPage::text) ----
void Menu::build_text() {
    const TextInput& t = *stack_.back().text;
    std::string shown = escape(t.text);
    if (t.multiline)
        for (std::size_t at; (at = shown.find('\n')) != std::string::npos;) shown.replace(at, 1, "<br/>");
    impl_->doc->GetElementById("rows")->SetInnerRML(std::string("<div id=\"textbox\"") + (t.multiline ? " class=\"multi\"" : "") +
                                                    ">" + shown + "<span class=\"tcursor\">|</span></div>");
    impl_->doc->GetElementById("note")->SetInnerRML(escape(stack_.back().note));
}

void Menu::text_type(const std::string& typed) {
    TextInput& t = *stack_.back().text;
    for (std::size_t i = 0; i < typed.size();) { // (a character at a time: UTF-8's lead byte says how long)
        const unsigned char lead = static_cast<unsigned char>(typed[i]);
        const std::size_t n = lead < 0x80 ? 1 : lead >> 5 == 6 ? 2 : lead >> 4 == 14 ? 3 : lead >> 3 == 30 ? 4 : 1;
        std::string ch = typed.substr(i, n);
        i += n;
        if (ch == "\r") continue;
        if (ch == "\n" && !t.multiline) continue;
        if (ch == "\t") ch = " ";
        if (!t.allowed.empty() && (ch.size() != 1 || t.allowed.find(ch[0]) == std::string::npos)) continue;
        if (t.text.size() + ch.size() > t.max_bytes) break;
        t.text += ch;
    }
    build_text();
}

bool Menu::text_event(const SDL_Event& e) {
    TextInput& t = *stack_.back().text;
    switch (e.type) {
    case SDL_EVENT_TEXT_INPUT: text_type(e.text.text); return true;
    case SDL_EVENT_KEY_DOWN:
        switch (e.key.scancode) {
        case SDL_SCANCODE_ESCAPE: if (!e.key.repeat) pop(); return true;
        case SDL_SCANCODE_BACKSPACE:
            while (!t.text.empty() && (static_cast<unsigned char>(t.text.back()) & 0xC0) == 0x80) t.text.pop_back(); // (a whole character)
            if (!t.text.empty()) t.text.pop_back();
            build_text();
            return true;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            if (e.key.repeat) return true;
            if (t.multiline && (e.key.mod & SDL_KMOD_SHIFT)) {
                text_type("\n");
            } else if (t.done) {
                auto f = t.done;
                const std::string typed = t.text; // (a copy: done may close the page)
                f(typed);
            }
            return true;
        default: break;
        }
        if ((e.key.mod & SDL_KMOD_CTRL) && e.key.key == SDLK_V)
            if (char* clip = SDL_GetClipboardText()) {
                text_type(clip);
                SDL_free(clip);
            }
        return true; // (other keys: their text comes as text input)
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_SOUTH:
        case SDL_GAMEPAD_BUTTON_START:
            if (t.done) {
                auto f = t.done;
                const std::string typed = t.text;
                f(typed);
            }
            break;
        case SDL_GAMEPAD_BUTTON_EAST: pop(); break;
        case SDL_GAMEPAD_BUTTON_BACK:
        case SDL_GAMEPAD_BUTTON_GUIDE: close(); break;
        default: break;
        }
        return true;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
    case SDL_EVENT_MOUSE_WHEEL:
    case SDL_EVENT_KEY_UP: return true;
    default: return false;
    }
}

// The keyboard types (and pastes), Backspace deletes a letter, Delete all
// of them, Enter joins; the arrows, a pad and the mouse use the on-screen
// keyboard. Esc / B: back.
bool Menu::code_event(const SDL_Event& e) {
    CodeInput& c = *stack_.back().code;
    const int letters = static_cast<int>(c.alphabet.size());
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN: {
        switch (e.key.scancode) {
        case SDL_SCANCODE_ESCAPE: if (!e.key.repeat) pop(); return true;
        case SDL_SCANCODE_BACKSPACE: code_press(letters); return true;
        case SDL_SCANCODE_DELETE:
            c.text.clear();
            build_code();
            return true;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: // (after the arrows: the key chosen, as a pad's A; after typing: the done key)
            if (!e.key.repeat) code_press(c.arrows ? c.key : letters + 1);
            return true;
        case SDL_SCANCODE_SPACE: // (a space where the text may have one; else the on-screen key)
            if (c.alphabet.find(' ') != std::string::npos) code_type(" ");
            else if (!e.key.repeat) code_press(c.key);
            return true;
        case SDL_SCANCODE_LEFT: code_move(-1, 0); return true;
        case SDL_SCANCODE_RIGHT: code_move(+1, 0); return true;
        case SDL_SCANCODE_UP: code_move(0, -1); return true;
        case SDL_SCANCODE_DOWN: code_move(0, +1); return true;
        default: break;
        }
        const SDL_Keycode k = e.key.key ? e.key.key : SDL_GetKeyFromScancode(e.key.scancode, e.key.mod, false);
        bool typed = true; // (a letter typed: Enter is the done key again; Shift, Alt and other keys leave it as it was)
        if ((e.key.mod & SDL_KMOD_CTRL) && k == SDLK_V) {
            if (char* clip = SDL_GetClipboardText()) {
                code_type(clip);
                SDL_free(clip);
            }
        } else if (k >= SDLK_A && k <= SDLK_Z) {
            code_type(std::string(1, static_cast<char>('A' + (k - SDLK_A))));
        } else if (k >= SDLK_0 && k <= SDLK_9) {
            code_type(std::string(1, static_cast<char>('0' + (k - SDLK_0))));
        } else if (e.key.scancode >= SDL_SCANCODE_KP_1 && e.key.scancode <= SDL_SCANCODE_KP_9) {
            code_type(std::string(1, static_cast<char>('1' + (e.key.scancode - SDL_SCANCODE_KP_1))));
        } else if (e.key.scancode == SDL_SCANCODE_KP_0) {
            code_type("0");
        } else if (k == SDLK_MINUS || e.key.scancode == SDL_SCANCODE_KP_MINUS) {
            code_type((e.key.mod & SDL_KMOD_SHIFT) && k == SDLK_MINUS ? "_" : "-");
        } else if (k == SDLK_PERIOD || e.key.scancode == SDL_SCANCODE_KP_PERIOD) {
            code_type(".");
        } else {
            typed = false;
        }
        if (typed) c.arrows = false;
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: code_move(0, -1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: code_move(0, +1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: code_move(-1, 0); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: code_move(+1, 0); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: code_press(c.key); break;
        case SDL_GAMEPAD_BUTTON_EAST: pop(); break;
        case SDL_GAMEPAD_BUTTON_NORTH: code_press(letters); break;
        case SDL_GAMEPAD_BUTTON_START: code_press(letters + 1); break;
        case SDL_GAMEPAD_BUTTON_BACK:
        case SDL_GAMEPAD_BUTTON_GUIDE: close(); break;
        default: break;
        }
        return true;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        const int dir = e.gaxis.value < -16000 ? -1 : e.gaxis.value > 16000 ? 1 : 0;
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            if (dir && dir != stick_y_) code_move(0, dir);
            stick_y_ = dir;
        } else if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            if (dir && dir != stick_x_) code_move(dir, 0);
            stick_x_ = dir;
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL: return true;
    default: return false; // (the mouse: the keys' own events)
    }
}

// A long page scrolls inside #rows: the selected row kept in view.
void Menu::scroll_to_selected() {
    Rml::Element *rows = impl_->doc->GetElementById("rows"), *e = impl_->doc->GetElementById("r" + std::to_string(selected_));
    if (!rows || !e) return;
    impl_->doc->UpdateDocument(); // the rows' layout, for their positions
    const float top = e->GetOffsetTop(), h = e->GetOffsetHeight(), view = rows->GetClientHeight();
    float st = rows->GetScrollTop();
    if (top < st) st = top;
    else if (top + h > st + view) st = top + h - view;
    rows->SetScrollTop(st);
}

void Menu::capture(std::string prompt, std::function<bool(const SDL_Event&)> on_event) {
    capture_prompt_ = std::move(prompt);
    capture_ = std::move(on_event);
    show_back();
    show_help();
}

void Menu::show_help() {
    if (capture_) {
        impl_->doc->GetElementById("note")->SetInnerRML("<span class=\"key\">" + escape(capture_prompt_) + "</span>");
        return;
    }
    const MenuPage& p = stack_.back();
    const auto sel = static_cast<size_t>(selected_);
    const std::string& h = sel < p.items.size() && !p.items[sel].help.empty() ? p.items[sel].help : p.note;
    impl_->doc->GetElementById("note")->SetInnerRML(escape(h));
}

void Menu::show_side() {
    const MenuPage& p = stack_.back();
    if (!side_on_) {
        impl_->doc->GetElementById("qrbox")->SetInnerRML("<div id=\"sb\"></div><div id=\"sf\"></div>");
        side_on_ = true;
        side_fx_rml_.clear();
    }
    impl_->doc->GetElementById("sb")->SetInnerRML(p.side(selected_));
    const std::string fx = p.side_fx ? p.side_fx(selected_) : std::string();
    if (fx != side_fx_rml_) {
        side_fx_rml_ = fx;
        impl_->doc->GetElementById("sf")->SetInnerRML(fx);
    }
}

void Menu::select(int i) {
    const MenuPage& p = stack_.back();
    if (i < 0 || i >= static_cast<int>(p.items.size()) || p.items[static_cast<size_t>(i)].info || i == selected_) return;
    if (auto* old = impl_->doc->GetElementById("r" + std::to_string(selected_))) old->SetClass("selected", false);
    selected_ = i;
    if (auto* e = impl_->doc->GetElementById("r" + std::to_string(selected_))) e->SetClass("selected", true);
    if (p.side) show_side(); // (its picture follows the row)
    scroll_to_selected();
    show_help();
}

void Menu::move(int d) {
    const MenuPage& p = stack_.back();
    const int n = static_cast<int>(p.items.size());
    int i = selected_;
    for (int k = 0; k < n; k++) {
        i = (i + d + n) % n;
        if (!p.items[static_cast<size_t>(i)].info) {
            select(i);
            return;
        }
    }
}

void Menu::change(int d) {
    if (stack_.empty() || static_cast<size_t>(selected_) >= stack_.back().items.size()) return; // closed by a change
    auto f = stack_.back().items[static_cast<size_t>(selected_)].change; // a copy: it may rebuild the pages
    if (!f) return;
    f(d);
    refresh();
}

// A click: a step (the "<" down, anywhere else up), and from either end round
// to the other, so a choice that stops at its ends can't look stuck to a mouse.
void Menu::click_change(int d) {
    auto value = [&] {
        if (stack_.empty() || static_cast<size_t>(selected_) >= stack_.back().items.size()) return std::string("\x01gone");
        const MenuItem& it = stack_.back().items[static_cast<size_t>(selected_)];
        return it.value ? it.value() : std::string();
    };
    const std::string was = value();
    change(d);
    if (value() != was) return;
    for (int n = 0; n < 64; n++) { // at an end: to the other one
        const std::string at = value();
        if (at == "\x01gone") break;
        change(-d);
        if (value() == at) break;
    }
}

// A binding back to none: Delete on a keyboard, Y on a pad.
void Menu::clear() {
    if (stack_.empty() || static_cast<size_t>(selected_) >= stack_.back().items.size()) return;
    auto f = stack_.back().items[static_cast<size_t>(selected_)].clear;
    if (!f) return;
    f();
    refresh();
}

// (tests: the top page's first row whose label starts with `label` selected and pressed, as Enter on it)
bool Menu::press(const std::string& label) {
    if (stack_.empty() || stack_.back().code || stack_.back().text) return false;
    const auto& items = stack_.back().items;
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].label.rfind(label, 0) == 0 && items[i].activate) {
            select(static_cast<int>(i));
            activate();
            return true;
        }
    return false;
}

void Menu::activate() {
    const MenuItem& it = stack_.back().items[static_cast<size_t>(selected_)];
    if (it.activate) {
        auto f = it.activate; // a copy: it may push, pop or close
        f();
        if (open_) refresh();
    } else if (it.change) {
        change(+1);
    }
}

bool Menu::handle_event(const SDL_Event& e) {
    if (!open_) return false;
    if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) mouse_moved_ = false;
    if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) press_touch_ = false;
    if (back_shown_ && back_event(e)) return true;
    if (capture_) {
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.repeat) return true;
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) {
                capture_ = nullptr;
                build();
                return true;
            }
            [[fallthrough]];
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            auto f = capture_;
            if (f(e)) {
                capture_ = nullptr;
                build();
            }
            return true;
        }
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL: return true;
        default: break;
        }
    }
    if (!stack_.empty() && stack_.back().text && text_event(e)) return true;
    if (!stack_.empty() && stack_.back().code && code_event(e)) return true;
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        switch (e.key.scancode) {
        case SDL_SCANCODE_UP: move(-1); break;
        case SDL_SCANCODE_DOWN: move(+1); break;
        case SDL_SCANCODE_LEFT: change(-1); break;
        case SDL_SCANCODE_RIGHT: change(+1); break;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SPACE:
            if (static const bool tell = std::getenv("SPIKEOUT_MENU_KEYS") != nullptr; tell && !stack_.empty()) { // (tests driving it)
                std::printf("spikeout: menu: Enter on \"%s\" (item %d of %zu on \"%s\")%s\n",
                            static_cast<size_t>(selected_) < stack_.back().items.size() ? stack_.back().items[static_cast<size_t>(selected_)].label.c_str() : "?",
                            selected_, stack_.back().items.size(), stack_.back().name.c_str(), e.key.repeat ? " (a repeat)" : "");
                std::fflush(stdout);
            }
            if (!e.key.repeat) activate();
            break;
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_BACKSPACE:
            if (!e.key.repeat) pop();
            break;
        case SDL_SCANCODE_DELETE:
            if (!e.key.repeat) clear();
            break;
        default: break;
        }
        return true;
    case SDL_EVENT_KEY_UP: return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: move(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: move(+1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: change(-1); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: change(+1); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: activate(); break;
        case SDL_GAMEPAD_BUTTON_EAST: pop(); break;
        case SDL_GAMEPAD_BUTTON_NORTH: clear(); break;
        case SDL_GAMEPAD_BUTTON_START:
        case SDL_GAMEPAD_BUTTON_BACK:
        case SDL_GAMEPAD_BUTTON_GUIDE:
        case SDL_GAMEPAD_BUTTON_TOUCHPAD: close(); break;
        default: break;
        }
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_UP: return true;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        // The left stick moves like the d-pad, once per push.
        const int dir = e.gaxis.value < -16000 ? -1 : e.gaxis.value > 16000 ? 1 : 0;
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
            if (dir && dir != stick_y_) move(dir);
            stick_y_ = dir;
        } else if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
            if (dir && dir != stick_x_) change(dir);
            stick_x_ = dir;
        }
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        float x = e.motion.x, y = e.motion.y;
        to_page(e.motion.windowID, x, y);
        // A finger dragged on a touch screen (SDL's mouse made from it) scrolls a long page, as a phone's list; once
        // it has moved, lifting it is no tap.
        // A finger that went down on a slider drags its level, as the mouse does, and doesn't scroll (the owner's iPad,
        // 2026-12-16).
        if (e.motion.which == SDL_TOUCH_MOUSEID && touch_down_ && touch_slider_) {
            impl_->ctx->ProcessMouseMove(static_cast<int>(x), static_cast<int>(y), 0);
            return true;
        }
        if (e.motion.which == SDL_TOUCH_MOUSEID && touch_down_) {
            const float dy = y - touch_y_;
            touch_y_ = y;
            if (!touch_dragging_ && std::abs(y - touch_start_y_) > 12.0f * impl_->ratio) touch_dragging_ = true;
            if (touch_dragging_)
                if (Rml::Element* rows = impl_->doc ? impl_->doc->GetElementById("rows") : nullptr)
                    rows->SetScrollTop(rows->GetScrollTop() - dy);
            return true;
        }
        mouse_moved_ = true;
        impl_->ctx->ProcessMouseMove(static_cast<int>(x), static_cast<int>(y), 0);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        press_touch_ = e.button.which == SDL_TOUCH_MOUSEID;
        if (e.button.which == SDL_TOUCH_MOUSEID && e.button.button == SDL_BUTTON_LEFT) {
            float x = e.button.x, y = e.button.y;
            to_page(e.button.windowID, x, y);
            touch_down_ = true, touch_dragging_ = false, touch_y_ = touch_start_y_ = y;
            impl_->ctx->ProcessMouseMove(static_cast<int>(x), static_cast<int>(y), 0);
            touch_slider_ = false;
            for (Rml::Element* h = impl_->ctx->GetHoverElement(); h; h = h->GetParentNode())
                if (h->IsClassSet("slider")) {
                    touch_slider_ = true;
                    break;
                }
        }
        if (e.button.button == SDL_BUTTON_LEFT) {
            pressed_ = true, pressed_at_ = SDL_GetTicks();
            impl_->ctx->ProcessMouseButtonDown(0, 0);
        }
        else if (e.button.button == SDL_BUTTON_RIGHT) pop();
        return true;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.which == SDL_TOUCH_MOUSEID && touch_down_) {
            touch_down_ = false;
            touch_slider_ = false;
            if (touch_dragging_) impl_->ctx->ProcessMouseMove(-1, -1, 0); // (a drag, not a tap: released off every row)
        }
        if (e.button.button == SDL_BUTTON_LEFT) {
            pressed_ = false; // (what the click does is shown at once)
            impl_->ctx->ProcessMouseButtonUp(0, 0);
            released();
        }
        // (a finger lifted: no pointer stays behind. Left where the tap was, it was over a row of the page the tap
        // opened, selecting it: the owner, 2026-12-08, "always the same row position as the last click")
        if (e.button.which == SDL_TOUCH_MOUSEID) impl_->ctx->ProcessMouseMove(-1, -1, 0);
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        mouse_moved_ = false;
        if (e.wheel.y != 0) move(e.wheel.y > 0 ? -1 : +1);
        return true;
    default: return false;
    }
}

void Menu::render(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swapchain, uint32_t width, uint32_t height) {
    if ((!open_ && !fps_shown_ && !net_shown_ && !loading_shown_ && !banner_shown_ && !cover_shown_ && !lost_shown_ && !touch_shown_) || !impl_->ctx) return;
    // (on two screens (set_pad): laid out for the taller of them, so its text is sharp on both, and shown smaller here)
    const uint32_t tall = pad_on_ ? std::max(height, static_cast<uint32_t>(impl_->pad_height)) : height;
    const float scale = impl_->game_scale = tall == height ? 1.0f : static_cast<float>(height) / static_cast<float>(tall);
    const int wide = tall == height ? static_cast<int>(width) : static_cast<int>(std::lround(static_cast<float>(width) / scale));
    impl_->ctx->SetDimensions(Rml::Vector2i(wide, static_cast<int>(tall)));
    impl_->ratio = static_cast<float>(tall) / 720.0f;
    impl_->ctx->SetDensityIndependentPixelRatio(static_cast<float>(tall) / 720.0f);
    impl_->ctx->Update();
    impl_->gfx->BeginFrame(cmd, swapchain, width, height, 0, 0, scale);
    impl_->ctx->Render();
    impl_->gfx->EndFrame();
}

} // namespace ui
