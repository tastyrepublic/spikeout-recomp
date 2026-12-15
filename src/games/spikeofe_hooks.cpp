// Spikeout's tile layers and widescreen (m3::TileSides). The game keeps
// each tile layer in a buffer in work RAM, 64 16-bit entries a row,
// described by a block (the layer's descriptor):
//
//   +8   columns (64)        +10  rows
//   +16  the buffer          +20  the tile generator's name table it is copied to
//   +38  flags (bit 0: changed)
//
// Three routines write the buffers (found with gamerun --watch-write):
//
//   0x948c  draws a tile map from ROM (its header at 0xFFD00004 + id * 4,
//           or 0xFFC00000 + id * 4: +4 width, +6 height, the entries
//           from +8), or a part of it, with r6 = y << 16 | x in tiles
//           (either may be negative), clipping it at the layer's rows and
//           columns (blocks 0x9640-0x96a8). Each entry's top bits are given
//           through a table in work RAM (tile banks given out at run time):
//           entry = (src & 0x7f) | (table[(src >> 6) & 0xfe] & 0xff80).
//           With flag 0x8000 it fills the rectangle with the blank tile
//           (0x20) instead, through 0x7e34.
//   0x7e34  fills w x h entries from byte offset r11 (y << 7 | x << 1) with r6.
//   0x795c  clears a whole layer (r3 its descriptor) to the blank tile (or 0):
//           after the ranking's gates, say, before the attract sequence.
//   0x8200  copies a layer's changed entries to its name table (bit 15 of
//           an entry in the buffer: copied; bit 14 there becomes bit 7).
//
// The hooks: 0x9628, in the draw routine with everything worked out but
// nothing clipped yet (r25 the entries less 2 of the part of the map drawn,
// its top left corner r10/r9 in the map, r26 x r27 its size, r28 the map's
// width, r6/r5 where it goes, r19 the layer, r29 the table, r18 the flags,
// r23 the map); 0x7e34, the fill's entry; 0x8230, the copy, r16 the layer;
// 0x795c, the clear's entry (its kept columns go with the layer: they had
// stayed, the title's wall beside every screen after a game over's ranking).
// The title's doors are one map (0x53, the whole title, 62 x 48), each door
// a part of it drawn at the screen's edge, wider as it closes; the title's
// strips after the attract sequence are parts of it too. The linking
// screen's pictures (0x39-0x3c) and the ranking's (0x81) fade out at their edges: fades.
#include "games/spikeofe_hooks.hpp"

#include "recomp/context.hpp"
#include "runtime/tile_sides.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace m3::games {

namespace {

constexpr uint32_t kDrawHook = 0x9628, kFillHook = 0x7E34, kCopyHook = 0x8230, kClearHook = 0x795C;
// The vblank wait's loop (0x36E04 reads the vblank count, -32712(r13), into r3; 0x36E08 reads it again into r4 until
// it differs): set_idle_skip.
constexpr uint32_t kVblankLoop = 0x36E08;
// And the main loop's waits: a word becoming non-zero (0x36EF8, -32620(r13)), the decrementer no longer negative
// (0x36F24), the vblank's other byte changing (0x36F44: -32709(r13), read into r3 at 0x36F40).
constexpr uint32_t kWordLoop = 0x36EF8, kDecLoop = 0x36F24, kIdleLoop = 0x36F44;
std::atomic<bool> idle_skip{std::getenv("SPIKEOUT_NO_IDLE_SKIP") == nullptr}; // (tests: SPIKEOUT_NO_IDLE_SKIP=1 off)
// The main loop's top (0x118AC, 8 cycles: lwz, addi, stw ... as the lifter counts its block), where link_frame
// (0x6D758) branches back when it holds a frame back (b 0x118AC after main_after_link, 0x36E94): the branch nests the
// loop in a C++ call that never returns (recomp::Context::restart_at). Off with SPIKEOUT_NO_LOOP_RESTART=1 (tests).
constexpr uint32_t kLoopTop = 0x118AC, kLoopTopCycles = 8;
const bool loop_restart = std::getenv("SPIKEOUT_NO_LOOP_RESTART") == nullptr;
// The stage's area starting (0x59C7C), a joining cabinet's and, with it, every linked one's at a linked area change
// (0x59D78), and the others' side of a join in the middle of an area, where they keep what they send it (0x72684).
constexpr uint32_t kAreaBegin = 0x59C7C, kAreaJoin = 0x59D78, kJoinSave = 0x72684;
std::atomic<bool> slot_reset{std::getenv("SPIKEOUT_NO_SLOT_RESET") == nullptr};
constexpr uint32_t kNameTables = 0xF10F8000, kNameTableSize = 0x2000;
constexpr uint16_t kBlank = 0x20; // the tile the clear flag fills with
// The staff credits' set-up fills their names' column (layer 0, 28 x 64
// from column 36) from 0xa164, before the sunset fades in, some 160 frames
// before their first map (the heading, 0xea).
constexpr uint32_t kCreditsSetUp = 0xA168;
// The title (map 0x53) and its wall's repeat past the map's edge: the
// rivets are about 50 pixels apart, and 31 columns on (a door's width, half
// the title) keeps that spacing across the join (49 and 48 pixels) and
// joins its photo best of the spacings that do (measured on the still
// title's layer: an average step of 19.7 and 19.1 across the joins, 14
// between neighbouring columns within the photo).
constexpr uint16_t kTitleMap = 0x53;
constexpr int32_t kTitleWallRepeat = 31;

// Pictures that fade out at an edge, past which the fading goes on
// (m3::TileSides::kFade): bit 0 the left edge, bit 1 the right.
// - The linking screen (a player joining a game in progress: "THE NEW
//   TEAM", the joining fighter, one map each, 0x39-0x3c, 62 x 48): a
//   spotlight on white, near black at the left edge. Its right edge is plain
//   white, carried as usual.
// - The ranking after a game over (TOP SPIKERS, 0x81, 62 x 48): a red
//   spotlight, near black at both edges (its rows' edge tiles carried on had
//   made the sides bright red).
int fades(uint16_t map) {
    if (map >= 0x39 && map <= 0x3C) return 1;
    if (map == 0x81) return 3;
    return 0;
}

// The game's HUD (the window's "Widescreen HUD", m3::TileSides::hud_mark): the cells drawn while one of its
// HUD routines runs, told by the return addresses its calls wait for (recomp::Context::return_address). The game
// screen's every-frame HUD routine (0x13654) calls each part in turn (seen drawing, gamerun with
// SPIKEOUT_HUD_DEBUG=1): the face (0x1A804, returning to 0x137D8), the enemy's panel (0x1ADE8, 0x137DC: its
// face, name and bar), SUPER ATTACK and its lightning (0x1B67C, 0x13804), the K.O. count (0x1BCE8, 0x1381C), the
// name and score (0x2A4AC, 0x13828) and the radar's panel (0x6252C, 0x13834); the credits (0x1DC48, from the coin
// and start routine, 0x11D8C), and a hit's points under the enemy's panel ("40 PTS": drawn from the hit's scoring,
// 0x29C28-0x2A12C). Not the time's digits (0x1BAB0, 0x13810) nor the time panel (0x1DA60, 0x13844: TIME and its
// banners, FIGHT!!, BREAK THE GATE!!), nor the tile scripts (0x13868, 0x13848: START!!, the bonus tally): the
// middle, which stays. Every write routine those use is watched: the tile map draw (0x9628), the fill (0x7E34)
// and one character (0x7A68: r3 the layer, r11 the byte offset); and as the energy bars are written straight into
// the buffer (0x9800's cell writers), the HUD layer's buffer is looked at as each part starts (kHudParts) and again
// where it returns: what it wrote is marked (each entry written loses the buffer's copied bit, set by the copy).
// (0x137D8 isn't a block of its own, the boss's bar called straight after: the face's watch ends as that starts.)
// The credits' routine also writes the screens' own lines at the bottom (CREDIT(S), PRESS START BUTTON under the
// continue count and the title): marked too, the middle's staying there (TileSides::hud). And a HUD cell
// that something else writes over (the game's own screens after play) is the HUD's no longer: at each copy of the
// layer, the cells changed since the last that no HUD part wrote this time.
constexpr uint32_t kPutCharHook = 0x7A68;
constexpr int kHudLayer = 0;
constexpr std::array<uint32_t, 7> kHudReturns = {0x137D8, 0x137DC, 0x13804, 0x1381C, 0x13828, 0x13834, 0x11D8C};
constexpr std::array<uint32_t, 7> kHudParts = {0x1A804, 0x1ADE8, 0x1B67C, 0x1BCE8, 0x2A4AC, 0x6252C, 0x1DC48};
// The HUD layer's buffer in work RAM (empty: not known yet, or not there).
std::span<const uint8_t> hud_buffer(recomp::Context& c) {
    const uint32_t at = c.bus.tile_sides().buffers[kHudLayer];
    constexpr std::size_t size = TileSides::kRows * TileSides::kColumns * 2;
    const auto ram = static_cast<const Bus&>(c.bus).ram();
    if (at == 0 || at >= ram.size() || ram.size() - at < size) return {};
    return ram.subspan(at, size);
}
// A cell drawn by `by` (the HUD part's return address, 0: not the HUD's; kHitPoints: a hit's points).
constexpr uint32_t kHitPoints = 1;
// The copyright line under the title and PRESS START BUTTON: the SEGA logo (its map's draw returning to 0x1A780),
// (C)SEGA (0x1A7A8) and the years (0x1A7D0's characters); the logo to the right corner, the line with it.
constexpr std::array<uint32_t, 3> kCopyrightReturns = {0x1A780, 0x1A7A8, 0x1A7D0};
// The HUD part's number in the marks (TileSides::hud_mark: one part's cells form the pieces moved; the copyright
// line's three one part, moved together): 0 none, 1 a hit's points, 2 the copyright line, 3 on kHudReturns'.
uint8_t hud_part(uint32_t by) {
    if (by == 0) return 0;
    if (by == kHitPoints) return 1;
    if (std::find(kCopyrightReturns.begin(), kCopyrightReturns.end(), by) != kCopyrightReturns.end()) return 2;
    const auto at = std::find(kHudReturns.begin(), kHudReturns.end(), by);
    return static_cast<uint8_t>(3 + (at - kHudReturns.begin())); // (one past them: a part not listed, never seen)
}
void set_hud(TileSides& sides, int layer, int row, int column, uint32_t by) {
    const bool hud = by != 0;
    sides.hud_mark(layer, row, column, hud_part(by));
    if (hud && layer == kHudLayer && row >= 0 && row < TileSides::kRows && column >= 0 && column < TileSides::kColumns)
        sides.hud_watch.touched[static_cast<std::size_t>(row * TileSides::kColumns + column)] = 1;
}
// A HUD part returning to `pc`, or starting (the address it returns to in LR).
void hud_part_end(recomp::Context& c, uint32_t pc) {
    TileSides& sides = c.bus.tile_sides();
    if (sides.hud_watch.until != pc || pc == 0) return;
    sides.hud_watch.until = 0;
    const auto buffer = hud_buffer(c);
    if (buffer.empty()) return;
    for (std::size_t i = 0; i < buffer.size(); i += 2)
        if (buffer[i] != sides.hud_watch.before[i] || buffer[i + 1] != sides.hud_watch.before[i + 1])
            set_hud(sides, kHudLayer, static_cast<int>(i / 2 / TileSides::kColumns), static_cast<int>(i / 2 % TileSides::kColumns), pc);
}
// The HUD layer about to be copied: its cells changed since the last copy that no HUD part wrote aren't the HUD's.
void hud_copied(recomp::Context& c) {
    TileSides& sides = c.bus.tile_sides();
    const auto buffer = hud_buffer(c);
    if (buffer.empty()) return;
    auto& w = sides.hud_watch;
    for (std::size_t i = 0; i < buffer.size(); i += 2) {
        const std::size_t cell = i / 2;
        // (the entry less its copied bit, bit 15: the buffer's big-endian halfword's first byte's top bit)
        const bool changed = (buffer[i] & 0x7F) != (w.seen[i] & 0x7F) || buffer[i + 1] != w.seen[i + 1];
        if (changed && !w.touched[cell])
            sides.hud_mark(kHudLayer, static_cast<int>(cell / TileSides::kColumns), static_cast<int>(cell % TileSides::kColumns), 0);
    }
    std::copy(buffer.begin(), buffer.end(), w.seen.begin());
    w.touched.fill(0);
}
void hud_part_start(recomp::Context& c) {
    TileSides& sides = c.bus.tile_sides();
    if (sides.hud_watch.until == 0x137D8) hud_part_end(c, 0x137D8); // (the face's: see above)
    sides.hud_watch.until = 0;
    const auto buffer = hud_buffer(c);
    if (buffer.empty() || std::find(kHudReturns.begin(), kHudReturns.end(), c.cpu.lr) == kHudReturns.end()) return;
    std::copy(buffer.begin(), buffer.end(), sides.hud_watch.before.begin());
    sides.hud_watch.until = c.cpu.lr;
}
constexpr uint32_t kHitPointsStart = 0x29C28, kHitPointsEnd = 0x2A12C;
uint32_t in_hud(const recomp::Context& c) { // (the HUD part drawing: set_hud's `by`)
    const std::size_t depth = std::min<std::size_t>(c.return_depth(), 4096);
    for (std::size_t i = depth; i-- > 0;) {
        const uint32_t to = c.return_address(i);
        if (std::find(kHudReturns.begin(), kHudReturns.end(), to) != kHudReturns.end()) return to;
        if (to >= kHitPointsStart && to < kHitPointsEnd) return kHitPoints;
        if (std::find(kCopyrightReturns.begin(), kCopyrightReturns.end(), to) != kCopyrightReturns.end()) return to;
    }
    return 0;
}
void mark_hud(recomp::Context& c, int layer, int32_t x, int32_t y, int32_t w, int32_t h) {
    const uint32_t hud = in_hud(c);
    static const bool debug = std::getenv("SPIKEOUT_HUD_DEBUG") != nullptr;
    if (debug) {
        std::fprintf(stderr, "hud %x layer %d x %d y %d w %d h %d pc %x calls", hud, layer, x, y, w, h, c.cpu.pc);
        for (std::size_t i = 0; i < std::min<std::size_t>(c.return_depth(), 4096); ++i)
            std::fprintf(stderr, " %x", c.return_address(i));
        std::fprintf(stderr, "\n");
    }
    TileSides& sides = c.bus.tile_sides();
    for (int32_t row = std::max(y, 0); row < std::min(y + h, int32_t{TileSides::kRows}); ++row)
        for (int32_t column = std::max(x, 0); column < std::min(x + w, int32_t{TileSides::kColumns}); ++column)
            set_hud(sides, layer, row, column, hud);
}

// The tile layer a descriptor is copied to (-1: none known); its columns and rows.
int layer_of(recomp::Context& c, uint32_t desc, int& columns, int& rows) {
    const uint32_t table = c.bus.read32(desc + 20);
    columns = static_cast<int16_t>(c.bus.read16(desc + 8));
    rows = static_cast<int16_t>(c.bus.read16(desc + 10));
    if (table < kNameTables || (table - kNameTables) % kNameTableSize || (table - kNameTables) / kNameTableSize >= 4) return -1;
    if (columns != TileSides::kColumns || rows <= 0 || rows > TileSides::kRows) return -1;
    return static_cast<int>((table - kNameTables) / kNameTableSize);
}

// The draw routine at 0x9628: a part of a map (x0, y0 from its top left
// corner, w x h; all of it without a part given) about to go at column x,
// row y. Past the screen's edges go the part's columns there, and where the
// part reaches an edge, the map's columns beyond it, as far as the map goes
// (the doors: the half of the title not yet on the screen, or gone from
// it); never the map's columns between the part's inner end and an edge.
void draw(recomp::Context& c) {
    const auto& r = c.cpu.gpr;
    int columns = 0, rows = 0;
    const int layer = layer_of(c, r[19], columns, rows);
    if (layer < 0) return;
    TileSides& sides = c.bus.tile_sides();
    const auto map = static_cast<uint16_t>(r[23]);
    const auto x = static_cast<int32_t>(r[6]), y = static_cast<int32_t>(r[5]);
    const auto w = static_cast<int32_t>(r[26]), h = static_cast<int32_t>(r[27]);
    sides.begin_map(layer, map, y, y + std::max(h, 0));
    mark_hud(c, layer, x, y, w, h);
    const auto stride = static_cast<int32_t>(r[28]), x0 = static_cast<int32_t>(r[10]), y0 = static_cast<int32_t>(r[9]);
    if (w <= 0 || h <= 0 || stride <= 0 || stride > 1024) return;
    // The map's entries less 2 (its header's height just before them).
    const uint32_t base = r[25] - static_cast<uint32_t>(y0 * stride + x0) * 2;
    const auto height = static_cast<int32_t>(c.bus.read16(base));
    const bool clear = (r[18] & 0x8000) != 0;
    const bool reaches_left = x <= 0, reaches_right = x + w >= TileSides::kScreen;
    auto source = [&](int32_t mr, int32_t mc) { return c.bus.read16(base + 2 + static_cast<uint32_t>(mr * stride + mc) * 2); };
    // Past the map's own edge: in rows whose edge on that side is the row's
    // background (at least 4 of its tiles: the title's band, its logo and the
    // black bar), that tile carried on, as the tile generator carries a still
    // picture's (TilegenRenderer::set_extend). In the title's other rows (its
    // riveted wall, a photo of 62 different tiles a row: none repeats), the
    // title itself again kTitleWallRepeat columns along. Other maps' other
    // rows are left to widescreen's usual sides.
    auto background = [&](int32_t mr, int32_t edge) {
        const uint16_t tile = source(mr, edge);
        int count = 0;
        for (int32_t mc = 0; mc < stride && count < 4; ++mc) count += source(mr, mc) == tile;
        return count >= 4;
    };
    const bool title = map == kTitleMap && stride > kTitleWallRepeat;
    auto put = [&](int32_t row, int32_t column, bool carry) {
        const bool part = column >= x && column < x + w;
        if (!part && !(column < x ? reaches_left : reaches_right)) return;
        const int32_t mr = y0 + (row - y);
        int32_t mc = x0 + (column - x);
        if (carry) {
            mc = std::clamp(mc, 0, stride - 1);
        } else {
            while (mc < 0) mc += kTitleWallRepeat;
            while (mc >= stride) mc -= kTitleWallRepeat;
        }
        uint16_t entry = kBlank;
        if (!clear) {
            const uint16_t src = source(mr, mc);
            const auto bank = static_cast<uint16_t>(c.bus.read16(r[29] + ((src >> 6) & 0xFEu)));
            entry = static_cast<uint16_t>((src & 0x7F) | (bank & 0xFF80));
        }
        sides.draw(layer, row, column, entry, map);
    };
    for (int32_t row = std::max(y, 0); row < std::min(y + h, rows); ++row) { // (clipped as the game does)
        const int32_t mr = y0 + (row - y);
        if (mr < 0 || mr >= height) continue;
        if (reaches_left && !clear && (fades(map) & 1)) {
            for (int32_t column = -TileSides::kSide; column < 0; ++column) sides.fade(layer, row, column, map);
        } else if (reaches_left) {
            const bool carry = background(mr, 0);
            if (carry || title)
                for (int32_t column = -TileSides::kSide; column < 0; ++column) put(row, column, carry);
        }
        if (reaches_right && !clear && (fades(map) & 2)) {
            for (int32_t column = TileSides::kScreen; column < TileSides::kScreen + TileSides::kSide; ++column)
                sides.fade(layer, row, column, map);
        } else if (reaches_right) {
            const bool carry = background(mr, stride - 1);
            if (carry || title)
                for (int32_t column = TileSides::kScreen; column < TileSides::kScreen + TileSides::kSide; ++column)
                    put(row, column, carry);
        }
    }
}

// The fill routine: one reaching the screen's edge empties what was kept past it on its rows.
void fill(recomp::Context& c) {
    const auto& r = c.cpu.gpr;
    int columns = 0, rows = 0;
    const int layer = layer_of(c, r[3], columns, rows);
    if (layer < 0) return;
    const auto w = static_cast<int32_t>(r[4]), h = static_cast<int32_t>(r[5]);
    // (the offset may be negative: the title's last band clear starts a row above the layer)
    const int32_t row_bytes = columns * 2, offset = static_cast<int32_t>(r[11]);
    const int32_t y = offset >= 0 ? offset / row_bytes : -((-offset + row_bytes - 1) / row_bytes);
    const int32_t x = (offset - y * row_bytes) / 2;
    mark_hud(c, layer, x, y, w, h);
    const bool left = x == 0, right = x + w >= TileSides::kScreen;
    if (c.cpu.lr == kCreditsSetUp) c.bus.tile_sides().begin_credits();
    if (!left && !right) return;
    for (int32_t row = y; row < y + h && row < rows; ++row) {
        if (left) c.bus.tile_sides().fill_edge(layer, row, false);
        if (right) c.bus.tile_sides().fill_edge(layer, row, true);
    }
}

// One character (layer_put_char's entry): r3 the layer, r11 the byte offset of its entry.
void put_char(recomp::Context& c) {
    int columns = 0, rows = 0;
    const int layer = layer_of(c, c.cpu.gpr[3], columns, rows);
    if (layer < 0) return;
    const auto offset = static_cast<int32_t>(c.cpu.gpr[11]);
    if (offset < 0) return;
    // Its cells by the font (r5): 5 a column of two (the attract's CREDIT(S)), 6 and 7 two columns of three (PRESS
    // START BUTTON), the others one.
    const uint32_t font = c.cpu.gpr[5];
    const int w = font == 6 || font == 7 ? 2 : 1, h = font == 5 ? 2 : font == 6 || font == 7 ? 3 : 1;
    mark_hud(c, layer, (offset % (columns * 2)) / 2, offset / (columns * 2), w, h);
}

void copy(recomp::Context& c) {
    int columns = 0, rows = 0;
    const int layer = layer_of(c, c.cpu.gpr[16], columns, rows);
    if (layer < 0) return;
    c.bus.tile_sides().buffers[static_cast<std::size_t>(layer)] = c.bus.read32(c.cpu.gpr[16] + 16);
    if (layer == kHudLayer) hud_copied(c);
    c.bus.tile_sides().copy(layer);
}

// The clear routine: the whole layer blank, what was kept past its edges too.
void clear(recomp::Context& c) {
    int columns = 0, rows = 0;
    const int layer = layer_of(c, c.cpu.gpr[3], columns, rows);
    if (layer >= 0) c.bus.tile_sides().clear_layer(layer);
}

} // namespace

namespace {
void hook(recomp::Context& c, uint32_t pc) {
    if (pc == kLoopTop) { // (the main loop's top: a branch back to it from link_frame dropped its C++ frames)
        c.restart_landed();
        if (loop_restart && c.restart_allowed()) c.restart_at(pc, kLoopTopCycles);
        return;
    }
    if (resets_empty_enemies(pc)) return reset_empty_enemies(c, pc);
    if (pc == kDrawHook) draw(c);
    else if (pc == kFillHook) fill(c);
    else if (pc == kCopyHook) copy(c);
    else if (pc == kClearHook) clear(c);
    else if (pc == kPutCharHook) put_char(c);
    else if (std::find(kHudParts.begin(), kHudParts.end(), pc) != kHudParts.end()) hud_part_start(c);
    else if (std::find(kHudReturns.begin(), kHudReturns.end(), pc) != kHudReturns.end()) hud_part_end(c, pc);
    else if (!idle_skip.load(std::memory_order_relaxed))
        return;
    // (each a loop of one block that reads and compares, gone round again while what it waits for hasn't come: only
    // an interrupt changes it, and the next is where skip_loop stops)
    else if (pc == kVblankLoop && c.read8(c.cpu.gpr[13] + 0xFFFF8038u) == static_cast<uint8_t>(c.cpu.gpr[3]))
        c.skip_loop(4); // (lbz r4, -32712(r13); cmpw r4, r3; beq)
    else if (pc == kIdleLoop && c.read8(c.cpu.gpr[13] + 0xFFFF803Bu) == static_cast<uint8_t>(c.cpu.gpr[3]))
        c.skip_loop(4); // (lbz r4, -32709(r13); cmpw r4, r3; beq)
    else if (pc == kWordLoop && c.read32(c.cpu.gpr[13] + 0xFFFF8094u) == 0)
        c.skip_loop(4); // (lwz r3, -32620(r13); cmplwi r3, 0; beq)
    else if (pc == kDecLoop && static_cast<int32_t>(c.read_dec()) < 0)
        c.skip_loop(5); // (mfspr r4, dec; cmpwi r4, 0; blt: the decrementer only counts on down until an interrupt)
}
} // namespace

bool resets_empty_enemies(uint32_t pc) { return pc == kAreaBegin || pc == kAreaJoin || pc == kJoinSave; }

void reset_empty_enemies(recomp::Context& c, uint32_t pc) {
    constexpr uint32_t kNodes = 0x10065A, kEnemiesWork = 0x104118; // (how many cabinets; the enemies' work, a pointer)
    constexpr uint32_t kEnemies = 0x1B0000, kSize = 0x4000, kSlots = 16;
    constexpr uint32_t kCleared = 0x3F00; // (what a character's set-up clears of it: rob_create, 0x1E3D8)
    constexpr uint32_t kFar = 0x447A0000; // (1000.0: out of every reach)
    if (!slot_reset.load(std::memory_order_relaxed) || c.read8(kNodes) < 2) return;
    const uint32_t work = c.read32(kEnemiesWork);
    if (work == 0 || work >= 0x800000) return; // (not set up yet)
    const uint32_t active = c.read32(work + 272);
    uint32_t done = 0; // (a bit a slot)
    const auto put = [&](uint32_t a, uint32_t v) { // (only what changes: a page not written isn't copied by rollback)
        if (c.read32(a) != v) c.write32(a, v);
    };
    for (uint32_t n = 0; n < kSlots; ++n) {
        const uint32_t s = kEnemies + kSize * n;
        if (c.read32(s) != 0 || c.read32(work + 16 + 4 * n) != 0 || c.read32(work + 144 + 4 * n) != 0 || (active & (0x80000000u >> n)))
            continue; // (an enemy there, or coming or going)
        done |= 1u << n;
        for (uint32_t at = 4; at < kCleared; at += 4) {
            switch (at) {
            // What the game still reads of an empty one is kept as a set-up makes it: its number, its number among the
            // characters (+0x72, read as an index: 0 is player 1) and its pointer to its own places.
            case 0x04: put(s + at, n << 24); break;
            case 0x70: put(s + at, (n + 4) << 8); break;
            case 0x1700: put(s + at, s + 0x1704); break;
            case 0x10: case 0x18: case 0x380: case 0x388: case 0x1720: case 0x1728: put(s + at, kFar); break;
            default: put(s + at, 0);
            }
        }
        // (past what a set-up clears, and set by it only for players: a new enemy has a dead one's)
        if (c.read16(s + 0x3F22) != 0) c.write16(s + 0x3F22, 0);
        if (c.read8(s + 0x3F24) != 0) c.write8(s + 0x3F24, 0);
    }
    static const bool log = std::getenv("SPIKEOUT_SLOT_RESET_LOG") != nullptr; // (tests)
    if (log)
        std::printf("empty enemy slots reset: node %u of %u, count %u, pc %08x, slots %04x\n", c.read8(0x10065B), c.read8(kNodes),
                    c.read32(0x1000A8), pc, done);
}

void set_enemy_slot_reset(bool on) { slot_reset.store(on, std::memory_order_relaxed); }
bool enemy_slot_reset() { return slot_reset.load(std::memory_order_relaxed); }

void spikeout_hook(recomp::Context& c, uint32_t pc, void*) { hook(c, pc); }

void set_idle_skip(bool on) { idle_skip.store(on, std::memory_order_relaxed); }

void install_spikeout_hooks(recomp::Context& c) { c.set_hook(spikeout_hook, nullptr); }

} // namespace m3::games
