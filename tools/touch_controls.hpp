// The buttons drawn on a touch screen (the iPad's, docs/building-ios.md; the owner's design, 2026-11-30 and
// 2026-12-08): a floating stick on the left (wherever a finger goes down there), the cabinet's four buttons in one
// gently curved row on the right, like an arcade panel, Coin and Start small at the bottom, and the menu's button at the
// top right (an orange ring with two bars, the owner's choice "B"). All see-through, kept inside the screen's safe
// area. Shown by the setting Touch controls (Settings::touch_controls): Auto hides them while a controller is
// connected; the menu's button stays on a touch device whatever the setting.
//
// Only the presses and the layout are here (SDL's finger events in, the arcade's actions out); the window draws them
// through the menu's document (ui::Menu::set_touch).
#pragma once

#include "settings.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <vector>

namespace tools {

class TouchControls {
public:
    enum Kind { kButton, kSmall, kStickBase, kStickKnob, kPause };
    struct Disc {
        float x = 0, y = 0, r = 0; // centre and radius, in the window's pixels
        Kind kind = kButton;
        std::string label;
        bool down = false;
    };

    // The window's size in pixels, its pixels per point, and its safe area in pixels (the part no corner, camera or
    // home bar covers).
    void layout(float w, float h, SDL_FRect safe) {
        w_ = w, h_ = h;
        dp_ = h / 720.0f; // (as the menu's dp: the window's height over 720)
        const float right = safe.x + safe.w, top = safe.y, bottom = safe.y + safe.h;
        // the four buttons: one row, its two ends a little lower than its middle (an arcade panel's gentle curve)
        constexpr float kRise[4] = {12, 2, 0, 8};
        const float r = 44 * dp_, step = 104 * dp_;
        const float last_x = right - 26 * dp_ - r, row_y = bottom - 34 * dp_ - r - 12 * dp_;
        for (int i = 0; i < 4; ++i) {
            Disc& d = buttons_[static_cast<std::size_t>(i)];
            d.kind = kButton;
            d.r = r;
            d.x = last_x - static_cast<float>(3 - i) * step;
            d.y = row_y + kRise[i] * dp_;
            d.label = kButtonLabels[i];
        }
        // Coin and Start: small, at the bottom, between the thumbs (the top's middle is the game's TIME), left of the
        // middle: on a 4:3 iPad the row's first button reaches nearly to the middle (the owner, 2026-12-08: they were too close)
        const float sr = 24 * dp_, sy = bottom - 16 * dp_ - sr;
        small_[0] = {w / 2 - 120 * dp_, sy, sr, kSmall, "COIN", false};
        small_[1] = {w / 2 - 56 * dp_, sy, sr, kSmall, "START", false};
        pause_ = {right - 16 * dp_ - 22 * dp_, top + 16 * dp_ + 22 * dp_, 22 * dp_, kPause, "", false};
        stick_r_ = 70 * dp_;
        knob_r_ = 30 * dp_;
    }

    // A finger event (SDL_EVENT_FINGER_DOWN, _MOTION, _UP, _CANCELED): true if it was the controls'. `pause_only`:
    // only the menu's button is shown.
    bool handle(const SDL_Event& e, bool pause_only) {
        if (e.type != SDL_EVENT_FINGER_DOWN && e.type != SDL_EVENT_FINGER_MOTION && e.type != SDL_EVENT_FINGER_UP &&
            e.type != SDL_EVENT_FINGER_CANCELED)
            return false;
        const SDL_FingerID id = e.tfinger.fingerID;
        const float x = e.tfinger.x * w_, y = e.tfinger.y * h_;
        if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
            auto it = fingers_.find(id);
            if (it == fingers_.end()) return false;
            if (it->second.on == kOnPause && e.type == SDL_EVENT_FINGER_UP && within(pause_, x, y, 1.6f)) pause_tapped_ = true;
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
            else if (x < w_ * 0.5f) { // (the stick: its base where the thumb went down, or (fixed) where it's drawn)
                f.on = kOnStick, f.x = x, f.y = y;
                f.ox = fixed_ ? rest_x() : x, f.oy = fixed_ ? rest_y() : y;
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

    // The menu's button tapped since the last call.
    bool take_pause() {
        const bool t = pause_tapped_;
        pause_tapped_ = false;
        return t;
    }
    bool touching() const { return !fingers_.empty(); }
    void release_all() { fingers_.clear(); } // (the menu opened, the app sent away: nothing stays held)

    // What to draw: the whole set, or the menu's button alone.
    std::vector<Disc> view(bool pause_only) const {
        std::vector<Disc> v;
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
            // the stick where a finger holds it; at rest, faint, where the left thumb usually is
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
                v.push_back({rest_x(), rest_y(), stick_r_, kStickBase, "", false});
                v.push_back({rest_x(), rest_y(), knob_r_, kStickKnob, "", false});
            }
        }
        v.push_back(p);
        return v;
    }

    // The stick fixed in its drawn place (Settings::touch_stick_fixed), or floating.
    void set_fixed_stick(bool fixed) { fixed_ = fixed; }

    // Whether the set is shown: the setting, and (Auto) whether a controller is connected.
    static bool shown(int setting, bool controller) { return setting == 1 || (setting == 0 && !controller); }

private:
    // Left to right (the owner, 2026-12-08: Shift, Beat, Charge, Jump)
    static constexpr const char* kButtonLabels[4] = {"SHIFT", "BEAT", "CHARGE", "JUMP"};
    static constexpr Action kButtonActions[4] = {Action::Shift, Action::Beat, Action::Charge, Action::Jump};
    static constexpr int kOnStick = -1, kOnCoin = -2, kOnStart = -3, kOnPause = -4;
    struct Finger {
        int on = kOnStick; // a button's index (0-3), or one of the kOn values
        float ox = 0, oy = 0, x = 0, y = 0; // (the stick: where it went down, where it is)
    };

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

    // (the stick's place at rest, where the left thumb usually is; a fixed stick's always)
    float rest_x() const { return 60 * dp_ + stick_r_; }
    float rest_y() const { return h_ - 60 * dp_ - stick_r_; }

    float w_ = 1, h_ = 1, dp_ = 1, stick_r_ = 1, knob_r_ = 1;
    bool fixed_ = false;
    std::array<Disc, 4> buttons_{};
    std::array<Disc, 2> small_{};
    Disc pause_{};
    std::map<SDL_FingerID, Finger> fingers_;
    bool pause_tapped_ = false;
};

} // namespace tools
