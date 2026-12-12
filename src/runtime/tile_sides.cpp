#include "runtime/tile_sides.hpp"

#include "runtime/state.hpp"

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace m3 {

namespace {

// The copy routine's change to each entry on its way to the name table
// (blocks 0x82b0 on): the dirty bit (15) off, bit 14 as bit 7.
uint32_t name_table_entry(uint16_t e) {
    const uint32_t v = e & 0x3FFFu;
    return v | (static_cast<uint32_t>(e & 0x80u) << 7);
}

bool valid(int layer, int row) { return layer >= 0 && layer < TileSides::kLayers && row >= 0 && row < TileSides::kRows; }

} // namespace

// The full-screen pictures whose sides are blurred: the stages' "NEXT STAGE
// COMING UP!!" cards, a run of maps (0x80 Diesel Town's, 0x7F the Ship
// Yard's, 0x7D and 0x7E the later stages': every card of the bot's whole
// game), and stage 1's closing story (0x82, Mikhail's eyes; its captions are
// maps of their own on layer 0). Found with gamerun --map-trace over the
// bot's run. Not the ranking (0x81: its fade) nor the heroes' faces (0x96:
// that picture scrolls, its sides are its own).
bool TileSides::blurred(uint16_t map) { return (map >= 0x7D && map <= 0x80) || map == 0x82; }

void TileSides::begin_map(int layer, uint16_t map, int first_row, int end_row) {
    if (on_map) on_map(layer, map, first_row, end_row);
    if (layer < 0 || layer >= kLayers) return;
    if (first_row <= 0 && end_row >= kScreenRows) { // (a map over the whole screen)
        picture_[layer] = blurred(map) ? map : 0;
        black_ = false;
    }
    if (credits(map)) black_ = true;
    for (int row = std::max(first_row, 0); row < std::min(end_row, kRows); ++row)
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < kSide; ++i) {
                Cell& c = pending_[static_cast<std::size_t>(index(layer, row, side != 0, i))];
                if (c.full && c.map == map && !c.drawn) c = Cell{};
            }
}

void TileSides::draw(int layer, int row, int column, uint16_t entry, uint16_t map) {
    if (!valid(layer, row)) return;
    const bool right = column >= kScreen;
    const int i = right ? column - kScreen : -1 - column;
    if (i < 0 || i >= kSide) return;
    pending_[static_cast<std::size_t>(index(layer, row, right, i))] = Cell{entry, map, 1, 1};
}

void TileSides::fade(int layer, int row, int column, uint16_t map) {
    if (!valid(layer, row)) return;
    const bool right = column >= kScreen;
    const int i = right ? column - kScreen : -1 - column;
    if (i < 0 || i >= kSide) return;
    pending_[static_cast<std::size_t>(index(layer, row, right, i))] = Cell{0, map, kFadeCell, 1};
}

void TileSides::fill_edge(int layer, int row, bool right) {
    if (!valid(layer, row)) return;
    for (int i = 0; i < kSide; ++i) {
        Cell& c = pending_[static_cast<std::size_t>(index(layer, row, right, i))];
        if (!c.drawn) c = Cell{};
    }
}

void TileSides::clear_layer(int layer) {
    if (layer < 0 || layer >= kLayers) return;
    picture_[layer] = 0;
    std::fill_n(hud_pending_.begin() + layer * kRows * kColumns, kRows * kColumns, uint8_t{0});
    for (int row = 0; row < kRows; ++row)
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < kSide; ++i) pending_[static_cast<std::size_t>(index(layer, row, side != 0, i))] = Cell{};
}

void TileSides::copy(int layer) {
    if (layer < 0 || layer >= kLayers) return;
    // The HUD's cells as shown: each row's pieces (one part's marked cells, gaps of up to kHudGap columns within;
    // another part's cells don't join them) moved whole to the side their middle is on; a piece about the
    // screen's middle stays.
    struct Piece {
        int row, begin, end;
        uint8_t part, way;
        std::size_t stack; // (the first piece of its stack; itself if it's that)
    };
    std::vector<Piece> pieces;
    std::size_t above = 0, above_end = 0; // (the row above's)
    for (int row = 0; row < kRows; ++row) {
        const std::size_t at = static_cast<std::size_t>((layer * kRows + row) * kColumns);
        const uint8_t* pending = hud_pending_.data() + at;
        uint8_t* shown = hud_shown_.data() + at;
        std::fill_n(shown, kColumns, uint8_t{0});
        std::array<bool, kScreen> placed{};
        for (int column = 0; column < kScreen; ++column) {
            const uint8_t part = pending[column];
            if (!part || placed[static_cast<std::size_t>(column)]) continue;
            int end = column + 1; // (past the piece's last cell)
            for (int next = end; next < kScreen && next <= end + kHudGap; ++next)
                if (pending[next] == part) end = next + 1;
            const int twice_middle = column + end; // (in half columns)
            const uint8_t way = std::abs(twice_middle - kScreen) < 2 * kHudMiddle ? 0 : twice_middle < kScreen ? kHudLeft : kHudRight;
            for (int c = column; c < end; ++c)
                if (pending[c] == part) shown[c] = way, placed[static_cast<std::size_t>(c)] = true;
            pieces.push_back({row, column, end, part, way, pieces.size()});
        }
        // A part's pieces one on another are one stack, every row going where its widest does: CHARGE is two rows
        // high and the count after it three, so the count's top row, a piece alone right of the middle, went to the
        // right without the rest (the owner, 2026-12-12).
        const auto first = [&](std::size_t i) {
            while (pieces[i].stack != i) i = pieces[i].stack;
            return i;
        };
        for (std::size_t i = above_end; i < pieces.size(); ++i)
            for (std::size_t k = above; k < above_end; ++k)
                if (pieces[i].part == pieces[k].part && pieces[i].begin < pieces[k].end && pieces[k].begin < pieces[i].end) {
                    const std::size_t a = first(i), b = first(k);
                    pieces[std::max(a, b)].stack = std::min(a, b);
                }
        above = above_end, above_end = pieces.size();
    }
    std::vector<std::size_t> widest(pieces.size());
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (pieces[i].stack != i) pieces[i].stack = pieces[pieces[i].stack].stack; // (an earlier piece: settled already)
        std::size_t& w = widest[pieces[i].stack];
        if (pieces[i].stack == i || pieces[i].end - pieces[i].begin > pieces[w].end - pieces[w].begin) w = i;
    }
    for (const Piece& p : pieces) {
        const uint8_t way = pieces[widest[p.stack]].way;
        if (way == p.way) continue;
        const std::size_t at = static_cast<std::size_t>((layer * kRows + p.row) * kColumns);
        for (int c = p.begin; c < p.end; ++c)
            if (hud_pending_[at + static_cast<std::size_t>(c)] == p.part) hud_shown_[at + static_cast<std::size_t>(c)] = way;
    }
    for (int row = 0; row < kRows; ++row)
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i < kSide; ++i) {
                const auto at = static_cast<std::size_t>(index(layer, row, side != 0, i));
                Cell& c = pending_[at];
                shown_[at] = c.full == kFadeCell ? kFade : c.full ? name_table_entry(c.entry) : kEmpty;
                c.drawn = 0;
            }
}

uint32_t TileSides::entry(int layer, int row, int column) const {
    if (!valid(layer, row)) return kEmpty;
    const bool right = column >= kScreen;
    const int i = right ? column - kScreen : -1 - column;
    if (i < 0 || i >= kSide) return kEmpty;
    return shown_[static_cast<std::size_t>(index(layer, row, right, i))];
}

bool TileSides::any(int layer, int row, bool right, int columns) const {
    if (!valid(layer, row)) return false;
    for (int i = 0; i < std::min(columns, kSide); ++i)
        if (shown_[static_cast<std::size_t>(index(layer, row, right, i))] != kEmpty) return true;
    return false;
}

void TileSides::state(State& s) {
    if (s.loading()) {
        picture_ = {}, black_ = false;
        // (the HUD's marks: none in a state from before them, until the game next draws its panels)
        hud_pending_ = {}, hud_shown_ = {}, buffers = {}, hud_watch = {};
    }
    // A state from before 21:9 (kOldSide columns a side, its own tag): those, the rest empty (until next drawn).
    if (s.tagged("tile sides")) {
        std::array<Cell, kCells / kSide * kOldSide> pending{};
        std::array<uint32_t, kCells / kSide * kOldSide> shown{};
        s.io(pending);
        s.io(shown);
        pending_ = {}, shown_ = filled();
        for (std::size_t line = 0; line < kCells / kSide; ++line)
            for (std::size_t i = 0; i < kOldSide; ++i) {
                pending_[line * kSide + i] = pending[line * kOldSide + i];
                shown_[line * kSide + i] = shown[line * kOldSide + i];
            }
        return;
    }
    const bool hud = !s.tagged("tile sides 26"); // (a state from before the HUD's marks: the sides only)
    if (hud) s.tag("tile sides hud");
    s.io(pending_);
    s.io(shown_);
    if (!hud) return;
    // The Widescreen HUD's marks (picture only, but a panel the game draws once, the credits, the copyright line,
    // would stay unmoved after a load until drawn again): the cells, the layers' buffers, the HUD layer as last
    // copied and the cells a HUD part wrote since, and a HUD part's watch (a state can be taken in one).
    s.io(hud_pending_);
    s.io(hud_shown_);
    s.io(buffers);
    s.io(hud_watch.until);
    s.io(hud_watch.before);
    s.io(hud_watch.seen);
    s.io(hud_watch.touched);
}

} // namespace m3
