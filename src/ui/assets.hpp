// The menu's files, embedded in the program at build time from assets/
// (cmake/embed_file.cmake): its fonts and its page and style sheet.
#pragma once

#include <cstddef>
#include <string_view>

namespace ui {

struct Asset {
    const unsigned char* data;
    std::size_t size; // a 0 follows the data
    std::string_view text() const { return {reinterpret_cast<const char*>(data), size}; }
};

namespace assets {
extern const Asset menu_rml, menu_rcss;
extern const Asset font_medium, font_semibold, font_bold_italic; // Barlow Condensed (SIL OFL)
// Every country's flag (the network seat list) and its RmlUi sprite sheet ("flag-au" and so on), as vf3-recomp has
// them (its tools/flags/make_flags.py: flag-icons by Panayiotis Lipiridis, MIT, assets/ui/flags-LICENSE.txt)
extern const Asset flags_png, flags_rcss;
// The players' platforms (the network seat list): "platform-windows", -macos, -linux, -android (tools/platform_icons.cpp)
extern const Asset platforms_png, platforms_rcss;
// A touch screen's buttons (ui::Menu::set_touch): a white disc and two rings (5% and 10% of the radius), edges
// smoothed (made once, 256 x 256), tinted as drawn: RmlUi's own round borders have no smoothing
extern const Asset touch_disc_png, touch_ring_png, touch_ring_thick_png;
// Its Talk button's microphone (the seat list's, larger: tools/platform_icons.cpp), white, 128 x 128
extern const Asset touch_mic_png;
// The iPad's own screen while the game is on a monitor (ui::Menu::set_pad): the owner's "B, fire glow" (2026-12-13),
// made by assets/ui/pad-art.html: the metal with the glow, the app icon's letters, and the metal buttons (each disc's
// radius 130 of its picture's 400 x 400, its shadow round it)
extern const Asset pad_fire_png, pad_logo_png, pad_button_png, pad_button_down_png, pad_base_png, pad_pause_png;
// The app's icon, 256 x 256 (assets/icon, tools/make-icons.ps1): the window's own (title bar, taskbar, macOS's Dock)
extern const Asset app_icon_png;
// The certificate authorities (assets/certs/cacert.pem, Mozilla's, MPL 2.0) curl trusts where the system gives none
// (iOS: CMake SPIKEOUT_CURL_MBEDTLS, net::set_ca_file); linked only there
extern const Asset ca_bundle_pem;
// SDL_GameControllerDB (assets/controllers, zlib licence): pads and sticks SDL has no layout of its own for
extern const Asset controller_db;
} // namespace assets

} // namespace ui
