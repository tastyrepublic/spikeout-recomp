// The four signal bars of a connection's time: one graphic everywhere (the friends list, the games to join, the seat list in a
// game; the owner's choice, 2026-12-26). Their colours are in each document's style sheet (.bars, .bar, .g .y .r, .on).
#pragma once

#include <algorithm>
#include <cmath>
#include <string>

namespace ui {

inline int signal_bars(int ms) { return ms < 0 ? 0 : ms < 40 ? 4 : ms < 80 ? 3 : ms < 140 ? 2 : 1; }

// (`ratio`: the window's pixels for one dp. Whole pixels, so that every bar is as wide as the others at any window size.)
inline std::string signal_bars_rml(int bars, float ratio) {
    auto px = [&](int dp) { return std::to_string(std::max(1L, std::lround(static_cast<double>(dp) * static_cast<double>(ratio)))) + "px"; };
    std::string rml = "<div class=\"bars " + std::string(bars >= 3 ? "g" : bars == 2 ? "y" : "r") + "\">";
    for (int b = 0; b < 4; ++b)
        rml += "<div class=\"bar" + std::string(b < bars ? " on" : "") + "\" style=\"height: " + px(5 + 3 * b) + "; width: " + px(3) + "; margin-left: " + px(1) +
               "; border-width: " + px(1) + ";\"></div>";
    return rml + "</div>";
}

} // namespace ui
