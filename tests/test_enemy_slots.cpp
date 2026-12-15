// Linked cabinets' empty enemy slots (m3::games::reset_empty_enemies; docs/fidelity.md, "Enemies' empty slots").
#include "test.hpp"

#include "games/spikeofe_hooks.hpp"
#include "recomp/context.hpp"
#include "runtime/bus.hpp"
#include "runtime/rom.hpp"

#include <cstdint>
#include <vector>

namespace {
constexpr uint32_t kWork = 0x104200, kEnemies = 0x1B0000, kSize = 0x4000, kJoin = 0x59D78;

// A cabinet whose enemies' objects hold leftovers that depend on `salt`: 2 alive, 5 being made, 7 leaving.
struct Cabinet {
    m3::RomSet roms;
    m3::Bus bus{roms};
    recomp::Context c{bus, {}};
    Cabinet(uint32_t nodes, uint32_t salt) {
        bus.write8(0x10065A, static_cast<uint8_t>(nodes)), bus.write32(0x104118, kWork);
        for (uint32_t a = kEnemies; a < kEnemies + 16 * kSize; a += 4) bus.write32(a, a * 0x9E3779B1u ^ salt);
        for (uint32_t n = 0; n < 16; ++n) bus.write32(kEnemies + n * kSize, n == 2 ? 0x03200100 : 0);
        bus.write32(kWork + 16 + 4 * 2, 1), bus.write32(kWork + 144 + 4 * 5, 0x1234), bus.write32(kWork + 272, 0x80000000u >> 7);
    }
    std::vector<uint8_t> slot(uint32_t n) {
        const auto ram = bus.ram();
        return {ram.begin() + kEnemies + n * kSize, ram.begin() + kEnemies + n * kSize + 0x3F00};
    }
};
} // namespace

TEST_CASE("enemy slots: linked cabinets' empty ones come out the same, the others untouched") {
    Cabinet a(2, 0x11111111), b(2, 0x77777777);
    const auto alive = a.slot(2), coming = a.slot(5), leaving = a.slot(7);
    m3::games::spikeout_hook(a.c, kJoin, nullptr);
    m3::games::spikeout_hook(b.c, kJoin, nullptr);
    for (uint32_t n = 0; n < 16; ++n) {
        if (n == 2 || n == 5 || n == 7) continue;
        CHECK(a.slot(n) == b.slot(n));
        const uint32_t s = kEnemies + n * kSize;
        CHECK_EQ(a.bus.read8(s + 4), n);
        CHECK_EQ(a.bus.read8(s + 0x72), n + 4);
        CHECK_EQ(a.bus.read32(s + 0x1700), s + 0x1704);
        CHECK_EQ(a.bus.read32(s + 0x380), 0x447A0000u);
        CHECK_EQ(a.bus.read32(s + 0x44), 0u);
        CHECK_EQ(a.bus.read16(s + 0x3F22), 0u);
        CHECK_EQ(a.bus.read8(s + 0x3F24), 0u);
        CHECK(a.bus.read32(s + 0x3F40) != b.bus.read32(s + 0x3F40)); // (the rest of the tail: the join sends it)
    }
    CHECK(a.slot(2) == alive);
    CHECK(a.slot(5) == coming);
    CHECK(a.slot(7) == leaving);
}

TEST_CASE("enemy slots: one cabinet, or the reset off, changes nothing") {
    Cabinet alone(1, 0x11111111);
    const std::vector<uint8_t> before(alone.bus.ram().begin(), alone.bus.ram().end());
    m3::games::spikeout_hook(alone.c, kJoin, nullptr);
    CHECK(std::vector<uint8_t>(alone.bus.ram().begin(), alone.bus.ram().end()) == before);

    Cabinet off(2, 0x11111111);
    const auto slot = off.slot(0);
    m3::games::set_enemy_slot_reset(false);
    m3::games::spikeout_hook(off.c, kJoin, nullptr);
    m3::games::set_enemy_slot_reset(true);
    CHECK(off.slot(0) == slot);
}
