// The window's settings, as the menu changes them: kept in settings.ini
// ("key = value") in the data folder, which is the program's own folder in
// portable mode (a file named portable.txt beside the program), else the
// user's (SDL_GetPrefPath: %APPDATA%, ~/Library/Application Support,
// ~/.local/share). Options on the command line win over them for that run.
#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace tools {

// What a player's keys and pad buttons do, in the I/O board's terms.
enum class Action { Coin, Start, Up, Down, Left, Right, Beat, Charge, Jump, Shift, Count };
constexpr std::size_t kActions = static_cast<std::size_t>(Action::Count);
constexpr std::array<const char*, kActions> kActionNames = {"Coin", "Start", "Up", "Down", "Left",
                                                            "Right", "Beat", "Charge", "Jump", "Shift"};
constexpr std::array<const char*, kActions> kActionKeys = {"coin", "start", "up", "down", "left",
                                                           "right", "beat", "charge", "jump", "shift"};

// The window's own keys (not the arcade's), the same for every player: a key each and a pad button each (issue 44).
// The menu's are Esc (always: never lost) and Settings::pad_menu_button.
enum class Hotkey { Save, Load, Screenshot, Talk, Count };
constexpr std::size_t kHotkeys = static_cast<std::size_t>(Hotkey::Count);
constexpr std::array<const char*, kHotkeys> kHotkeyNames = {"Save state", "Load state", "Screenshot", "Push-to-talk"};
constexpr std::array<const char*, kHotkeys> kHotkeyKeys = {"save", "load", "screenshot", "talk"};
constexpr std::array<int, kHotkeys> kDefaultHotkeys = {SDL_SCANCODE_F9, SDL_SCANCODE_F10, SDL_SCANCODE_F12, SDL_SCANCODE_T};
// Keys the window keeps for itself: Esc (the menu), F1 / F2 (the arcade's service and test buttons), F5-F8 (the
// board shown, several cabinets in one window)
constexpr bool reserved_key(int scancode) {
    return scancode == SDL_SCANCODE_ESCAPE || scancode == SDL_SCANCODE_F1 || scancode == SDL_SCANCODE_F2 ||
           (scancode >= SDL_SCANCODE_F5 && scancode <= SDL_SCANCODE_F8);
}

// A pad input an action is set to, as one number: 0 none, 1 + an SDL gamepad
// button, or kPadAxis + an axis * 2 (+ 1: its positive half; a trigger's only half).
constexpr int kPadAxis = 1000;
constexpr int pad_button(SDL_GamepadButton b) { return 1 + static_cast<int>(b); }
constexpr int pad_axis(SDL_GamepadAxis a, bool positive) { return kPadAxis + static_cast<int>(a) * 2 + (positive ? 1 : 0); }
constexpr std::array<int, kActions> kDefaultPad = {
    pad_button(SDL_GAMEPAD_BUTTON_BACK),      pad_button(SDL_GAMEPAD_BUTTON_START),
    pad_button(SDL_GAMEPAD_BUTTON_DPAD_UP),   pad_button(SDL_GAMEPAD_BUTTON_DPAD_DOWN),
    pad_button(SDL_GAMEPAD_BUTTON_DPAD_LEFT), pad_button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT),
    pad_button(SDL_GAMEPAD_BUTTON_SOUTH),     pad_button(SDL_GAMEPAD_BUTTON_WEST),
    pad_button(SDL_GAMEPAD_BUTTON_EAST),      pad_button(SDL_GAMEPAD_BUTTON_NORTH)};
// The hotkeys' pad buttons at first: Push-to-talk on the right stick pressed (as the DIY Game Lab fork's), the others none
constexpr std::array<int, kHotkeys> kDefaultHotkeyPads = {0, 0, 0, pad_button(SDL_GAMEPAD_BUTTON_RIGHT_STICK)};
constexpr bool valid_pad_input(int code) {
    return (code >= 0 && code <= SDL_GAMEPAD_BUTTON_COUNT) || (code >= kPadAxis && code < kPadAxis + SDL_GAMEPAD_AXIS_COUNT * 2);
}

constexpr bool menu_navigation_button(SDL_GamepadButton button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH:
    case SDL_GAMEPAD_BUTTON_EAST:
    case SDL_GAMEPAD_BUTTON_NORTH:
    case SDL_GAMEPAD_BUTTON_BACK:
    case SDL_GAMEPAD_BUTTON_START:
    case SDL_GAMEPAD_BUTTON_GUIDE:
    case SDL_GAMEPAD_BUTTON_TOUCHPAD:
    case SDL_GAMEPAD_BUTTON_DPAD_UP:
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return true;
    default: return false;
    }
}

// The least and the most the render scale goes to (0: Auto). On iOS (the owner, 2026-12-12) 4 at most: an M2 iPad Pro
// holds smooth motion's 120 pictures a second up to 3x, 60 at 4x. And no Auto: it goes by the window's size, not by what
// the device can draw. A saved 5 or 6 becomes 4; a saved Auto the default, 2x.
#ifdef SPIKEOUT_IOS
inline constexpr int kMinRenderScale = 1, kMaxRenderScale = 4;
#else
inline constexpr int kMinRenderScale = 0, kMaxRenderScale = 6;
#endif

struct Settings {
    // Display
#ifdef SPIKEOUT_IOS
    // (2x on iOS, the owner, 2026-12-08: Auto drew as large as the screen's pixels, 5-6x on an iPad, ~9 times 2x's work)
    int render_scale = 2;
#else
    int render_scale = 0;  // the 3D's size: 0 Auto (fits the window), else 1 to kMaxRenderScale times the arcade's 384 lines
#endif
    // Picture shape: 0 the arcade's (496 x 384), 1 the window's, 2 16:10, 3 16:9,
    // 4 21:9 (widescreen: the gameplay's 3D wider, the 2D in the middle)
    int picture_shape = 0;
    // An iPad with a monitor or a TV connected (tools/external_screen.hpp): the game on the monitor and the controls on
    // the iPad, or the iPad's screen mirrored; the picture shape while it's on the monitor (as picture_shape: its own)
    bool external_screen = true;
    int external_shape = 1;
    int antialiasing = 1;  // drawn this many times larger each way and averaged down (1: off)
    bool quads = true;     // quads drawn whole (on by default: the owner's choice, 2026-11-05)
    // Widescreen: the game's HUD (energy, score, credits, the other players, the radar) moved out to the corners of a
    // 16:9 picture (the owner's choice for issue 44: at most 16:9's, 21:9 too; off: as on the arcade's screen)
    bool hud_corners = false;
    bool gpu_3d = true;    // the 3D on the GPU (else in software)
    bool fullscreen = false;
    // The window as it was last left (not fullscreen): its size and place (0 x 0: the first start's, centred; the place
    // kNoPlace: the system's), and whether it was maximised (the size then the one to go back to)
    static constexpr int kNoPlace = -1000000;
    int window_w = 0, window_h = 0, window_x = kNoPlace, window_y = kNoPlace;
    bool window_maximized = false;
    bool show_fps = false; // the frames shown a second, in a corner
    // The buttons drawn on a touch screen (tools/touch_controls.hpp): 0 Auto (shown unless a controller is connected),
    // 1 always, 2 never. An iPad's Auto; a computer's never (its keyboard and pads), unless chosen.
#ifdef SPIKEOUT_IOS
    int touch_controls = 0;
#else
    int touch_controls = 2;
#endif
    // The touch stick: floating (its base where the left thumb goes down, following it past its edge) or fixed in its
    // drawn place (the owner, 2026-12-08)
    bool touch_stick_fixed = false;
    bool touch_save = false; // (a Save button among them: the owner, 2026-12-23, off unless wanted)
    // The touch buttons arranged by the player (Controls > Arrange touch buttons, the owner 2026-12-08): each one's
    // centre as fractions of the window, "x,y" for Shift, Beat, Charge, Jump, Coin, Start, the stick (and Save, once moved), apart by
    // spaces; empty: the usual layout. Their sizes in percent (the four buttons; the stick).
    std::string touch_layout;
    int touch_button_size = 100, touch_stick_size = 100;
    bool show_net = true;  // a network game's seats (players, their connection) under it
    bool check_updates = true; // at each start, ask GitHub whether a newer version is out (src/net/update.hpp)
    bool detailed_log = false; // the network and timing lines in spikeout.log too (SPIKEOUT_NET_DEBUG), from the next start
    // Network play's numbers after each game and the problems the game noticed sent to the project by the game itself
    // (tools/problem_report.hpp, part 2): -1 not asked yet, 0 no, 1 yes to network play's only (0.1.0-preview4's
    // question; asked again, as the question grew), 2 yes to any problem too (a crash, the start or a game alone standing
    // still; asked at the first start since 2026-11-12), 3 yes to how fast the game runs played alone too
    // (tools/solo_report.hpp; asked since 2026-12-12, a 1 or a 2 asked again, as the question grew)
    int send_reports = -1;
    // Smooth motion: a picture each refresh of the screen, the 3D placed
    // between the arcade's last two frames, a frame behind them
    // (m3::CameraBlend, docs/smooth-motion.md). Off (the default): the
    // arcade's own frames. The menu's Smooth motion; spikeout --smooth turns
    // it on for that run.
    bool smooth_motion = false;
    // Speakers (SpeakerSetup in spikeout.cpp): 0 stereo, 1 front and rear on one
    // output of four channels, 2 each pair on an output of its own (by name)
    int speakers = 0;
    std::string front_output, rear_output;
    int crt_colours = 0;   // the window's looks (gpu::Presenter::set_look): 0 off, 1-5 monitors
    int screen_filter = 0; // 0 off, 1 scanlines, 2 CRT
    int layers_2d = 1;     // the 2D layers scaled to the window (gpu::Presenter::set_layers): 0 sharp, 1 sharp-smooth, 2 smooth, 3 bicubic, 4 biquintic
    // and each mode's softness, 0-100 (gpu::Presenter::kSoftnessDefault: sharp-smooth's edge, 25 one window pixel; the
    // filters' mix with the sharp picture, 100 their whole; sharp's unused)
    std::array<int, 5> layers_softness{0, 25, 100, 100, 100};
    // Sound, in percent: overall (0-100), and the effects and music (0-200) under it
    int volume = 100, sound_volume = 100, music_volume = 100;
    // Team voice (tools/voice_chat.hpp, docs/voice.md): on (the others heard; the microphone opened only once Push-to-talk
    // is first pressed), Toggle (each press switches the microphone on or off; else held to talk), the voices' volume
    // (0-200 percent), and the echo canceller (the game's sound and the voices taken out of the microphone)
    bool voice_chat = true, voice_toggle = false, echo_cancel = true;
    int voice_volume = 100;
    // Network play: the name the others see (clean_name's; empty: this computer's user name)
    std::string player_name;
    // The ROM set: its zip (spikeofe.zip) or the folder of its files, in UTF-8 (empty: not chosen yet; chosen at the
    // first start and in the menu; a folder on the command line goes over it)
    std::string rom_path;
    // The JIT build: the folder its translation of the game is kept in, UTF-8 (empty: jit-cache in the data folder)
    std::string jit_cache;
    // Controls: two players' keys (SDL scancodes, 0: none)
    std::array<std::array<int, kActions>, 2> keys{{
        {SDL_SCANCODE_5, SDL_SCANCODE_1, SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
         SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V},
        {SDL_SCANCODE_6, SDL_SCANCODE_2, SDL_SCANCODE_I, SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_L,
         SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F},
    }};
    // Their pads' buttons (pad_input codes, 0: none; the left stick also moves unless an action has one of its axes)
    std::array<std::array<int, kActions>, 2> pad_buttons{{kDefaultPad, kDefaultPad}};
    // One more pad button that opens and closes the menu, on any player's pad (a pad_button code; 0: none, only the
    // usual ways). Never a menu navigation button nor one of any player's actions.
    int pad_menu_button = 0;
    // The hotkeys (Hotkey): their keys (SDL scancodes) and pad buttons (pad_button codes, any player's pad); 0: none
    std::array<int, kHotkeys> hotkey_keys = kDefaultHotkeys;
    std::array<int, kHotkeys> hotkey_pads = kDefaultHotkeyPads;
    // Which pad each player has (SDL's GUID as text; empty or not connected: the first connected not taken)
    std::array<std::string, 2> pads;
    static Settings defaults() { return {}; }
};

// Whether a pad input is one of any player's actions (every player, so more players on one computer later are covered
// by pad_buttons alone)
inline bool pad_input_used(const Settings& s, int code) {
    for (const auto& actions : s.pad_buttons)
        if (std::find(actions.begin(), actions.end(), code) != actions.end()) return true;
    return false;
}

// Whether a pad button is a hotkey's (`except`: that one's left out, the one being set)
inline bool pad_hotkey_used(const Settings& s, int code, std::size_t except = kHotkeys) {
    for (std::size_t h = 0; h < kHotkeys; ++h)
        if (h != except && s.hotkey_pads[h] == code) return true;
    return false;
}

// Whether a pad button can open the menu: a button (not a stick), not used to move in the menu, nobody's action, no
// hotkey's
inline bool menu_button_allowed(const Settings& s, int code) {
    return code > 0 && code <= SDL_GAMEPAD_BUTTON_COUNT &&
           !menu_navigation_button(static_cast<SDL_GamepadButton>(code - 1)) && !pad_input_used(s, code) &&
           !pad_hotkey_used(s, code);
}

// Whether a pad button can be hotkey `h`'s: a button, not one that opens the menu (Guide, the touchpad, the menu
// button), nobody's action, no other hotkey's
inline bool hotkey_pad_allowed(const Settings& s, std::size_t h, int code) {
    return code > 0 && code <= SDL_GAMEPAD_BUTTON_COUNT && code != pad_button(SDL_GAMEPAD_BUTTON_GUIDE) &&
           code != pad_button(SDL_GAMEPAD_BUTTON_TOUCHPAD) && code != s.pad_menu_button && !pad_input_used(s, code) &&
           !pad_hotkey_used(s, code, h);
}

// Whether a key is a hotkey's (`except` left out)
inline bool key_hotkey_used(const Settings& s, int scancode, std::size_t except = kHotkeys) {
    for (std::size_t h = 0; h < kHotkeys; ++h)
        if (h != except && s.hotkey_keys[h] == scancode) return true;
    return false;
}

// Whether a key can be hotkey `h`'s: not one the window keeps, nobody's action, no other hotkey's
inline bool hotkey_key_allowed(const Settings& s, std::size_t h, int scancode) {
    if (scancode <= 0 || scancode >= SDL_SCANCODE_COUNT || reserved_key(scancode) || key_hotkey_used(s, scancode, h)) return false;
    for (const auto& actions : s.keys)
        if (std::find(actions.begin(), actions.end(), scancode) != actions.end()) return false;
    return true;
}

// A player's name as the others see it (the owner's choice): up to
// kNameLength of kNameLetters, lower case made upper, anything else left
// out, no spaces at the ends. The menu's font has only Latin letters.
constexpr std::size_t kNameLength = 10;
constexpr const char* kNameLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_.";

inline std::string clean_name(const std::string& name) {
    std::string out;
    for (char c : name) {
        const char up = static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        if (up != '\0' && std::string(kNameLetters).find(up) != std::string::npos && out.size() < kNameLength) out += up;
    }
    const auto first = out.find_first_not_of(' ');
    if (first == std::string::npos) return {};
    return out.substr(first, out.find_last_not_of(' ') - first + 1);
}

// The data folder, ending in a separator.
inline std::string data_folder() {
    if (const char* base = SDL_GetBasePath()) {
        const std::string here = base;
        if (std::ifstream(here + "portable.txt")) return here;
    }
    std::string path;
    if (char* pref = SDL_GetPrefPath("spikeout-recomp", "Spikeout")) {
        path = pref;
        SDL_free(pref);
    }
    return path;
}

inline Settings load_settings(const std::string& path) {
    Settings s;
    std::ifstream in(path);
    std::map<std::string, std::string> v;
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3); // (a byte order mark: a file saved by an editor that adds one)
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        auto trim = [](std::string t) {
            t.erase(0, t.find_first_not_of(" \t\r"));
            t.erase(t.find_last_not_of(" \t\r") + 1);
            return t;
        };
        v[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    auto get = [&](const char* key, int& out, int lo, int hi) {
        if (auto it = v.find(key); it != v.end()) out = std::clamp(std::atoi(it->second.c_str()), lo, hi);
    };
    auto get_bool = [&](const char* key, bool& out) {
        if (auto it = v.find(key); it != v.end()) out = it->second == "1" || it->second == "on" || it->second == "true";
    };
    const int scale_default = s.render_scale;
    get("render_scale", s.render_scale, 0, kMaxRenderScale);
    if (s.render_scale < kMinRenderScale) s.render_scale = scale_default;
    get("picture_shape", s.picture_shape, 0, 4);
    get_bool("external_screen", s.external_screen);
    get("external_shape", s.external_shape, 0, 4);
    get("antialiasing", s.antialiasing, 1, 4);
#ifdef SPIKEOUT_IOS
    s.antialiasing = 1; // (no antialiasing on iOS, the owner, 2026-12-08: too much for a tablet; not in the menu there)
    s.gpu_3d = true;    // (and the 3D always on the GPU: the CPU's, the reference, far too slow there; not in the menu)
#endif
    get_bool("quads", s.quads);
    get_bool("hud_corners", s.hud_corners);
    get_bool("smooth_motion", s.smooth_motion);
    get_bool("gpu_3d", s.gpu_3d);
    get_bool("fullscreen", s.fullscreen);
    get("window_w", s.window_w, 0, 16384);
    get("window_h", s.window_h, 0, 16384);
    get("window_x", s.window_x, Settings::kNoPlace, 65536);
    get("window_y", s.window_y, Settings::kNoPlace, 65536);
    get_bool("window_maximized", s.window_maximized);
    get_bool("show_fps", s.show_fps);
    get("touch_controls", s.touch_controls, 0, 2);
    get_bool("touch_stick_fixed", s.touch_stick_fixed);
    get_bool("touch_save", s.touch_save);
    if (auto it = v.find("touch_layout"); it != v.end()) s.touch_layout = it->second;
    get("touch_button_size", s.touch_button_size, 60, 160);
    get("touch_stick_size", s.touch_stick_size, 60, 160);
    get_bool("show_net", s.show_net);
    get_bool("check_updates", s.check_updates);
    get_bool("detailed_log", s.detailed_log);
    get("send_reports", s.send_reports, -1, 3);
    get("crt_colours", s.crt_colours, 0, 5);
    get("speakers", s.speakers, 0, 2);
    if (auto it = v.find("front_output"); it != v.end()) s.front_output = it->second;
    if (auto it = v.find("rear_output"); it != v.end()) s.rear_output = it->second;
    if (auto it = v.find("player_name"); it != v.end()) s.player_name = clean_name(it->second);
    if (auto it = v.find("rom_path"); it != v.end()) s.rom_path = it->second;
    if (auto it = v.find("jit_cache"); it != v.end()) s.jit_cache = it->second;
    get("screen_filter", s.screen_filter, 0, 2);
    get("layers_2d", s.layers_2d, 0, 4);
    for (std::size_t m = 1; m < s.layers_softness.size(); ++m)
        get(("layers_2d_softness_" + std::to_string(m)).c_str(), s.layers_softness[m], 0, 100);
    get("volume", s.volume, 0, 100);
    get("sound_volume", s.sound_volume, 0, 200);
    get("music_volume", s.music_volume, 0, 200);
    get_bool("voice_chat", s.voice_chat);
    get_bool("voice_toggle", s.voice_toggle);
    get_bool("echo_cancel", s.echo_cancel);
    get("voice_volume", s.voice_volume, 0, 200);
    for (std::size_t p = 0; p < 2; ++p)
        for (std::size_t a = 0; a < kActions; ++a)
            get(("p" + std::to_string(p + 1) + "_" + kActionKeys[a]).c_str(), s.keys[p][a], 0, SDL_SCANCODE_COUNT - 1);
    for (std::size_t p = 0; p < 2; ++p) {
        const std::string pre = "p" + std::to_string(p + 1) + "_pad";
        if (auto it = v.find(pre); it != v.end()) s.pads[p] = it->second;
        for (std::size_t a = 0; a < kActions; ++a)
            if (auto it = v.find(pre + "_" + kActionKeys[a]); it != v.end()) {
                const int code = std::atoi(it->second.c_str());
                if (valid_pad_input(code)) s.pad_buttons[p][a] = code;
            }
    }
    if (auto it = v.find("pad_menu_button"); it != v.end()) {
        const auto& text = it->second;
        char* end = nullptr;
        const long code = std::strtol(text.c_str(), &end, 10);
        if (end != text.c_str() && *end == '\0' && code > 0 && code <= SDL_GAMEPAD_BUTTON_COUNT &&
            menu_button_allowed(s, static_cast<int>(code)))
            s.pad_menu_button = static_cast<int>(code);
    }
    // (each hotkey checked against the actions and the hotkeys before it: one taken, as by an old file's action on
    // F9, has none)
    for (std::size_t h = 0; h < kHotkeys; ++h) {
        get(("hotkey_" + std::string(kHotkeyKeys[h])).c_str(), s.hotkey_keys[h], 0, SDL_SCANCODE_COUNT - 1);
        get(("hotkey_pad_" + std::string(kHotkeyKeys[h])).c_str(), s.hotkey_pads[h], 0, SDL_GAMEPAD_BUTTON_COUNT);
    }
    for (std::size_t h = 0; h < kHotkeys; ++h) {
        const int key = std::exchange(s.hotkey_keys[h], 0), pad = std::exchange(s.hotkey_pads[h], 0);
        if (hotkey_key_allowed(s, h, key)) s.hotkey_keys[h] = key;
        if (hotkey_pad_allowed(s, h, pad)) s.hotkey_pads[h] = pad;
    }
    return s;
}

// The settings as settings.ini has them
inline std::string settings_text(const Settings& s) {
    std::ostringstream o;
    o << "# Spikeout recomp settings (the in-game menu writes this file)\n";
    o << "render_scale = " << s.render_scale << "\n";
    o << "picture_shape = " << s.picture_shape << "\n";
    o << "external_screen = " << (s.external_screen ? 1 : 0) << "\n";
    o << "external_shape = " << s.external_shape << "\n";
    o << "antialiasing = " << s.antialiasing << "\n";
    o << "quads = " << (s.quads ? 1 : 0) << "\n";
    o << "hud_corners = " << (s.hud_corners ? 1 : 0) << "\n";
    o << "smooth_motion = " << (s.smooth_motion ? 1 : 0) << "\n";
    o << "gpu_3d = " << (s.gpu_3d ? 1 : 0) << "\n";
    o << "fullscreen = " << (s.fullscreen ? 1 : 0) << "\n";
    o << "window_w = " << s.window_w << "\n";
    o << "window_h = " << s.window_h << "\n";
    o << "window_x = " << s.window_x << "\n";
    o << "window_y = " << s.window_y << "\n";
    o << "window_maximized = " << (s.window_maximized ? 1 : 0) << "\n";
    o << "show_fps = " << (s.show_fps ? 1 : 0) << "\n";
    o << "touch_controls = " << s.touch_controls << "\n";
    o << "touch_stick_fixed = " << (s.touch_stick_fixed ? 1 : 0) << "\n";
    o << "touch_save = " << (s.touch_save ? 1 : 0) << "\n";
    o << "touch_layout = " << s.touch_layout << "\n";
    o << "touch_button_size = " << s.touch_button_size << "\n";
    o << "touch_stick_size = " << s.touch_stick_size << "\n";
    o << "show_net = " << (s.show_net ? 1 : 0) << "\n";
    o << "check_updates = " << (s.check_updates ? 1 : 0) << "\n";
    o << "detailed_log = " << (s.detailed_log ? 1 : 0) << "\n";
    o << "send_reports = " << s.send_reports << "\n";
    o << "speakers = " << s.speakers << "\n";
    o << "front_output = " << s.front_output << "\n";
    o << "rear_output = " << s.rear_output << "\n";
    o << "player_name = " << s.player_name << "\n";
    o << "rom_path = " << s.rom_path << "\n";
    o << "jit_cache = " << s.jit_cache << "\n";
    o << "crt_colours = " << s.crt_colours << "\n";
    o << "screen_filter = " << s.screen_filter << "\n";
    o << "layers_2d = " << s.layers_2d << "\n";
    for (std::size_t m = 1; m < s.layers_softness.size(); ++m)
        o << "layers_2d_softness_" << m << " = " << s.layers_softness[m] << "\n";
    o << "volume = " << s.volume << "\n";
    o << "sound_volume = " << s.sound_volume << "\n";
    o << "music_volume = " << s.music_volume << "\n";
    o << "voice_chat = " << (s.voice_chat ? 1 : 0) << "\n";
    o << "voice_toggle = " << (s.voice_toggle ? 1 : 0) << "\n";
    o << "echo_cancel = " << (s.echo_cancel ? 1 : 0) << "\n";
    o << "voice_volume = " << s.voice_volume << "\n";
    for (std::size_t p = 0; p < 2; ++p)
        for (std::size_t a = 0; a < kActions; ++a) o << "p" << p + 1 << "_" << kActionKeys[a] << " = " << s.keys[p][a] << "\n";
    for (std::size_t p = 0; p < 2; ++p) {
        o << "p" << p + 1 << "_pad = " << s.pads[p] << "\n";
        for (std::size_t a = 0; a < kActions; ++a)
            o << "p" << p + 1 << "_pad_" << kActionKeys[a] << " = " << s.pad_buttons[p][a] << "\n";
    }
    if (s.pad_menu_button) o << "pad_menu_button = " << s.pad_menu_button << "\n";
    for (std::size_t h = 0; h < kHotkeys; ++h) {
        o << "hotkey_" << kHotkeyKeys[h] << " = " << s.hotkey_keys[h] << "\n";
        o << "hotkey_pad_" << kHotkeyKeys[h] << " = " << s.hotkey_pads[h] << "\n";
    }
    return o.str();
}

inline bool save_settings(const std::string& path, const Settings& s) {
    std::ofstream out(path, std::ios::trunc);
    out << settings_text(s);
    return static_cast<bool>(out);
}

// The settings that differ between two texts of them (settings_text), a line each: "key: old -> new" (the log: a
// report says what the player changed, issue #8)
inline std::vector<std::string> settings_changes(const std::string& before, const std::string& after) {
    auto read = [](const std::string& text) {
        std::vector<std::pair<std::string, std::string>> out;
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            const auto eq = line.find(" = ");
            if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
            out.push_back({line.substr(0, eq), line.substr(eq + 3)});
        }
        return out;
    };
    const auto a = read(before), b = read(after);
    std::vector<std::string> changes;
    for (const auto& [key, value] : b) {
        std::string old = "(none)";
        for (const auto& [k, v] : a)
            if (k == key) old = v;
        if (old != value) changes.push_back(key + ": " + old + " -> " + value);
    }
    return changes;
}

} // namespace tools
