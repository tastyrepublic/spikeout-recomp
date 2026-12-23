// The buttons drawn on a touch screen (the iPad's, docs/building-ios.md; the owner's design, 2026-11-30 and
// 2026-12-08): a floating stick on the left (wherever a finger goes down there), the cabinet's four buttons in one
// gently curved row on the right, like an arcade panel, Coin and Start small at the bottom, and the menu's button at the
// top right (an orange ring with two bars, the owner's choice "B"). All see-through, kept inside the screen's safe
// area. Shown by the setting Touch controls (Settings::touch_controls): Auto hides them while a controller is
// connected; the menu's button stays on a touch device whatever the setting.
//
// The player can arrange them (Controls > Arrange touch buttons, the owner 2026-12-08): every button, Coin, Start and
// the stick dragged anywhere, the four buttons' and the stick's sizes, Reset and Done. Kept as fractions of the window
// (Settings::touch_layout), so they keep their places on any screen; always inside the safe area and below the menu's
// button. A mouse arranges them too (a computer, for trying it).
//
// A Save button too, small, under the menu's button, where no thumb plays: off unless the player turns it on (Controls >
// Save button on screen, Settings::touch_save; the owner, 2026-12-23), and never in a linked game. Arranged as the others.
//
// Only the presses and the layout are here (SDL's finger events in, the arcade's actions out); the window draws them
// through the menu's document (ui::Menu::set_touch).
#pragma once

#include "settings.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace tools {

class TouchControls {
public:
    // (in the order of ui::TouchDisc::Kind)
    enum Kind { kButton, kSmall, kStickBase, kStickKnob, kPause, kText, kShade };
    struct Disc {
        float x = 0, y = 0, r = 0; // centre and radius, in the window's pixels (a text: its half width)
        Kind kind = kButton;
        std::string label;
        bool down = false;
        float font = 0; // the label's size in pixels (0: from the radius)
        bool mic = false; // the microphone's picture in place of the label (Talk)
    };

    // The window's size in pixels, its safe area in pixels (the part no corner, camera or home bar covers), and its
    // pixels per point (a mouse's positions are in points).
    void layout(float w, float h, SDL_FRect safe, float density = 1) {
        w_ = w, h_ = h, density_ = density;
        dp_ = h / 720.0f; // (as the menu's dp: the window's height over 720)
        const float right = safe.x + safe.w, top = safe.y, bottom = safe.y + safe.h;
        const float bs = static_cast<float>(button_size_) / 100.0f, ss = static_cast<float>(stick_size_) / 100.0f;
        // the four buttons: one row, its two ends a little lower than its middle (an arcade panel's gentle curve)
        constexpr float kRise[4] = {12, 2, 0, 8};
        const float r = 44 * dp_ * bs, step = 104 * dp_ * bs;
        const float last_x = right - 26 * dp_ - r, row_y = bottom - 34 * dp_ - r - 12 * dp_;
        for (int i = 0; i < 4; ++i) {
            Disc& d = buttons_[static_cast<std::size_t>(i)];
            d.kind = kButton;
            d.r = r;
            d.x = last_x - static_cast<float>(3 - i) * step;
            d.y = row_y + kRise[i] * dp_ * bs;
            d.label = kButtonLabels[i];
        }
        // Coin and Start: small, at the bottom, between the thumbs (the top's middle is the game's TIME), left of the
        // middle: on a 4:3 iPad the row's first button reaches nearly to the middle (the owner, 2026-12-08: they were too close)
        const float sr = 24 * dp_, sy = bottom - 16 * dp_ - sr;
        small_[0] = {w / 2 - 120 * dp_, sy, sr, kSmall, "COIN", false};
        small_[1] = {w / 2 - 56 * dp_, sy, sr, kSmall, "START", false};
        pause_ = {right - 16 * dp_ - 22 * dp_, top + 16 * dp_ + 22 * dp_, 22 * dp_, kPause, "", false};
        stick_r_ = 70 * dp_ * ss;
        knob_r_ = 30 * dp_ * ss;
        save_ = {pause_.x - 2 * dp_, top + (kTopKept + 24) * dp_, sr, kSmall, "SAVE", false};
        stick_x_ = 60 * dp_ + stick_r_, stick_y_ = h - 60 * dp_ - stick_r_; // (at rest: where the left thumb usually is)
        // the player's own places, kept inside the safe area and below the menu's button (and, arranging, the bar)
        if (custom_)
            for (std::size_t i = 0; i < items(); ++i) {
                if (i == kSave && !save_placed_) continue; // (never moved: in its usual place)
                float &x = x_of(i), &y = y_of(i);
                const float rr = item(i).r;
                x = std::clamp(place_[i][0] * w, safe.x + rr, std::max(safe.x + rr, right - rr));
                y = std::clamp(place_[i][1] * h, top + kTopKept * dp_ + rr, std::max(top + kTopKept * dp_ + rr, bottom - rr));
            }
        // no two parts overlapping (the owner, 2026-12-08): pushed apart, each a little at a time over a few passes; the
        // one held stays under its finger unless the others can't move (an edge), then it gives way too. Arranging, the
        // places pushed to are kept (a part pushed aside stays there).
        if (custom_) {
            const float gap = 6 * dp_, lo_y = top + kTopKept * dp_;
            std::array<bool, kItems> held{};
            for (const auto& [id, d] : drags_) held[static_cast<std::size_t>(d.item)] = true;
            auto r_of = [&](std::size_t i) { return item(i).r; };
            for (int pass = 0; pass < 24; ++pass) {
                const bool all_move = pass >= 16; // (the last passes: the held one gives way too)
                bool moved = false;
                for (std::size_t i = 0; i < items(); ++i)
                    for (std::size_t j = i + 1; j < items(); ++j) {
                        float dx = x_of(j) - x_of(i), dy = y_of(j) - y_of(i), d = std::hypot(dx, dy);
                        const float need = r_of(i) + r_of(j) + gap;
                        if (d >= need) continue;
                        if (d < 0.01f) dx = 1, dy = 0, d = 1; // (on top of each other: apart sideways)
                        const float push = need - d;
                        float wi = held[i] && !all_move ? 0.0f : 1.0f, wj = held[j] && !all_move ? 0.0f : 1.0f;
                        if (wi + wj == 0) wi = wj = 1;
                        const float ki = push * wi / (wi + wj), kj = push * wj / (wi + wj);
                        x_of(i) -= dx / d * ki, y_of(i) -= dy / d * ki;
                        x_of(j) += dx / d * kj, y_of(j) += dy / d * kj;
                        moved = true;
                    }
                for (std::size_t i = 0; i < items(); ++i) { // (back inside the screen)
                    const float rr = r_of(i);
                    x_of(i) = std::clamp(x_of(i), safe.x + rr, std::max(safe.x + rr, right - rr));
                    y_of(i) = std::clamp(y_of(i), lo_y + rr, std::max(lo_y + rr, bottom - rr));
                }
                if (!moved) break;
            }
            if (editing_) take_places();
        }
        // Talk (team voice, held to talk: the owner, 2026-12-15): as Coin and Start, left of Coin wherever Coin is (no
        // place of its own to arrange); above it where the screen's edge leaves no room on its left
        talk_ = {small_[0].x - 64 * dp_, small_[0].y, small_[0].r, kSmall, "TALK", false, 0, true};
        if (talk_.x - talk_.r < safe.x) talk_.x = small_[0].x, talk_.y = small_[0].y - 64 * dp_;
        // arranging: the bar at the top (the sizes, Reset, Done) and a line saying what to do
        // (the bar centred: from cx - 306 dp to cx + 305 dp, the same margin either side)
        bar_.clear();
        if (editing_) {
            const float cx = safe.x + safe.w / 2, by = top + 44 * dp_, br = 24 * dp_;
            char size[32];
            bar_.push_back({{cx - 282 * dp_, by, br, kSmall, "-", false, 26 * dp_}, kButtonsSmaller});
            std::snprintf(size, sizeof size, "BUTTONS %d%%", button_size_);
            bar_.push_back({{cx - 202 * dp_, by, 54 * dp_, kText, size, false, 17 * dp_}, kNone});
            bar_.push_back({{cx - 122 * dp_, by, br, kSmall, "+", false, 26 * dp_}, kButtonsBigger});
            bar_.push_back({{cx - 52 * dp_, by, br, kSmall, "-", false, 26 * dp_}, kStickSmaller});
            std::snprintf(size, sizeof size, "STICK %d%%", stick_size_);
            bar_.push_back({{cx + 23 * dp_, by, 50 * dp_, kText, size, false, 17 * dp_}, kNone});
            bar_.push_back({{cx + 98 * dp_, by, br, kSmall, "+", false, 26 * dp_}, kStickBigger});
            bar_.push_back({{cx + 193 * dp_, by, 32 * dp_, kSmall, "RESET", false, 14 * dp_}, kReset});
            bar_.push_back({{cx + 273 * dp_, by, 32 * dp_, kSmall, "DONE", true, 14 * dp_}, kDone});
            bar_.push_back({{cx, top + 94 * dp_, 420 * dp_, kText, "DRAG THE BUTTONS AND THE STICK WHERE YOU WANT THEM", false,
                             16 * dp_},
                            kNone});
        }
    }

    // A finger event (SDL_EVENT_FINGER_DOWN, _MOTION, _UP, _CANCELED): true if it was the controls'. `pause_only`:
    // only the menu's button is shown. Arranging, every finger and mouse event is theirs.
    bool handle(const SDL_Event& e, bool pause_only) {
        if (editing_) return arrange(e);
        if (e.type != SDL_EVENT_FINGER_DOWN && e.type != SDL_EVENT_FINGER_MOTION && e.type != SDL_EVENT_FINGER_UP &&
            e.type != SDL_EVENT_FINGER_CANCELED)
            return false;
        const SDL_FingerID id = e.tfinger.fingerID;
        const float x = e.tfinger.x * w_, y = e.tfinger.y * h_;
        if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
            auto it = fingers_.find(id);
            if (it == fingers_.end()) return false;
            if (it->second.on == kOnPause && e.type == SDL_EVENT_FINGER_UP && within(pause_, x, y, 1.6f)) pause_tapped_ = true;
            if (it->second.on == kOnSave && e.type == SDL_EVENT_FINGER_UP && within(save_, x, y, 1.4f)) save_tapped_ = true;
            fingers_.erase(it);
            return true;
        }
        if (e.type == SDL_EVENT_FINGER_DOWN) {
            Finger f;
            if (within(pause_, x, y, 1.6f)) f.on = kOnPause;
            else if (pause_only) return false;
            else if (const int b = button_at(x, y); b >= 0) f.on = b;
            else if (within(small_[0], x, y, 1.4f)) f.on = kOnCoin;
            else if (within(small_[1], x, y, 1.4f)) f.on = kOnStart;
            else if (talk_shown_ && within(talk_, x, y, 1.4f)) f.on = kOnTalk;
            else if (save_shown_ && within(save_, x, y, 1.4f)) f.on = kOnSave;
            else if ((x < w_ * 0.5f) == (stick_x_ < w_ * 0.5f)) {
                // (the stick: its base where the thumb went down, or (fixed) where it's drawn; on the stick's half of
                // the screen, the left unless the player moved it)
                f.on = kOnStick, f.x = x, f.y = y;
                f.ox = fixed_ ? stick_x_ : x, f.oy = fixed_ ? stick_y_ : y;
            }
            else return false;
            fingers_[id] = f;
            return true;
        }
        auto it = fingers_.find(id);
        if (it == fingers_.end()) return false;
        Finger& f = it->second;
        if (f.on == kOnStick) {
            f.x = x, f.y = y;
            // (dragged past the base's edge: a floating base follows, so turning back acts at once; a fixed one stays,
            // the stick held over at full tilt)
            const float dx = x - f.ox, dy = y - f.oy, d = std::hypot(dx, dy);
            if (!fixed_ && d > stick_r_) f.ox = x - dx / d * stick_r_, f.oy = y - dy / d * stick_r_;
        } else if (f.on >= 0) {
            // (a finger slid from one button to the next presses that one, as a hand along a panel)
            if (const int b = button_at(x, y); b >= 0) f.on = b;
        }
        return true;
    }

    // The arcade's actions held by fingers now.
    std::array<bool, kActions> held() const {
        std::array<bool, kActions> a{};
        if (editing_) return a;
        for (const auto& [id, f] : fingers_) {
            if (f.on >= 0) a[static_cast<std::size_t>(kButtonActions[f.on])] = true;
            else if (f.on == kOnCoin) a[static_cast<std::size_t>(Action::Coin)] = true;
            else if (f.on == kOnStart) a[static_cast<std::size_t>(Action::Start)] = true;
            else if (f.on == kOnStick) {
                const float dx = f.x - f.ox, dy = f.y - f.oy, d = std::hypot(dx, dy);
                if (d < 16 * dp_) continue;
                // eight ways: each axis pressed when the finger is within 67.5 degrees of it (sin 22.5 = 0.383)
                if (dx > 0.383f * d) a[static_cast<std::size_t>(Action::Right)] = true;
                if (dx < -0.383f * d) a[static_cast<std::size_t>(Action::Left)] = true;
                if (dy > 0.383f * d) a[static_cast<std::size_t>(Action::Down)] = true;
                if (dy < -0.383f * d) a[static_cast<std::size_t>(Action::Up)] = true;
            }
        }
        return a;
    }

    // Talk held by a finger now (shown: set_talk).
    bool talking() const {
        if (editing_ || !talk_shown_) return false;
        for (const auto& [id, f] : fingers_)
            if (f.on == kOnTalk) return true;
        return false;
    }
    // Talk shown: in a room with voice chat on.
    void set_talk(bool shown) { talk_shown_ = shown; }

    // The menu's button tapped since the last call.
    bool take_pause() {
        const bool t = pause_tapped_;
        pause_tapped_ = false;
        return t;
    }
    // Save tapped since the last call; whether it's shown.
    bool take_save() { return std::exchange(save_tapped_, false); }
    void set_save(bool shown) {
        save_shown_ = shown;
        if (!shown) save_tapped_ = false;
    }
    bool touching() const { return !fingers_.empty(); }
    void release_all() { fingers_.clear(), drags_.clear(); } // (the menu opened, the app sent away: nothing stays held)

    // What to draw: the whole set, or the menu's button alone. Arranging: the game dimmed, every part (the one held
    // lit), the bar at the top; no menu's button.
    std::vector<Disc> view(bool pause_only) const {
        std::vector<Disc> v;
        if (editing_) {
            v.push_back({w_ / 2, h_ / 2, w_, kShade, "", false});
            for (std::size_t i = 0; i < items(); ++i) {
                bool held = false;
                for (const auto& [id, d] : drags_) held |= d.item == static_cast<int>(i);
                if (i != kStick) v.push_back(item(i)), v.back().down = held;
                else {
                    v.push_back({stick_x_, stick_y_, stick_r_, kStickBase, "", held});
                    v.push_back({stick_x_, stick_y_, knob_r_, kStickKnob, "", held});
                }
            }
            for (const auto& b : bar_) v.push_back(b.disc);
            return v;
        }
        Disc p = pause_;
        for (const auto& [id, f] : fingers_)
            if (f.on == kOnPause) p.down = true;
        if (!pause_only) {
            for (std::size_t i = 0; i < buttons_.size(); ++i) {
                Disc d = buttons_[i];
                for (const auto& [id, f] : fingers_)
                    if (f.on == static_cast<int>(i)) d.down = true;
                v.push_back(d);
            }
            for (int i = 0; i < 2; ++i) {
                Disc d = small_[static_cast<std::size_t>(i)];
                for (const auto& [id, f] : fingers_)
                    if (f.on == (i == 0 ? kOnCoin : kOnStart)) d.down = true;
                v.push_back(d);
            }
            if (talk_shown_) {
                Disc d = talk_;
                d.down = talking();
                v.push_back(d);
            }
            if (save_shown_) {
                Disc d = save_;
                for (const auto& [id, f] : fingers_)
                    if (f.on == kOnSave) d.down = true;
                v.push_back(d);
            }
            // the stick where a finger holds it; at rest, faint, in its place
            bool held = false;
            for (const auto& [id, f] : fingers_)
                if (f.on == kOnStick) {
                    held = true;
                    const float dx = f.x - f.ox, dy = f.y - f.oy, d = std::hypot(dx, dy);
                    const float k = d > stick_r_ ? stick_r_ / d : 1.0f;
                    v.push_back({f.ox, f.oy, stick_r_, kStickBase, "", true});
                    v.push_back({f.ox + dx * k, f.oy + dy * k, knob_r_, kStickKnob, "", true});
                    break;
                }
            if (!held) {
                v.push_back({stick_x_, stick_y_, stick_r_, kStickBase, "", false});
                v.push_back({stick_x_, stick_y_, knob_r_, kStickKnob, "", false});
            }
        }
        v.push_back(p);
        return v;
    }

    // The stick fixed in its drawn place (Settings::touch_stick_fixed), or floating.
    void set_fixed_stick(bool fixed) { fixed_ = fixed; }

    // The player's arrangement (Settings::touch_layout, touch_button_size, touch_stick_size); a layout that can't be
    // read is the usual one.
    void set_arrangement(const std::string& places, int button_size, int stick_size) {
        button_size_ = std::clamp(button_size, kSizeMin, kSizeMax);
        stick_size_ = std::clamp(stick_size, kSizeMin, kSizeMax);
        custom_ = save_placed_ = false;
        if (places.empty()) return;
        std::istringstream in(places);
        std::string pair;
        for (std::size_t i = 0; i < kItems; ++i) {
            float x = 0, y = 0;
            if (!(in >> pair) || std::sscanf(pair.c_str(), "%f,%f", &x, &y) != 2 || !(x >= 0 && x <= 1 && y >= 0 && y <= 1)) {
                if (i != kSave) return;
                break; // (kept before there was a Save button, or it was never moved: seven places)
            }
            if (i == kSave) save_placed_ = true;
            place_[i] = {x, y};
        }
        custom_ = true;
    }
    // The arrangement now, as set_arrangement reads it ("" for the usual one).
    std::string places() const {
        if (!custom_) return {};
        std::string s;
        char pair[32];
        for (std::size_t i = 0; i < (save_placed_ ? kItems : kSave); ++i) {
            const Disc d = item(i);
            const bool hidden = i == kSave && !save_shown_; // (its place kept while it's off)
            std::snprintf(pair, sizeof pair, "%s%.4f,%.4f", i ? " " : "", static_cast<double>(hidden ? place_[i][0] : d.x / w_),
                          static_cast<double>(hidden ? place_[i][1] : d.y / h_));
            s += pair;
        }
        return s;
    }
    int button_size() const { return button_size_; }
    int stick_size() const { return stick_size_; }

    // Arranging: started from the menu; Done (or Escape: finish()) ends it, seen once by take_done() (the window keeps
    // the arrangement then). Until then editing() stays true, so the game stays paused without a gap.
    void start_editing() { release_all(), editing_ = true, done_ = false; }
    void finish() { if (editing_) done_ = true; }
    bool editing() const { return editing_; }
    bool take_done() {
        if (!done_) return false;
        done_ = false, editing_ = false;
        release_all();
        return true;
    }

    // Whether the set is shown: the setting, and (Auto) whether a controller is connected.
    static bool shown(int setting, bool controller) { return setting == 1 || (setting == 0 && !controller); }

private:
    // Left to right (the owner, 2026-12-08: Shift, Beat, Charge, Jump)
    static constexpr const char* kButtonLabels[4] = {"SHIFT", "BEAT", "CHARGE", "JUMP"};
    static constexpr Action kButtonActions[4] = {Action::Shift, Action::Beat, Action::Charge, Action::Jump};
    static constexpr int kOnStick = -1, kOnCoin = -2, kOnStart = -3, kOnPause = -4, kOnTalk = -5, kOnSave = -6;
    // (the parts arranged: the four buttons, Coin, Start, the stick, Save)
    static constexpr std::size_t kStick = 6, kSave = 7, kItems = 8;
    std::size_t items() const { return save_shown_ ? kItems : kSave; } // (Save only while it's on)
    Disc item(std::size_t i) const {
        return i < 4 ? buttons_[i] : i < kStick ? small_[i - 4] : i == kStick ? Disc{stick_x_, stick_y_, stick_r_, kStickBase, ""} : save_;
    }
    float& x_of(std::size_t i) { return i < 4 ? buttons_[i].x : i < kStick ? small_[i - 4].x : i == kStick ? stick_x_ : save_.x; }
    float& y_of(std::size_t i) { return i < 4 ? buttons_[i].y : i < kStick ? small_[i - 4].y : i == kStick ? stick_y_ : save_.y; }
    static constexpr int kSizeMin = 60, kSizeMax = 160, kSizeStep = 10;
    // (no part's top above this, in dp from the safe area's top: the menu's button and the arranging bar are there)
    static constexpr float kTopKept = 110;
    static constexpr SDL_FingerID kMouse = ~SDL_FingerID{0} - 1;
    enum BarAction { kNone, kButtonsSmaller, kButtonsBigger, kStickSmaller, kStickBigger, kReset, kDone };
    struct BarItem {
        Disc disc;
        BarAction action = kNone;
    };
    struct Finger {
        int on = kOnStick; // a button's index (0-3), or one of the kOn values
        float ox = 0, oy = 0, x = 0, y = 0; // (the stick: where it went down, where it is)
    };
    struct Drag {
        int item = 0;
        float dx = 0, dy = 0; // (from the finger to the part's centre: it doesn't jump under the finger)
    };

    // Arranging: a finger or the mouse (not the mouse SDL makes from touches) presses the bar or picks up a part.
    bool arrange(const SDL_Event& e) {
        SDL_FingerID id = 0;
        float x = 0, y = 0;
        int phase = 0; // 1 down, 2 moved, 3 up
        switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            id = e.tfinger.fingerID, x = e.tfinger.x * w_, y = e.tfinger.y * h_;
            phase = e.type == SDL_EVENT_FINGER_DOWN ? 1 : e.type == SDL_EVENT_FINGER_MOTION ? 2 : 3;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID) return true;
            if (e.button.button != SDL_BUTTON_LEFT) return true;
            id = kMouse, x = e.button.x * density_, y = e.button.y * density_;
            phase = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 1 : 3;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID) return true;
            id = kMouse, x = e.motion.x * density_, y = e.motion.y * density_, phase = 2;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            return true;
        default:
            return false;
        }
        if (phase == 3) {
            drags_.erase(id);
            return true;
        }
        if (phase == 2) {
            auto it = drags_.find(id);
            if (it == drags_.end()) return true;
            if (!custom_) take_places(); // (the usual layout becomes the player's at the first move)
            place_[static_cast<std::size_t>(it->second.item)] = {(x + it->second.dx) / w_, (y + it->second.dy) / h_};
            return true;
        }
        for (const BarItem& b : bar_)
            if (b.action != kNone && within(b.disc, x, y, 1.3f)) {
                press(b.action);
                return true;
            }
        // the nearest part within reach
        int best = -1;
        float best_d = 0;
        for (std::size_t i = 0; i < items(); ++i) {
            const Disc d = item(i);
            const float dist = std::hypot(x - d.x, y - d.y);
            if (dist <= d.r * (i < 4 || i == 6 ? 1.1f : 1.4f) && (best < 0 || dist < best_d)) best = static_cast<int>(i), best_d = dist;
        }
        if (best >= 0) {
            const std::size_t i = static_cast<std::size_t>(best);
            drags_[id] = {best, x_of(i) - x, y_of(i) - y};
        }
        return true;
    }
    void press(BarAction a) {
        switch (a) {
        case kButtonsSmaller: button_size_ = std::max(kSizeMin, button_size_ - kSizeStep); break;
        case kButtonsBigger: button_size_ = std::min(kSizeMax, button_size_ + kSizeStep); break;
        case kStickSmaller: stick_size_ = std::max(kSizeMin, stick_size_ - kSizeStep); break;
        case kStickBigger: stick_size_ = std::min(kSizeMax, stick_size_ + kSizeStep); break;
        case kReset: custom_ = save_placed_ = false, button_size_ = 100, stick_size_ = 100, drags_.clear(); break;
        case kDone: done_ = true; break;
        case kNone: break;
        }
    }
    // (the places now, as the player's own)
    void take_places() {
        for (std::size_t i = 0; i < items(); ++i) place_[i] = {x_of(i) / w_, y_of(i) / h_};
        if (save_shown_) save_placed_ = true;
        custom_ = true;
    }

    // (not "near": a macro on Windows)
    static bool within(const Disc& d, float x, float y, float reach) { return std::hypot(x - d.x, y - d.y) <= d.r * reach; }
    int button_at(float x, float y) const {
        // (the nearest button within reach: a thumb between two presses the closer)
        int best = -1;
        float best_d = 0;
        for (std::size_t i = 0; i < buttons_.size(); ++i) {
            const float d = std::hypot(x - buttons_[i].x, y - buttons_[i].y);
            if (d <= buttons_[i].r * 1.2f && (best < 0 || d < best_d)) best = static_cast<int>(i), best_d = d;
        }
        return best;
    }

    float w_ = 1, h_ = 1, dp_ = 1, density_ = 1, stick_r_ = 1, knob_r_ = 1, stick_x_ = 0, stick_y_ = 0;
    bool fixed_ = false;
    std::array<Disc, 4> buttons_{};
    std::array<Disc, 2> small_{};
    Disc pause_{};
    Disc talk_{};
    bool talk_shown_ = false;
    Disc save_{};
    bool save_shown_ = false, save_tapped_ = false, save_placed_ = false; // (save_placed_: the player moved it)
    std::map<SDL_FingerID, Finger> fingers_;
    bool pause_tapped_ = false;
    // the arrangement
    bool custom_ = false, editing_ = false, done_ = false;
    std::array<std::array<float, 2>, kItems> place_{};
    int button_size_ = 100, stick_size_ = 100;
    std::vector<BarItem> bar_;
    std::map<SDL_FingerID, Drag> drags_;
};

} // namespace tools
