// Sega/Yamaha 315-5687 SCSP (Saturn Custom Sound Processor): 32 slots that
// play 8- or 16-bit PCM from the chip's own sound RAM, with envelopes, LFOs,
// FM through the slots' ring buffer, and an effect DSP. The Model 3 sound
// board has two (m3::SoundBoard); the first one's timers, interrupts and
// MIDI input serve the sound CPU.
//
// Adapted from Supermodel's Src/Sound/SCSP.cpp, SCSPLFO.cpp and SCSPDSP.cpp
// (GPL-3.0-or-later; ElSemi's SCSP, R. Belmont's and Paul Prosser's MAME
// conversion, the Supermodel Team). Where this differs from it, see
// docs/fidelity.md.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace m3 {

class State;

class Scsp {
public:
    static constexpr uint32_t kRamSize = 0x80000; // 512 KB per chip (MAME's map; Supermodel gives it 1 MB)
    static constexpr int kSampleRate = 44100;

    // `ram` is the chip's sound RAM in 68000 byte order (big-endian words),
    // shared with the sound CPU. Only the master has timers and MIDI.
    Scsp(std::span<uint8_t> ram, bool master);

    // Register file, 0x000-0xEE3 within the chip (68000 view).
    uint8_t read8(uint32_t addr);
    uint16_t read16(uint32_t addr);
    void write8(uint32_t addr, uint8_t v);
    void write16(uint32_t addr, uint16_t v);

    // One output sample of this chip: 16-bit range, or 18-bit with DAC18B
    // (see the .cpp). `ext_left`/`ext_right` are the external inputs (EXTS
    // 0/1): mixed at slots 16/17's levels, and inputs to the effect DSP.
    // Nothing is connected to them on the Model 3 sound board.
    void sample(int32_t& left, int32_t& right, int16_t ext_left = 0, int16_t ext_right = 0);
    // Advance the timers by one sample (master).
    void tick_timers();
    // The interrupt level for the sound CPU, 0 when none (master).
    int irq_level();

    // MIDI input from the main board.
    void midi_in(uint8_t byte);
    std::size_t midi_pending() const { return static_cast<uint8_t>(midi_w_ - midi_r_); }
    uint64_t midi_dropped = 0;

    int active_slots() const;
    uint16_t common_reg(uint32_t addr) const { return regs_[(addr & 0x3E) / 2]; } // 0x400-0x42F, as last written
    uint16_t slot_reg(int slot, uint32_t addr) const { return slots_[static_cast<std::size_t>(slot & 31)].data[(addr & 0x1E) / 2]; }

    void state(State& s); // save states (runtime/state.hpp)

private:
    enum class EgState : uint8_t { Attack, Decay1, Decay2, Release };
    struct Slot {
        std::array<uint16_t, 16> data{};
        bool active = false;
        uint32_t base = 0;         // start address in RAM
        uint32_t cur = 0, nxt = 0; // play position, and the next sample's (18.14 fixed point)
        bool back = false;
        EgState eg = EgState::Release;
        uint16_t att = 0x3FF; // the envelope: 0 full volume, 0x3FF silent (0.09375 dB each)
        // One LFO, for pitch and amplitude: it runs whether the slot plays or not.
        uint8_t lfo = 0;       // its position, 256 steps a cycle
        uint16_t lfo_time = 1; // samples to the next step
    };
    struct Dsp {
        uint32_t rbp = 0, rbl = 8 * 1024;
        std::array<int16_t, 64> coef{};
        std::array<uint16_t, 32> madrs{};
        std::array<uint16_t, 128 * 4> mpro{};
        std::array<int32_t, 128> temp{};
        std::array<int32_t, 32> mems{};
        uint32_t dec = 0;
        std::array<int32_t, 16> mixs{};
        std::array<int16_t, 2> exts{};
        std::array<int16_t, 16> efreg{};
        bool stopped = true;
        int last_step = 0;
        // Registers that keep their value from one step, and one sample, to the next.
        int32_t acc = 0;     // 26 bits
        int32_t inputs = 0;  // 24 bits
        int32_t frc_reg = 0; // 13 bits
        int32_t y_reg = 0;   // 24 bits
        uint32_t adrs_reg = 0; // 12 bits
        // The memory access the last step started, done during the next one.
        int32_t memval = 0;    // the last word read, until an IWT takes it
        uint32_t rw_addr = 0;  // its word address
        uint16_t write_val = 0;
        uint8_t read_pending = 0; // 1: floating point, 2: 16-bit integer (NOFL)
        bool write_pending = false;
        // (each step's fields, taken out of mpro once it is written, not at every sample: not saved, made again)
        struct Step {
            uint8_t tra, twt, twa, xsel, ysel, ira, iwt, iwa, table, mwt, mrd, ewt, ewa, adrl, frcl, shift, yrl, negb,
                zero, bsel, nofl, coef, masa, adreb, nxadr;
        };
        std::array<Step, 128> steps{};
        bool steps_made = false;
    };

    void update_slot_reg(int s, uint32_t reg);
    void update_reg(uint32_t reg);
    void update_reg_read(uint32_t reg);
    void start_slot(Slot& slot);
    void stop_slot(Slot& slot, bool keyoff);
    void run_eg(Slot& slot) const;
    int32_t update_slot(Slot& slot, int pitch, int tremolo, uint16_t noise, int16_t& stack_out);
    uint8_t decode_sci(int irq) const;
    void dsp_step();
    void dsp_start();
    uint16_t ram_word(uint32_t word) const;
    void set_ram_word(uint32_t word, uint16_t v);
    void old_state(State& s);  // a state from before the chip followed Mednafen's: converted
    void check_loaded() const; // after loading a state: throws if it would index outside a table

    std::span<uint8_t> ram_;
    bool master_;
    std::array<uint16_t, 0x18> regs_{}; // 0x400-0x42F
    std::array<Slot, 32> slots_{};
    std::array<int16_t, 64> ring_{};
    uint8_t bufptr_ = 0;
    static constexpr int kStackDelay = 5; // a slot's output reaches ring_ this many slots later
    std::array<int16_t, kStackDelay> delay_{};
    std::array<bool, kStackDelay> delay_write_{}; // false: STWINH, not written
    uint8_t delay_ptr_ = 0;
    uint32_t noise_ = 1;        // the noise generator, 17 bits (SSCTL 1 and the LFOs' noise)
    uint32_t sample_count_ = 0; // samples made: clocks the envelopes and the timers
    Dsp dsp_;

    std::array<uint8_t, 3> timer_{};                   // timers A-C: their counts
    std::array<int16_t, 3> timer_load_{-1, -1, -1}; // a TIMx written, loaded at the timer's next clock (-1: none)

    uint16_t mcieb_ = 0, mcipd_ = 0;

    std::array<uint8_t, 256> midi_{};
    uint8_t midi_w_ = 0, midi_r_ = 0;
};

} // namespace m3
