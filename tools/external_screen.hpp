// The game on a monitor or a TV connected to the iPad, by itself (the owner, 2026-12-13): a second window made on it
// for the game, full screen in the monitor's own shape and size, while the iPad's own window shows the touch controls
// (ui::Menu::set_pad). Without the second window the system mirrors the iPad's screen, in the iPad's 4:3.
//
// iOS gives an app a monitor as a scene of its own, a moment after the display (SDL 3.4.20 and newer leave it alone;
// a window SDL makes for that display then takes it). A window made before the scene is there would land on the iPad's
// own screen, so it's asked for first (tools::ios::monitor_ready).
//
// Tests (a computer): SPIKEOUT_TEST_MONITOR=FRAME[,FRAME...], an ordinary second window as the monitor, "connected"
// from the shown game's first of these frames, "unplugged" at the next, and so on; SPIKEOUT_TEST_MONITOR_SIZE=WxH its
// size (1280x720).
#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#ifdef SPIKEOUT_IOS
#include "ios_files.hpp"
#endif

namespace tools {

class ExternalScreen {
public:
    // Whether this device can have one (its setting is in the menu).
    static bool possible() {
#ifdef SPIKEOUT_IOS
        return true;
#else
        return std::getenv("SPIKEOUT_TEST_MONITOR") != nullptr;
#endif
    }

    SDL_Window* window() const { return window_; } // the game's, on the monitor; null: none

    enum class Change { none, connected, gone };
    // Looked at each pass of the window's loop (`events`: a display came or went, so now; else four times a second):
    // `wanted` the player's setting, `frame` the shown game's. connected: window() is new, to be drawn to; gone:
    // nothing may draw to window() any more, and close() is next.
    Change look(SDL_Window* own, bool wanted, uint64_t frame, bool events) {
        const auto now = std::chrono::steady_clock::now();
        if (!events && now < next_) return Change::none;
        next_ = now + std::chrono::milliseconds(250);
        const SDL_DisplayID there = wanted ? find(own, frame) : 0;
        if (window_) return there == display_ ? Change::none : Change::gone;
        if (!there || there == refused_) {
            if (!there) refused_ = 0;
            return Change::none;
        }
        return open(own, there) ? Change::connected : Change::none;
    }
    // It can't be drawn to: not tried again until it's connected again.
    void refuse() { refused_ = display_, close(); }
    void close() {
        if (window_) SDL_DestroyWindow(window_);
        window_ = nullptr;
        display_ = 0;
    }

private:
    static SDL_DisplayID find(SDL_Window* own, uint64_t frame) {
#ifdef SPIKEOUT_IOS
        (void)frame;
        if (!ios::monitor_ready()) return 0;
        const SDL_DisplayID ours = SDL_GetDisplayForWindow(own);
        SDL_DisplayID found = 0;
        int count = 0;
        if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
            for (int i = 0; i < count && !found; ++i)
                if (displays[i] != ours) found = displays[i];
            SDL_free(displays);
        }
        return found;
#else
        (void)own;
        static const char* const at = std::getenv("SPIKEOUT_TEST_MONITOR");
        unsigned passed = 0;
        for (const char* p = at; p && *p;) {
            char* end = nullptr;
            const uint64_t f = std::strtoull(p, &end, 10);
            if (end == p) break;
            if (frame >= f) ++passed;
            p = *end == ',' ? end + 1 : end;
        }
        return passed % 2 ? SDL_GetPrimaryDisplay() : 0;
#endif
    }

    bool open(SDL_Window* own, SDL_DisplayID display) {
        int w = 1280, h = 720;
        SDL_WindowFlags flags = SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef SPIKEOUT_IOS
        flags |= SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS;
        SDL_Rect bounds;
        if (SDL_GetDisplayBounds(display, &bounds)) w = bounds.w, h = bounds.h;
#else
        if (const char* size = std::getenv("SPIKEOUT_TEST_MONITOR_SIZE")) std::sscanf(size, "%dx%d", &w, &h);
#endif
        const SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Spikeout: Final Edition (the monitor)");
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(flags));
        window_ = SDL_CreateWindowWithProperties(props);
        SDL_DestroyProperties(props);
        display_ = display;
        if (!window_) {
            std::printf("spikeout: the monitor can't be used: %s\n", SDL_GetError());
            refused_ = display;
            return false;
        }
#ifdef SPIKEOUT_IOS
        ios::keep_keys(own); // (shown, it took the keyboard: the iPad's own window keeps it)
#else
        (void)own;
#endif
        return true;
    }

    SDL_Window* window_ = nullptr;
    SDL_DisplayID display_ = 0, refused_ = 0;
    std::chrono::steady_clock::time_point next_{};
};

} // namespace tools
