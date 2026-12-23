// The in-game menu, drawn with RmlUi over the paused game through SDL GPU
// (the page and style in assets/ui, embedded). The window builds the pages;
// the menu handles the keyboard, gamepads and mouse.
//
// After vf3-recomp's src/host/menu.h and menu.cpp (MIT, Copyright (c) 2026
// mr-finster): pages of items, each with its help text, its value and what
// Left / Right, Enter and Delete do; a capture mode for binding keys.
#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <memory>
#include <string>
#include <vector>

namespace ui {

// One line of a page.
struct MenuItem {
    MenuItem(std::string label_, std::string help_ = {}, std::function<std::string()> value_ = {},
             std::function<void(int)> change_ = {}, std::function<void()> activate_ = {}, bool info_ = false,
             std::function<void()> clear_ = {})
        : label(std::move(label_)), help(std::move(help_)), value(std::move(value_)), change(std::move(change_)),
          activate(std::move(activate_)), info(info_), clear(std::move(clear_)) {}

    std::string label;
    std::string help;                   // under the items while this one is selected
    std::function<std::string()> value; // shown on the right (choices); none for buttons
    std::function<void(int)> change;    // Left / Right: -1 / +1 (choices)
    std::function<void()> activate;     // Enter / A / a click (buttons)
    bool info = false;                  // a line of text: not selectable
    std::function<void()> clear;        // Delete / Y: back to none (a key binding)
    std::string country;                // a flag before the label (two letters; "" none): a listed game's host
    int estimate_ms = -1;               // signal bars and "~N ms" on the right: a listed game's estimated speed (-1 none)
    int watchers = 0;                   // an eye and this count after the label: a listed game's spectators (0: none)
    // A save's row (the Saves page): taller, a small picture before the label (a PNG's path, UTF-8; "" a dark box),
    // a second line under it; `dim` greyed (a damaged save: still selectable, to delete). `tall` without a picture's
    // file still draws the box.
    bool tall = false;
    std::string image;
    std::string detail;
    bool dim = false;
    // A bar on the right, before the value: how far something has come, 0-100 (-1: none). The in-game update's
    // download; the page is made again as it moves.
    int progress = -1;
    char progress_look = 0; // its fill: 0 yellow, 'g' green, 'r' red (an arcade link room's links: by their grade)
    // A pill at the right end (an arcade link room's READY / WAITING): 'g' green, 'y' yellow, 'r' red, 'o' an orange
    // outline (something to press: SET READY), 0 grey.
    std::string badge;
    char badge_look = 0;
    // A button: the row drawn as a pill in the middle (an arcade link room's Start); `on` filled green.
    bool button = false;
    bool button_on = false;
    // A two-state setting (value() "On" or "Off"): drawn as a switch, green when on (the owner's choice of the mockups,
    // 2026-12-15); Enter, Left and Right still `change` it.
    bool toggle = false;
    // A level meter on the right, before the value (Sound > Microphone test): `meter()` lit segments of meter_segments,
    // green, then yellow from meter_yellow, red from meter_red (the owner's choice of the mockups, 2026-12-15: separate
    // segments, flat colours, the unlit ones the bars' dark track). The page is refreshed as it moves.
    std::function<int()> meter;
    int meter_segments = 16, meter_yellow = 10, meter_red = 13;
    // A slider on the right, before the value (the volumes): `level()` from 0 to slider_max (0: no slider), its fill
    // orange past slider_mark (100%: the arcade's level; -1 none). Left / Right still `change`; a click or a drag on it
    // `set`s the level under the pointer.
    int slider_max = 0, slider_mark = -1;
    std::function<int()> level;
    std::function<void(int)> set;
};

// A seat of a network game, in the list under the frame rate.
struct NetRow {
    enum class Look : uint8_t { you, player, fresh, dim }; // yellow, white, green (just joined), grey
    std::string seat;   // "2P"
    std::string country; // two letters: its flag between the seat and the name ("" or none for it: no flag)
    std::string name;
    std::string status; // in place of the bars and round trip (JOINED, LEFT, IDLE, ...); empty: them
    int bars = -1;      // 0-4 (-1: none)
    int ms = -1;        // the round trip (-1: none)
    Look look = Look::player;
    std::string platform; // its icon before the flag: "windows", "macos", "linux", "android" ("": none)
    std::string mode;     // a tag after the name: how its machine plays ("1 BOARD · RB"; "": none)
    int rollbacks = -1;   // a pill after it: times gone back for its inputs lately, coloured by how many (-1: none)
    int progress = -1;    // a small bar after the status (a player joining: RECEIVING, CATCHING UP), 0-100 (-1: none)
    // Team voice: a microphone after the name, as tall as its capitals (the owner's choices, 2026-12-15): -1 none (no
    // voice there), 0 off (grey, crossed), 1 on and silent (white), 2 talking (green)
    int mic = -1;
    bool talking = false; // (our own row: a green TALKING badge first under it while we talk)
};

// The pills above the seats: the input delay (frames; -1: not shown), chosen by Auto or set.
struct NetPills {
    int delay = -1;
    bool auto_delay = false;
    int watchers = 0; // (spectators: an eye and their count after the header line; 0 none)
    int difficulty = -1; // (the room's: the arcade's level, 0 easiest - 4 hardest, a coloured pill after the header; -1 none)
    // (an arcade link game: a line under the seats and a bar, the game's speed against the arcade's ("ARCADE SPEED",
    // "94% SPEED · KIM'S LINK"), or, waiting for a player, the time left before the room ends; 'g' / 'y' / 'r')
    std::string speed_text;
    int speed_pct = -1;
    char speed_look = 'g';
};

// The screen over the held game when every other player was lost at once (net::Session::held): a title, what's being
// done about it, and a button held down to go on without them (`held`: how full, 0-1); an empty title: none.
struct LostScreen {
    std::string title, line;
    std::string key, button; // (the button: "Hold KEY BUTTON", the key drawn as a cap)
    std::string note;        // (what pressing it means: shown only while it's held)
    float held = 0;
};

// A page for typing a short code (a game's): a box of its letters and an
// on-screen keyboard of the letters it may have, for pads and the mouse;
// a keyboard types into it (and pastes, Ctrl+V).
struct CodeInput {
    std::string alphabet; // the letters a code may have (typed lower case: upper)
    std::size_t length = 6;      // at most
    std::size_t min_length = 6;  // for the done key (a name: 1)
    std::string done_label = "JOIN";
    std::string text;     // so far
    int key = 0;          // the on-screen key selected: the letters, then Delete, the done key, Back
    bool arrows = false;  // (the arrows used since typing last: Enter presses the key chosen, not the done key)
    std::function<void(const std::string&)> done; // the done key (Enter, Start), the text long enough
};

// A page of free text (a bug report's description, a GitHub name): typed through the system's text input (any
// language, its input methods; the Steam Deck's on-screen keyboard), pasted with Ctrl+V. Enter / Start: done
// (Shift+Enter: a new line, where it may have them); Backspace deletes; Esc / B: back without it.
struct TextInput {
    std::string text;              // so far (UTF-8)
    std::size_t max_bytes = 2000;
    bool multiline = false;
    std::string allowed;           // if not empty, only these characters (a GitHub name's)
    std::function<void(const std::string&)> done;
};

struct MenuPage {
    MenuPage(std::string name_ = {}, std::string note_ = {}, std::vector<MenuItem> items_ = {})
        : name(std::move(name_)), note(std::move(note_)), items(std::move(items_)) {}

    std::string name;
    std::string note; // under the items when the selected one has no help
    std::vector<MenuItem> items;
    std::shared_ptr<CodeInput> code; // a code page instead of items
    std::shared_ptr<TextInput> text; // a text page instead of items
    std::string qr;                  // shown as a QR code under the items (an address for a phone; "": none)
    // A picture beside the rows, where a QR code goes (RML, absolute positions in dp inside a box of side_width x
    // side_height), made again as the selected row changes (an arcade link room's ring of links: the selected
    // player's lit).
    std::function<std::string(int selected)> side;
    // And moving things over it (the ring's pings), in a layer of their own, replaced only when it changes: the side's
    // picture is made again as often as the page, which would start an animation over every time.
    std::function<std::string(int selected)> side_fx;
};

// A touch screen's controls (tools/touch_controls.hpp), each a disc in the window's pixels.
struct TouchDisc {
    // (text: a label alone, r its half width; shade: the whole window dimmed, arranging the buttons)
    enum Kind { button, small, stick_base, stick_knob, pause, text, shade };
    float x = 0, y = 0, r = 0;
    Kind kind = button;
    std::string label;
    bool down = false;
    float font = 0; // the label's size in pixels (0: from the radius)
    bool mic = false; // the microphone's picture in place of the label (Talk)
};

class Menu {
public:
    Menu();
    ~Menu();
    // On the window's GPU device; false (error() says why) if RmlUi or the
    // fonts can't start.
    bool init(SDL_GPUDevice* device, SDL_Window* window);
    // Lets go of RmlUi and what it holds on the device (before the device goes).
    void shutdown();
    const std::string& error() const { return error_; }
    void set_footer(const std::string& text); // the small line at the bottom (version)
    // A touch device's: a Back button at the panel's top right on every page with no Back or Cancel of its own
    // (nor on the main one, whose first row is Resume), always there however far the page is scrolled: what Esc and a
    // pad's B do, for a finger alone. While a key or a button is waited for (capture), it cancels that.
    void set_touch_back(bool on);
    // The frame rate in the top right corner, shown with the menu closed
    // too (empty: none).
    void set_fps(const std::string& text);
    // A network game's seats, under the frame rate (empty: none), a line above
    // them (`header`: the game's name and room, or a room waiting to start;
    // empty: none), and pills under that (the input delay, the rollbacks).
    void set_net(const std::vector<NetRow>& rows, const std::string& header = {}, const NetPills& pills = {});
    // A screen over the whole window, the game's picture hidden (a network game joined in progress, catching up with
    // the others): a title, a bar filled to `percent` (0-100; -1: no bar) and a line under it (an empty title: none).
    // (sub: a line under the title; steps: what the wait is made of, `step` the one now: those before it ticked off)
    void set_loading(const std::string& title, int percent = -1, const std::string& detail = {}, const std::string& sub = {},
                     const std::vector<std::string>& steps = {}, int step = -1);
    // The loading screen as a question (the start's ROM set): buttons under its title, `selected` lit (none: no
    // buttons), its detail line a problem (red). The caller moves the selection; loading_button_at: the button under
    // a point in the window's coordinates (a mouse's), -1 none.
    void set_loading_buttons(const std::vector<std::string>& buttons, int selected = -1, bool problem = false);
    int loading_button_at(float x, float y) const;
    // A spectator's banner at the bottom: whom it watches and the keys that change it ("WATCHING KENJI (2P)  LEFT RIGHT /
    // LB RB  another player"; the owner's choice of the mockups); empty: none.
    // (`note`: that message instead, plain: "switching needs a faster device")
    void set_watch_banner(const std::string& who, const std::string& note = {});
    // A spectator's switch taking a while: the game dimmed under it (still running), this in the middle; empty: none.
    void set_switch_cover(const std::string& text);
    void set_lost(const LostScreen& s);
    bool lost_button_at(float x, float y) const; // (a point in the window's coordinates: a mouse's, a finger's)
    // A touch screen's controls over the game, under the menu (none: hidden).
    void set_touch(const std::vector<TouchDisc>& discs);

    // The game on a monitor (tools/external_screen.hpp), the window given to init an iPad's own screen: that then shows
    // a page of its own, the touch controls as solid metal buttons on a glowing metal plate, and while the menu is open
    // the menu, tapped there (the monitor shows it too). Off: one screen, as ever.
    void set_pad(bool on);
    bool pad() const { return pad_on_; }
    // Its controls; `dim`: nobody plays by touch (a controller), the plate nearly black.
    void set_pad_controls(const std::vector<TouchDisc>& discs, bool dim);
    bool pad_due() const;    // whether it has changed since it was drawn (else drawn once a second)
    void render_pad(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swapchain, uint32_t width, uint32_t height);

    bool is_open() const { return open_; }
    bool capturing() const { return static_cast<bool>(capture_); }
    bool by_touch() const { return press_touch_; } // (the last press a finger's, not a key's, a pad's or a mouse's)
    void open(MenuPage root);
    void close();
    void push(MenuPage page); // a sub-page
    void pop();               // back a page; closes at the top
    void replace(MenuPage page); // the top page made again (its items changed), the same row selected where it can be
    const std::string& top_name() const { static const std::string none; return stack_.empty() ? none : stack_.back().name; }
    std::size_t depth() const { return stack_.size(); } // pages open (0: closed)
    bool press(const std::string& label); // (tests: the top page's row whose label starts so, pressed)
    void refresh();           // the values again (changed from outside)
    // Waits for a key or pad button: on_event sees each input event until it
    // returns true. Esc cancels. The prompt shows under the items meanwhile.
    void capture(std::string prompt, std::function<bool(const SDL_Event&)> on_event);

    // Takes the event when the menu is open; true when it used it.
    bool handle_event(const SDL_Event& e);
    // Draws the menu (when open) and the frame rate over the swapchain, in the command buffer
    // the window's picture was drawn in (gpu::Presenter's overlay).
    void render(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swapchain, uint32_t width, uint32_t height);

    struct Impl;

private:
    friend struct MenuListener;
    void build();
    void show_help();
    void show_back(); // (set_touch_back's button: shown or not, its word)
    bool back_at(float x, float y) const; // (a point of the menu's page)
    bool back_event(const SDL_Event& e);
    bool touch_back_ = false, back_shown_ = false, back_down_ = false;
    void scroll_to_selected();
    void move(int d);
    void select(int i);
    void change(int d);
    void click_change(int d);
    void activate();
    void clear();
    // A code page (MenuPage::code).
    void build_code();
    bool code_event(const SDL_Event& e);
    void code_move(int dx, int dy);
    void code_press(int key);
    void code_type(const std::string& letters);
    // A text page (MenuPage::text).
    void build_text();
    bool text_event(const SDL_Event& e);
    void text_type(const std::string& typed);
    void select_key(int k); // (a code page's on-screen key)
    bool text_input_on_ = false; // (SDL's text input started for a text page)

    std::unique_ptr<Impl> impl_;
    std::string error_;
    bool open_ = false;
    bool fps_shown_ = false, net_shown_ = false, loading_shown_ = false, banner_shown_ = false, cover_shown_ = false, lost_shown_ = false;
    LostScreen lost_; // (what it shows)
    // (a pointer's place in its window, as the menu's page has it: the page is scaled on the two screens)
    void to_page(SDL_WindowID window, float& x, float& y) const;
    bool pad_on_ = false, pad_changed_ = false;
    std::string pad_rml_, pad_state_;
    uint64_t pad_drawn_at_ = 0; // (SDL_GetTicks)
    bool touch_shown_ = false;
    std::string touch_rml_; // (what the touch controls show: not set again unchanged)
    float corner_right_ = -1; // (the frame rate's corner moved left of the menu's button: its right in px; -1 as styled)
    std::string net_rml_; // (what the seat list shows: not set again unchanged)
    // A page's side picture (MenuPage::side) in its box, its moving layer only when it changes.
    void show_side();
    bool side_on_ = false;
    std::string side_fx_rml_;
    void show_corner();   // the corner page shown while either is
    std::vector<MenuPage> stack_;
    std::vector<int> selected_stack_;
    int selected_ = 0;
    int stick_x_ = 0, stick_y_ = 0; // the left stick's last direction, for its edges
    bool mouse_moved_ = false;      // the mouse moved since the last key or button (a code page: it selects)
    // A finger on a touch screen: down, dragged past a tap (scrolling the page), where it was and where it went down
    // (in points).
    bool touch_down_ = false, touch_dragging_ = false, touch_slider_ = false; // (touch_slider_: the finger went down on a slider)
    bool press_touch_ = false; // (the last press a finger's: a value row's click by where on the value, not "up")
    float touch_y_ = 0, touch_start_y_ = 0;
    // A press held (a finger or the left button): what would make the rows again waits until it's let go (released()).
    bool pressing() const;
    void released();
    bool pressed_ = false, refresh_due_ = false;
    uint64_t pressed_at_ = 0; // (SDL_GetTicks)
    std::optional<MenuPage> held_page_; // (a replace() meanwhile, of the page then shown: its depth and name)
    std::size_t held_depth_ = 0;
    std::string held_name_;
    std::function<bool(const SDL_Event&)> capture_;
    std::string capture_prompt_;
};

} // namespace ui
