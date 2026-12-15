// Spikeout's hooks (m3::GameSpec::hooks): observers in the recompiled game
// code for widescreen's sides (m3::TileSides). They only read the game's
// registers and memory, but for one: linked cabinets' empty enemy slots
// (reset_empty_enemies).
#pragma once

#include <cstdint>

namespace recomp {
class Context;
}

namespace m3::games {

// Calls the hooks at the blocks kHooks names (games/spikeofe.cpp).
void install_spikeout_hooks(recomp::Context& c);
// The hooks themselves, for a tool's own hook to pass the others on to.
void spikeout_hook(recomp::Context& c, uint32_t pc, void* user);
// The game's waits (the vblank wait's loop 0x36E08, the main loop's 0x36EF8, 0x36F24 and 0x36F44: each reading until
// an interrupt changes what it waits for) gone round at once up to the next thing due, rather than spun
// (recomp::Context::skip_loop: the same state, its time not spent). On unless turned off (gamerun and spikeout
// --no-idle-skip, SPIKEOUT_NO_IDLE_SKIP=1); every board of a process alike.
void set_idle_skip(bool on);

// Linked cabinets' empty enemy slots (docs/fidelity.md, "Enemies' empty slots"; a game's "Communication error", issue 53).
// A dead enemy's object keeps all it had but its first word, and a joining cabinet isn't sent it: each cabinet's then
// differ, and a player's move that looks at its target reads one when no enemy is in reach: the cabinets part. At the
// blocks resets_empty_enemies names, where linked cabinets come level, reset_empty_enemies makes every empty one the same.
// Nothing is done with one cabinet. A side run of another cabinet (tools::remote::Cabinets) must call it too: some of
// what it writes each cabinet keeps for itself.
bool resets_empty_enemies(uint32_t pc);
void reset_empty_enemies(recomp::Context& c, uint32_t pc);
// On unless turned off (gamerun --slot-reset off, SPIKEOUT_NO_SLOT_RESET=1: tests, and recordings made before it); every
// machine of a game alike (tools::build_id).
void set_enemy_slot_reset(bool on);
bool enemy_slot_reset();

// The radar (m3::Real3dSceneBuilder::set_hud_viewport): the first viewport (culling RAM 0x800000) at priority 3,
// over the whole screen (G and S its marks); at priority 0 the same viewport is the game's main scene (cut scenes).
constexpr uint32_t kRadarViewport = 0x800000;
constexpr int kRadarPriority = 3;

} // namespace m3::games
