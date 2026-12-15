// SCSP: see scsp.hpp. Adapted from Supermodel's Src/Sound/SCSP.cpp,
// SCSPLFO.cpp and SCSPDSP.cpp:
//
//   Supermodel, a Sega Model 3 Arcade Emulator.
//   Copyright 2003-2026 The Supermodel Team.
//   SCSP emulation by ElSemi; MAME conversion by R. Belmont, ElSemi and
//   Paul Prosser.
//
//   Supermodel is free software: you can redistribute it and/or modify it
//   under the terms of the GNU General Public License as published by the
//   Free Software Foundation, either version 3 of the License, or (at your
//   option) any later version.
//
// Brought over as of its commit b1f2c16 (2026-10-21), which follows
// Mednafen's SCSP (tested on hardware): the same output, sample for sample.
//
// Changes from it: one object per chip (the original keeps both chips and
// the MIDI FIFO in globals); RAM in 68000 byte order and 512 KB (it has
// 1 MB); an external input for each side (MAME); the DSP's program decoded
// once, not on every sample.
#include "runtime/scsp.hpp"
#include "runtime/state.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace m3 {
namespace {

constexpr int kShift = 12;     // volume fixed point
constexpr int kAddrShift = 14; // sample position fixed point, as on the chip

// ---- Slot register fields ----
struct Fields {
    const std::array<uint16_t, 16>& d;
    unsigned keyonex() const { return d[0] & 0x1000; }
    unsigned keyonb() const { return d[0] & 0x0800; }
    unsigned sbctl() const { return (d[0] >> 9) & 3; }
    unsigned ssctl() const { return (d[0] >> 7) & 3; }
    unsigned lpctl() const { return (d[0] >> 5) & 3; }
    unsigned pcm8b() const { return d[0] & 0x10; }
    uint32_t sa() const { return (static_cast<uint32_t>(d[0] & 0xF) << 16) | d[1]; }
    uint32_t lsa() const { return d[2]; }
    uint32_t lea() const { return d[3]; }
    unsigned d2r() const { return (d[4] >> 11) & 0x1F; }
    unsigned d1r() const { return (d[4] >> 6) & 0x1F; }
    unsigned eghold() const { return d[4] & 0x20; }
    unsigned ar() const { return d[4] & 0x1F; }
    unsigned lpslnk() const { return d[5] & 0x4000; }
    unsigned krs() const { return (d[5] >> 10) & 0xF; }
    unsigned dl() const { return (d[5] >> 5) & 0x1F; }
    unsigned rr() const { return d[5] & 0x1F; }
    unsigned stwinh() const { return d[6] & 0x200; }
    unsigned sdir() const { return d[6] & 0x100; }
    unsigned tl() const { return d[6] & 0xFF; }
    unsigned mdl() const { return (d[7] >> 12) & 0xF; }
    unsigned mdxsl() const { return (d[7] >> 6) & 0x3F; }
    unsigned mdysl() const { return d[7] & 0x3F; }
    unsigned oct() const { return (d[8] >> 11) & 0xF; }
    unsigned fns() const { return d[8] & 0x3FF; }
    unsigned lfore() const { return d[9] & 0x8000; }
    unsigned lfof() const { return (d[9] >> 10) & 0x1F; }
    unsigned plfows() const { return (d[9] >> 8) & 3; }
    unsigned plfos() const { return (d[9] >> 5) & 7; }
    unsigned alfows() const { return (d[9] >> 3) & 3; }
    unsigned alfos() const { return d[9] & 7; }
    unsigned isel() const { return (d[10] >> 3) & 0xF; }
    unsigned imxl() const { return d[10] & 7; }
    unsigned disdl() const { return (d[11] >> 13) & 7; }
    unsigned dipan() const { return (d[11] >> 8) & 0x1F; }
    unsigned efsdl() const { return (d[11] >> 5) & 7; }
    unsigned efpan() const { return d[11] & 0x1F; }
};

// ---- Tables, built once ----
constexpr float kSdlDb[8] = {-1000000.0f, -36.0f, -30.0f, -24.0f, -18.0f, -12.0f, -6.0f, 0.0f};

struct Tables {
    std::array<int32_t, 0x400> eg{};
    std::vector<int> lpan, rpan; // by TL | PAN << 8 | SDL << 13

    Tables() : lpan(0x10000), rpan(0x10000) {
        for (int i = 0; i < 0x400; ++i)
            eg[i] = static_cast<int32_t>(std::pow(10.0, (3.0 * (i - 0x3FF) / 32.0) / 20.0) * (1 << kShift));
        for (int i = 0; i < 0x10000; ++i) {
            const int itl = i & 0xFF, ipan = (i >> 8) & 0x1F, isdl = (i >> 13) & 7;
            float db = 0;
            const float tl_steps[8] = {0.4f, 0.8f, 1.5f, 3.0f, 6.0f, 12.0f, 24.0f, 48.0f};
            for (int b = 0; b < 8; ++b)
                if (itl & (1 << b)) db -= tl_steps[b];
            const float tl = std::pow(10.0f, db / 20.0f);
            db = 0;
            const float pan_steps[4] = {3.0f, 6.0f, 12.0f, 24.0f};
            for (int b = 0; b < 4; ++b)
                if (ipan & (1 << b)) db -= pan_steps[b];
            const float pan = (ipan == 0xF || ipan == 0x1F) ? 0.0f : std::pow(10.0f, db / 20.0f);
            const float l = ipan < 0x10 ? pan : 1.0f, r = ipan < 0x10 ? 1.0f : pan;
            const float sdl = isdl ? std::pow(10.0f, kSdlDb[isdl] / 20.0f) : 0.0f;
            lpan[i] = static_cast<int>(static_cast<float>(1 << kShift) * (4.0f * l * tl * sdl));
            rpan[i] = static_cast<int>(static_cast<float>(1 << kShift) * (4.0f * r * tl * sdl));
        }
    }
};

const Tables& tables() {
    static const Tables t;
    return t;
}

// ---- Envelope (Supermodel's, following Mednafen's, tested on hardware) ----

// Key rate scaling: KRS and the octave, 0-15, added to every rate; KRS 15 is off.
unsigned key_scale(const Fields& f) {
    if (f.krs() == 0xF) return 0;
    return static_cast<unsigned>(std::clamp(static_cast<int>(f.krs()) + static_cast<int>(f.oct() ^ 8) - 8, 0, 0xF));
}

// ---- LFO ----

uint32_t next_noise(uint32_t n) { return (n >> 1) | ((((n >> 5) ^ n) & 1) << 16); }

// The pitch LFO: added to the 11-bit frequency number, scaled with it so its
// depth in cents is about the same for every note (Mednafen's depth, about
// 210 cents either way at PLFOS 7; the manual's table gives twice that).
int pitch_lfo(uint8_t c, const Fields& f, uint32_t noise) {
    if (f.plfos() == 0) return 0;
    int v = 0;
    switch (f.plfows()) {
    case 0: v = static_cast<int8_t>(c & ~1); break;                                                                      // saw
    case 1: v = (c & 0x80) ? -0x80 : 0x7E; break;                                                                        // square
    case 2: v = static_cast<int8_t>((((c & 0x3F) ^ ((c & 0x40) ? 0x3F : 0)) ^ ((c & 0x80) ? 0x7F : 0)) << 1); break; // triangle
    default: v = static_cast<int8_t>(noise & ~1u); break;
    }
    v >>= 7 - f.plfos();
    return (static_cast<int>(0x40 ^ (f.fns() >> 4)) * v) >> 6;
}

// The amplitude LFO: attenuation added to the envelope's, to about 24 dB at ALFOS 7.
int amplitude_lfo(uint8_t c, const Fields& f, uint32_t noise) {
    if (f.alfos() == 0) return 0;
    unsigned v = 0;
    switch (f.alfows()) {
    case 0: v = c & ~1u; break;                                                           // saw
    case 1: v = (c & 0x80) ? 0xFE : 0; break;                                             // square
    case 2: v = static_cast<uint8_t>((c ^ ((c & 0x80) ? 0xFF : 0)) << 1); break; // triangle
    default: v = noise & 0xFE; break;
    }
    return static_cast<int>(v >> (7 - f.alfos()));
}

int clip16(int v) { return std::clamp(v, -32768, 32767); }

// DSP memory words: a 4-bit exponent, sign and 11-bit mantissa.
uint16_t pack(int32_t val) {
    const int sign = (val >> 23) & 1;
    uint32_t temp = static_cast<uint32_t>(val ^ (val << 1)) & 0xFFFFFF;
    int exponent = 0;
    for (int k = 0; k < 12; ++k) {
        if (temp & 0x800000) break;
        temp <<= 1;
        ++exponent;
    }
    val = exponent < 12 ? (val << exponent) & 0x3FFFFF : val << 11;
    val >>= 11;
    val &= 0x7FF;
    val |= sign << 15;
    val |= exponent << 11;
    return static_cast<uint16_t>(val);
}

int32_t unpack(uint16_t val) {
    const int sign = (val >> 15) & 1;
    int exponent = (val >> 11) & 0xF;
    const int mantissa = val & 0x7FF;
    int32_t uval = mantissa << 11;
    if (exponent > 11) {
        exponent = 11;
        uval |= sign << 22;
    } else {
        uval |= (sign ^ 1) << 22;
    }
    uval |= sign << 23;
    uval = static_cast<int32_t>(static_cast<uint32_t>(uval) << 8) >> 8;
    return uval >> exponent;
}

constexpr int32_t sign_extend(int bits, uint32_t v) { return static_cast<int32_t>(v << (32 - bits)) >> (32 - bits); }

} // namespace

Scsp::Scsp(std::span<uint8_t> ram, bool master) : ram_(ram), master_(master) { (void)tables(); }

uint16_t Scsp::ram_word(uint32_t word) const {
    const uint32_t a = (word * 2) & (kRamSize - 1);
    return static_cast<uint16_t>(ram_[a] << 8 | ram_[a + 1]);
}

void Scsp::set_ram_word(uint32_t word, uint16_t v) {
    const uint32_t a = (word * 2) & (kRamSize - 1);
    ram_[a] = static_cast<uint8_t>(v >> 8);
    ram_[a + 1] = static_cast<uint8_t>(v);
}

int Scsp::active_slots() const {
    int n = 0;
    for (const Slot& s : slots_) n += s.active ? 1 : 0;
    return n;
}

// ---- Slots ----

void Scsp::start_slot(Slot& slot) {
    const Fields f{slot.data};
    slot.active = true;
    slot.back = false;
    slot.nxt = 1u << kAddrShift;
    slot.cur = 0;
    slot.base = f.pcm8b() ? f.sa() : f.sa() & 0xFFFFE;
    slot.eg = EgState::Attack;
    slot.att = f.ar() + key_scale(f) >= 0x20 ? 0 : 0x280; // an instant attack, or from -60 dB
}

// KYONB is left as written: registers read back what was written to them.
void Scsp::stop_slot(Slot& slot, bool keyoff) {
    if (keyoff) slot.eg = EgState::Release;
    else slot.active = false;
}

// One sample of a slot's envelope. Each rate clocks it at its own interval:
// the attack comes to 0 exponentially, decay and release add a fixed amount.
void Scsp::run_eg(Slot& slot) const {
    const Fields f{slot.data};
    const int level = slot.att;
    unsigned base = 0;
    switch (slot.eg) {
    case EgState::Attack: base = f.ar(); break;
    case EgState::Decay1: base = f.d1r(); break;
    case EgState::Decay2: base = f.d2r(); break;
    case EgState::Release: base = f.rr(); break;
    }
    // (a rate of 0 is no change whatever the scale; an attack of 32 and over was instant)
    const unsigned scaled = base + key_scale(f);
    if (base != 0 && !(slot.eg == EgState::Attack && scaled >= 0x20)) {
        const uint32_t sc = sample_count_, changed = (sc ^ (sc - 1)) & (sc ^ 1);
        const unsigned rate = std::min(0x1Fu, scaled);
        const unsigned bit = (0x18 - std::min(0x18u, rate)) >> 1;
        const unsigned odd = rate < 0x18 && (rate & 1) ? 1 : 0;
        if (((changed | (changed >> odd)) >> (bit + odd)) & 1) {
            const int by = slot.eg == EgState::Attack ? ~level : 16;
            const unsigned fast = std::clamp(rate, 0x18u, 0x1Eu);
            const unsigned shift = ((0x20 - fast) >> 1) + (fast & 1 & (sc >> (bit + 1)));
            slot.att = static_cast<uint16_t>(std::clamp(level + (by >> shift), 0, 0x3FF));
        }
    }
    // The next phase, from the level before this step. With LPSLNK the decay starts at the loop start (update_slot).
    if (slot.eg == EgState::Decay1) {
        if (static_cast<unsigned>(level >> 5) == f.dl()) slot.eg = EgState::Decay2;
    } else if (slot.eg == EgState::Attack && level == 0 && !f.lpslnk()) {
        slot.eg = EgState::Decay1;
    }
}

namespace {
// EGHOLD: full volume during the attack.
int eg_level(bool attack, int att, const Fields& f) { return attack && f.eghold() ? 0 : att; }
} // namespace

int32_t Scsp::update_slot(Slot& slot, int pitch, int tremolo, uint16_t noise, int16_t& stack_out) {
    const Fields f{slot.data};
    const Tables& t = tables();
    const uint32_t step = (((0x400u | f.fns()) + static_cast<uint32_t>(pitch)) << (f.oct() ^ 8)) >> (18 - kAddrShift);

    // FM: the mean of two of the sound stack's entries moves the read address, by 2^MDL at the most (MDL 0-4 none),
    // wrapping past 1K (the manual's Table 4.17 and Fig. 4.41, as Supermodel cites them).
    uint32_t fm = 0;
    if (f.mdl() >= 5) {
        int32_t smp = (ring_[(bufptr_ + f.mdxsl()) & 63] + ring_[(bufptr_ + f.mdysl()) & 63]) / 2;
        smp = (smp * 1024) >> (0x19 - static_cast<int>(f.mdl()));
        fm = static_cast<uint32_t>(sign_extend(11, static_cast<uint32_t>(smp)));
    }

    // SBCTL changes the data as it is read, before the interpolation. SSCTL: 0 the waveform, 1 noise, 2 zeros (3 not allowed).
    static constexpr uint16_t kSbctl[4] = {0x0000, 0x7FFF, 0x8000, 0xFFFF};
    const uint16_t flip = kSbctl[f.sbctl()];
    int32_t sample;
    if (f.ssctl() == 0) {
        const auto read = [&](uint32_t pos) {
            uint32_t w;
            if (f.pcm8b()) {
                w = static_cast<uint32_t>(ram_[(slot.base + pos + fm) & (kRamSize - 1)]) << 8;
            } else {
                const uint32_t a = (slot.base + 2 * (pos + fm)) & (kRamSize - 2);
                w = static_cast<uint32_t>(ram_[a] << 8 | ram_[a + 1]);
            }
            return static_cast<int32_t>(static_cast<int16_t>(w ^ flip));
        };
        const auto part = static_cast<int32_t>(slot.cur & ((1u << kAddrShift) - 1));
        sample = (read(slot.cur >> kAddrShift) * ((1 << kAddrShift) - part) + read(slot.nxt >> kAddrShift) * part) >> kAddrShift;
    } else {
        sample = static_cast<int16_t>((f.ssctl() == 1 ? noise : 0) ^ flip);
    }

    if (slot.back) slot.cur -= step;
    else slot.cur += step;
    slot.nxt = slot.cur + (1u << kAddrShift);
    const uint32_t addrs[2] = {slot.cur >> kAddrShift, slot.nxt >> kAddrShift};
    // LPSLNK (the manual's Fig. 4.11): the attack lasts until the loop start.
    if (addrs[0] >= f.lsa() && !slot.back && f.lpslnk() && slot.eg == EgState::Attack) slot.eg = EgState::Decay1;

    uint32_t* const pos[2] = {&slot.cur, &slot.nxt};
    const uint32_t lsa = f.lsa() << kAddrShift, lea = f.lea() << kAddrShift;
    for (int i = 0; i < 2; ++i) {
        uint32_t& p = *pos[i];
        const uint32_t a = addrs[i];
        switch (f.lpctl()) {
        case 0: // no loop
            if (a >= f.lsa() && a >= f.lea()) stop_slot(slot, false);
            break;
        case 1: // normal loop
            if (a >= f.lea()) p = lsa + (p - lea);
            break;
        case 2: // reverse loop
            if (a >= f.lsa() && !slot.back) {
                p = lea - (p - lsa);
                slot.back = true;
            } else if ((a < f.lsa() || (p & 0x80000000u)) && slot.back) {
                p = lea - (lsa - p);
            }
            break;
        case 3: // ping-pong
            if (a >= f.lea()) {
                p = lea - (p - lea);
                slot.back = true;
            } else if ((a < f.lsa() || (p & 0x80000000u)) && slot.back) {
                p = lsa + (lsa - p);
                slot.back = false;
            }
            break;
        }
    }

    if (!f.sdir()) { // (SDIR: without the envelope, the LFO and TL)
        const int att = std::min(0x3FF, eg_level(slot.eg == EgState::Attack, slot.att, f) + tremolo);
        sample = (sample * t.eg[static_cast<std::size_t>(0x3FF - att)]) >> kShift;
    }
    const unsigned enc = (f.sdir() ? 0u : f.tl()) | (7u << 13);
    stack_out = static_cast<int16_t>((sample * t.lpan[enc]) >> (kShift + 1));
    return sample;
}

void Scsp::sample(int32_t& left, int32_t& right, int16_t ext_left, int16_t ext_right) {
    const Tables& t = tables();
    dsp_.exts = {ext_left, ext_right};
    int32_t l = 0, r = 0;
    for (Slot& slot : slots_) {
        const Fields f{slot.data};
        // The envelope, the LFO and the noise run for every slot, playing or not; a slot stops reading its waveform
        // once the envelope is at 0x3C0. The pitch LFO and the noise are taken before they step, the amplitude LFO
        // after (Mednafen's order).
        if (slot.att >= 0x3C0) slot.active = false;
        if (slot.eg != EgState::Release || slot.att != 0x3FF) run_eg(slot); // (released and silent: it stays so)
        const int pitch = pitch_lfo(slot.lfo, f, noise_);
        const auto noise = static_cast<uint16_t>(noise_ << 8);
        if (--slot.lfo_time == 0) { // (LFOF 0-31: 0.17-172 Hz)
            ++slot.lfo;
            slot.lfo_time = static_cast<uint16_t>((((8 - (f.lfof() & 3)) << 7) >> (f.lfof() >> 2)) - 4);
        }
        if (f.lfore()) slot.lfo = 0;
        noise_ = next_noise(noise_);

        int16_t stack = 0; // (a slot not playing puts out 0)
        if (slot.active) {
            const int32_t s = update_slot(slot, pitch, amplitude_lfo(slot.lfo, f, noise_), noise, stack);
            const unsigned tl = f.sdir() ? 0 : f.tl();
            dsp_.mixs[f.isel()] += (s * t.lpan[tl | (f.imxl() << 13)]) >> (kShift - 2);
            const unsigned enc = tl | (f.dipan() << 8) | (f.disdl() << 13);
            l += (s * t.lpan[enc]) >> kShift;
            r += (s * t.rpan[enc]) >> kShift;
        }
        delay_[delay_ptr_] = stack;
        delay_write_[delay_ptr_] = !f.stwinh();
        delay_ptr_ = delay_ptr_ + 1 == kStackDelay ? uint8_t{0} : static_cast<uint8_t>(delay_ptr_ + 1); // (now at the oldest)
        if (delay_write_[delay_ptr_]) ring_[(bufptr_ + 64 - (kStackDelay - 1)) & 63] = delay_[delay_ptr_];
        bufptr_ = static_cast<uint8_t>((bufptr_ + 1) & 63);
    }
    ++sample_count_;
    dsp_step();
    for (std::size_t i = 0; i < 16; ++i) {
        const Fields f{slots_[i].data};
        if (!f.efsdl()) continue;
        const unsigned enc = (f.efpan() << 8) | (f.efsdl() << 13);
        l += (dsp_.efreg[i] * t.lpan[enc]) >> kShift;
        r += (dsp_.efreg[i] * t.rpan[enc]) >> kShift;
    }
    for (std::size_t i = 0; i < 2; ++i) { // external inputs: slot 16/17's effect level, or its direct level when that is 0 (MAME)
        const Fields f{slots_[16 + i].data};
        const unsigned enc = f.efsdl() ? (f.efpan() << 8) | (f.efsdl() << 13) : (f.dipan() << 8) | (f.disdl() << 13);
        l += (dsp_.exts[i] * t.lpan[enc]) >> kShift;
        r += (dsp_.exts[i] * t.rpan[enc]) >> kShift;
    }
    // The mix is 18 bits; a 16-bit DAC takes the top 16. With DAC18B (0x400
    // bit 8, which Spikeout sets) the 18 bits come out unscaled, as in
    // Supermodel: four times the 16-bit level. That is Supermodel's balance
    // against the music board; MAME scales it back to the 16-bit range,
    // which leaves the sound effects 12 dB under the music.
    if (regs_[0] & 0x100) {
        left = std::clamp(l, -131072, 131071);
        right = std::clamp(r, -131072, 131071);
    } else {
        left = clip16(l >> 2);
        right = clip16(r >> 2);
    }
}

// ---- Timers, interrupts, MIDI (master) ----

uint8_t Scsp::decode_sci(int irq) const {
    uint8_t level = 0;
    for (int b = 0; b < 3; ++b)
        if (regs_[0x24 / 2 + b] & (1u << irq)) level = static_cast<uint8_t>(level | (1u << b));
    return level;
}

// The timers count up, each clocked on samples that are a multiple of
// 2^TxCTL, and ask for their interrupt as the count comes to 0xFF; then they
// wrap and go on. A TIMx written is loaded at the timer's next clock, which
// it uses up: the interrupt comes 256 - TIMx clocks after the write
// (Supermodel's, from Mednafen's, tested on hardware).
void Scsp::tick_timers() {
    if (!master_) return;
    regs_[0x20 / 2] |= 0x600; // each sample, and the MIDI output FIFO (nothing is sent) always empty
    const uint32_t sc = sample_count_ - 1; // (the sample just made)
    for (std::size_t t = 0; t < 3; ++t) {
        if (sc & ((1u << ((regs_[0x18 / 2 + t] >> 8) & 7)) - 1)) continue;
        if (timer_load_[t] >= 0) timer_[t] = static_cast<uint8_t>(timer_load_[t]), timer_load_[t] = -1;
        else ++timer_[t];
        if (timer_[t] == 0xFF) regs_[0x20 / 2] |= static_cast<uint16_t>(0x40 << t);
    }
}

// MIDI input is pending while the FIFO holds a byte (MAME), and stops when
// a read empties it. Supermodel dropped the pending bit each time the level
// was worked out, which with one byte at a time let the 68000 take the
// interrupt again and read an empty FIFO.
// The SCSP manual (interrupt control register): a level for each pending
// and enabled source, from SCILV0-2 bit for bit; timers B and C, MIDI out
// and the per-sample interrupt (bits 7-10) all take bit 7's level. Sources:
// 3 MIDI in, 4 DMA end, 5 CPU (written), 6-8 timers A-C, 9 MIDI out empty,
// 10 each sample (0-2 external inputs aren't connected here).
int Scsp::irq_level() {
    if (!master_) return 0;
    if (midi_w_ != midi_r_) regs_[0x20 / 2] |= 8;
    const uint16_t active = regs_[0x20 / 2] & regs_[0x1E / 2] & 0x7FF;
    int level = 0;
    for (int b = 0; b <= 10; ++b)
        if (active & (1u << b)) level = std::max<int>(level, decode_sci(std::min(b, 7)));
    return level;
}

void Scsp::midi_in(uint8_t byte) {
    if (static_cast<uint8_t>(midi_w_ + 1) == midi_r_) { // full
        ++midi_dropped;
        return;
    }
    midi_[midi_w_++] = byte;
}

// ---- Registers ----

void Scsp::update_slot_reg(int s, uint32_t reg) {
    Slot& slot = slots_[static_cast<std::size_t>(s)];
    if ((reg & 0x1E) != 0 || !Fields{slot.data}.keyonex()) return;
    for (Slot& s2 : slots_) {
        if (!Fields{s2.data}.keyonb()) stop_slot(s2, true);
        else if (s2.eg == EgState::Release) start_slot(s2);
    }
    slot.data[0] &= static_cast<uint16_t>(~0x1000);
}

void Scsp::update_reg(uint32_t reg) {
    switch (reg & 0x3E) {
    case 0x00:
    case 0x02:
        dsp_.rbl = (8u * 1024) << ((regs_[1] >> 7) & 3); // 8 / 16 / 32 / 64 kwords
        dsp_.rbp = regs_[1] & 0x7F;
        break;
    case 0x08: regs_[4] &= 0xF800; break;
    case 0x18: timer_load_[0] = regs_[0x18 / 2] & 0xFF; break;
    case 0x1A: timer_load_[1] = regs_[0x1A / 2] & 0xFF; break;
    case 0x1C: timer_load_[2] = regs_[0x1C / 2] & 0xFF; break;
    case 0x22: // SCIRE: clear pending interrupts
        if (master_) regs_[0x20 / 2] &= static_cast<uint16_t>(~regs_[0x22 / 2]);
        break;
    case 0x2A: mcieb_ = regs_[0x2A / 2]; break;
    case 0x2E: mcipd_ &= static_cast<uint16_t>(~regs_[0x2E / 2]); break;
    default: break;
    }
}

// Registers whose read value is made at read time. `low` is false when only
// the high byte of the word is read.
void Scsp::update_reg_read(uint32_t reg) {
    const bool low = (reg & 1) != 0 || (reg & 0x80) != 0; // bit 7 marks a word read
    reg &= 0x3E;
    switch (reg) {
    case 0x04: { // MIDI input: the oldest byte, and the FIFO's flags as it was
        // The flags describe the FIFO before the read, so MIEMPTY says
        // whether the byte read is real (MAME); reading the low byte then
        // takes it.
        uint16_t flags = 0x0800; // MIDI output always empty
        if (midi_r_ == midi_w_) flags |= 0x0100;                        // MIEMPTY
        if (static_cast<uint8_t>(midi_w_ + 1) == midi_r_) flags |= 0x0200; // MIFULL
        uint8_t byte = static_cast<uint8_t>(regs_[2]);
        if (master_) byte = midi_[midi_r_];
        if (low && master_ && midi_r_ != midi_w_) {
            ++midi_r_;
            if (midi_r_ == midi_w_) regs_[0x20 / 2] &= static_cast<uint16_t>(~8); // emptied: no longer pending
        }
        regs_[2] = static_cast<uint16_t>(flags | byte);
        break;
    }
    case 0x08: { // monitor: the slot MSLC selects
        const Slot& slot = slots_[(regs_[4] >> 11) & 0x1F];
        const unsigned ca = (slot.cur >> (kAddrShift + 12)) & 0xF;
        const unsigned sgc = static_cast<unsigned>(slot.eg) & 3;
        const unsigned eg = static_cast<unsigned>(eg_level(slot.eg == EgState::Attack, slot.att, Fields{slot.data}) >> 5) & 0x1F;
        regs_[4] = static_cast<uint16_t>((regs_[4] & 0xF800) | ca << 7 | sgc << 5 | eg);
        break;
    }
    case 0x2A: regs_[0x2A / 2] = mcieb_; break;
    case 0x2C: regs_[0x2C / 2] = mcipd_; break;
    default: break;
    }
}

uint16_t Scsp::read16(uint32_t addr) {
    addr &= 0xFFE;
    if (addr < 0x400) return slots_[addr / 0x20].data[(addr & 0x1F) / 2];
    if (addr < 0x430) {
        update_reg_read((addr & 0x3F) | 0x80);
        return regs_[(addr & 0x3F) / 2];
    }
    if (addr < 0x600) return 0;
    if (addr < 0x680) return static_cast<uint16_t>(ring_[(addr - 0x600) / 2]);
    if (addr < 0x700) return 0;
    if (addr < 0x780) return static_cast<uint16_t>(dsp_.coef[(addr - 0x700) / 2]);
    if (addr < 0x7C0) return dsp_.madrs[(addr - 0x780) / 2];
    if (addr < 0x800) return 0;
    if (addr < 0xC00) return dsp_.mpro[(addr - 0x800) / 2];
    const auto half = [&](int32_t v) { return static_cast<uint16_t>((addr & 2) ? v & 0xFFFF : v >> 16); };
    if (addr < 0xE00) return half(dsp_.temp[(addr >> 2) & 0x7F]);
    if (addr < 0xE80) return half(dsp_.mems[(addr >> 2) & 0x1F]);
    if (addr < 0xEC0) return half(dsp_.mixs[(addr >> 2) & 0xF]);
    if (addr < 0xEE0) return static_cast<uint16_t>(dsp_.efreg[(addr - 0xEC0) / 2]);
    if (addr < 0xEE4) return static_cast<uint16_t>(dsp_.exts[(addr - 0xEE0) / 2]);
    return 0;
}

uint8_t Scsp::read8(uint32_t addr) {
    addr &= 0xFFF;
    uint16_t word;
    if (addr >= 0x400 && addr < 0x430) {
        update_reg_read(addr & 0x3F);
        word = regs_[(addr & 0x3E) / 2];
    } else {
        word = read16(addr);
    }
    return static_cast<uint8_t>((addr & 1) ? word : word >> 8);
}

void Scsp::write16(uint32_t addr, uint16_t v) {
    addr &= 0xFFE;
    if (addr < 0x400) {
        slots_[addr / 0x20].data[(addr & 0x1F) / 2] = v;
        update_slot_reg(static_cast<int>(addr / 0x20), addr & 0x1F);
    } else if (addr < 0x430) {
        if ((addr & 0x3E) == 0x20) { // SCIPD: read-only but for bit 5; writing 1 there interrupts the CPU
            regs_[0x20 / 2] = static_cast<uint16_t>(regs_[0x20 / 2] | (v & 0x20));
            return;
        }
        regs_[(addr & 0x3F) / 2] = v;
        update_reg(addr & 0x3F);
    } else if (addr >= 0x600 && addr < 0x680) {
        ring_[(addr - 0x600) / 2] = static_cast<int16_t>(v);
    } else if (addr >= 0x700 && addr < 0xC00) {
        if (addr < 0x780) dsp_.coef[(addr - 0x700) / 2] = static_cast<int16_t>(v);
        else if (addr < 0x7C0) dsp_.madrs[(addr - 0x780) / 2] = v;
        // 0x7C0-0x7FF: nothing there (a MADRS mirror made hits sound twice: docs/fidelity.md)
        else if (addr >= 0x800) dsp_.mpro[(addr - 0x800) / 2] = v, dsp_.steps_made = false;
        if (addr == 0xBF0) dsp_start();
    }
}

void Scsp::write8(uint32_t addr, uint8_t v) {
    addr &= 0xFFF;
    if (addr >= 0x400 && addr < 0x430) { // don't read back registers made at read time
        uint16_t& w = regs_[(addr & 0x3E) / 2];
        if ((addr & 0x3E) == 0x20) { // SCIPD: only bit 5 (a CPU interrupt) can be set
            if (addr & 1) w = static_cast<uint16_t>(w | (v & 0x20));
            return;
        }
        w = (addr & 1) ? static_cast<uint16_t>((w & 0xFF00) | v) : static_cast<uint16_t>((w & 0x00FF) | v << 8);
        if ((addr & 1) == 0 && addr >= 0x418 && addr < 0x41E) return; // (a timer's prescaler: its count isn't loaded)
        update_reg(addr & 0x3F);
        return;
    }
    uint16_t w = read16(addr);
    w = (addr & 1) ? static_cast<uint16_t>((w & 0xFF00) | v) : static_cast<uint16_t>((w & 0x00FF) | v << 8);
    write16(addr, w);
}

// ---- DSP ----

void Scsp::dsp_start() {
    dsp_.stopped = false;
    int i = 127;
    for (; i >= 0; --i) {
        const std::size_t s = static_cast<std::size_t>(i) * 4;
        if (dsp_.mpro[s] || dsp_.mpro[s + 1] || dsp_.mpro[s + 2] || dsp_.mpro[s + 3]) break;
    }
    dsp_.last_step = i + 1;
}

// One sample of the DSP's program. The steps' timing is Supermodel's
// (b1f2c16), from Mednafen's (tested on hardware) and Neill Corlett's notes:
// an MRD or MWT only starts a memory access, done during the next step; IWT
// takes the last word read into MEMS after the step's input was read; ACC,
// FRC, Y, ADRS and INPUTS keep their values between samples (worked on in
// locals: kept in the object, they cost a third more time).
void Scsp::dsp_step() {
    Dsp& d = dsp_;
    if (d.stopped) {
        d.mixs.fill(0);
        return;
    }
    if (!d.steps_made) { // (the program's fields, once it is written)
        for (std::size_t step = 0; step < d.steps.size(); ++step) {
            const uint16_t* ip = &d.mpro[step * 4];
            auto f = [](uint32_t word, int at, uint32_t mask) { return static_cast<uint8_t>((word >> at) & mask); };
            d.steps[step] = {f(ip[0], 8, 0x7F), f(ip[0], 7, 1),  f(ip[0], 0, 0x7F),  f(ip[1], 15, 1), f(ip[1], 13, 3),
                             f(ip[1], 6, 0x3F), f(ip[1], 5, 1),  f(ip[1], 0, 0x1F),  f(ip[2], 15, 1), f(ip[2], 14, 1),
                             f(ip[2], 13, 1),   f(ip[2], 12, 1), f(ip[2], 8, 0xF),   f(ip[2], 7, 1),  f(ip[2], 6, 1),
                             f(ip[2], 4, 3),    f(ip[2], 3, 1),  f(ip[2], 2, 1),     f(ip[2], 1, 1),  f(ip[2], 0, 1),
                             f(ip[3], 8, 1),    f(ip[3], 9, 0x3F), f(ip[3], 2, 0x1F), f(ip[3], 1, 1),  f(ip[3], 0, 1)};
        }
        d.steps_made = true;
    }
    const uint32_t ring = d.rbp << 12, dec = d.dec, ring_mask = d.rbl - 1;
    int32_t acc = d.acc, inputs = d.inputs, frc_reg = d.frc_reg, y_reg = d.y_reg, memval = d.memval;
    uint32_t adrs_reg = d.adrs_reg, rw_addr = d.rw_addr;
    uint16_t write_val = d.write_val;
    uint8_t read_pending = d.read_pending;
    bool write_pending = d.write_pending;
    // The memory access the last step started, through the chip's one port: a read goes before a write. What it read is
    // there for an IWT 2 or 3 steps after its MRD.
    const auto memory = [&] {
        if (read_pending) {
            const uint16_t w = ram_word(rw_addr);
            memval = read_pending == 2 ? static_cast<int16_t>(w) * 256 : unpack(w);
            read_pending = 0;
        } else if (write_pending) {
            set_ram_word(rw_addr, write_val);
            write_pending = false;
        }
    };
    for (int step = 0; step < d.last_step; ++step) {
        const Dsp::Step& o = d.steps[static_cast<std::size_t>(step)];
        // The input: MEMS, MIXS (20 bits) or EXTS (16); any other keeps the last.
        if (o.ira <= 0x1F) inputs = sign_extend(24, static_cast<uint32_t>(d.mems[o.ira]));
        else if (o.ira <= 0x2F) inputs = sign_extend(20, static_cast<uint32_t>(d.mixs[o.ira - 0x20u])) * 16;
        else if (o.ira <= 0x31) inputs = d.exts[o.ira - 0x30u] * 256;

        // Y, from the registers as they were before this step.
        int32_t y;
        if (o.ysel == 0) y = frc_reg;
        else if (o.ysel == 1) y = d.coef[o.coef] >> 3; // COEF is 13 bits
        else if (o.ysel == 2) y = (y_reg >> 11) & 0x1FFF;
        else y = (y_reg >> 4) & 0x0FFF;
        y = sign_extend(13, static_cast<uint32_t>(y));
        if (o.yrl) y_reg = inputs & 0xFFFFFF;

        // The shifter: the last step's ACC, x1 or x2, to 24 bits, held at the limits (0, 1) or wrapped.
        int32_t shifted = o.shift == 1 || o.shift == 2 ? acc * 2 : acc;
        if (o.shift < 2) shifted = std::clamp(shifted, -0x800000, 0x7FFFFF);
        else shifted = sign_extend(24, static_cast<uint32_t>(shifted));
        if (o.frcl) frc_reg = o.shift == 3 ? shifted & 0x0FFF : (shifted >> 11) & 0x1FFF;

        const int32_t temp = sign_extend(24, static_cast<uint32_t>(d.temp[(o.tra + dec) & 0x7F]));
        const int32_t x = o.xsel ? inputs : temp;
        int32_t b = o.zero ? 0 : o.bsel ? acc : temp;
        if (o.negb) b = -b;
        acc = sign_extend(26, static_cast<uint32_t>(static_cast<int32_t>((static_cast<int64_t>(x) * y) >> 12) + b));

        if (o.ewt) d.efreg[o.ewa] = static_cast<int16_t>(shifted >> 8);
        if (o.twt) d.temp[(o.twa + dec) & 0x7F] = shifted;
        if (o.iwt) d.mems[o.iwa] = memval; // (this step's input was read before it)

        // The last step's memory access, then this one's started. The address is worked out on every step: a write
        // left waiting behind a read goes to the next step's.
        memory();
        uint32_t addr = d.madrs[o.masa] + o.nxadr;
        if (o.adreb) addr += static_cast<uint32_t>(sign_extend(12, adrs_reg));
        if (o.table) addr &= 0xFFFF;
        else addr = (addr + dec) & ring_mask;
        rw_addr = addr + ring;
        if (o.mrd) read_pending = o.nofl ? 2 : 1;
        if (o.mwt) {
            write_pending = true;
            write_val = o.nofl ? static_cast<uint16_t>(shifted >> 8) : pack(shifted);
        }
        if (o.adrl) adrs_reg = static_cast<uint32_t>(o.shift == 3 ? shifted >> 12 : inputs >> 16) & 0xFFF;
    }
    // The steps past the program are empty ones, which the chip still runs: the memory accesses left are done (the
    // write at MADRS[0] + DEC), the input is MEMS[0] and ACC is TEMP[DEC] * FRC + TEMP[DEC].
    for (int step = d.last_step; step < 128 && step < d.last_step + 2; ++step) {
        memory();
        rw_addr = ((d.madrs[0] + dec) & ring_mask) + ring;
        inputs = sign_extend(24, static_cast<uint32_t>(d.mems[0]));
        const int32_t temp = sign_extend(24, static_cast<uint32_t>(d.temp[dec & 0x7F]));
        const int32_t y = sign_extend(13, static_cast<uint32_t>(frc_reg));
        acc = sign_extend(26, static_cast<uint32_t>(static_cast<int32_t>((static_cast<int64_t>(temp) * y) >> 12) + temp));
    }
    d.acc = acc, d.inputs = inputs, d.frc_reg = frc_reg, d.y_reg = y_reg, d.adrs_reg = adrs_reg;
    d.memval = memval, d.rw_addr = rw_addr, d.write_val = write_val, d.read_pending = read_pending, d.write_pending = write_pending;
    --d.dec;
    d.mixs.fill(0);
}

// The chip's RAM is the sound board's to save.
void Scsp::state(State& s) {
    if (s.tagged(master_ ? "scsp1" : "scsp2")) {
        old_state(s);
        check_loaded();
        return;
    }
    s.tag(master_ ? "scsp1 v2" : "scsp2 v2");
    s.io(regs_);
    for (Slot& slot : slots_) {
        s.io(slot.data), s.io(slot.active), s.io(slot.base), s.io(slot.cur), s.io(slot.nxt), s.io(slot.back);
        s.io(slot.eg), s.io(slot.att), s.io(slot.lfo), s.io(slot.lfo_time);
    }
    Dsp& d = dsp_;
    s.io(d.rbp), s.io(d.rbl), s.io(d.coef), s.io(d.madrs), s.io(d.mpro), s.io(d.temp), s.io(d.mems), s.io(d.dec);
    s.io(d.mixs), s.io(d.exts), s.io(d.efreg), s.io(d.stopped), s.io(d.last_step);
    s.io(d.acc), s.io(d.inputs), s.io(d.frc_reg), s.io(d.y_reg), s.io(d.adrs_reg);
    s.io(d.memval), s.io(d.rw_addr), s.io(d.write_val), s.io(d.read_pending), s.io(d.write_pending);
    if (s.loading()) d.steps_made = false;
    s.io(ring_), s.io(bufptr_), s.io(delay_), s.io(delay_write_), s.io(delay_ptr_), s.io(noise_), s.io(sample_count_);
    s.io(timer_), s.io(timer_load_), s.io(mcieb_), s.io(mcipd_);
    s.io(midi_), s.io(midi_w_), s.io(midi_r_);
    if (s.loading()) check_loaded();
}

// A state in the layout before (tools' kStateFormat 6 and older), loaded: the sounds playing go on from where they
// were, their envelopes at the same level; the LFOs and the DSP's registers start anew.
void Scsp::old_state(State& s) {
    s.io(regs_);
    for (Slot& slot : slots_) {
        uint32_t step = 0;
        int volume = 0;
        std::array<int, 5> rates{};
        std::array<bool, 2> flags{};
        s.io(slot.data), s.io(slot.active), s.io(slot.base), s.io(slot.cur), s.io(slot.nxt), s.io(step);
        s.io(slot.back), s.io(volume), s.io(slot.eg), s.io(rates), s.io(flags);
        for (int lfo = 0; lfo < 2; ++lfo) {
            uint16_t phase = 0;
            s.io(phase), s.io(step);
        }
        std::array<int32_t, 4> rows{};
        s.io(rows);
        slot.cur <<= 2, slot.nxt <<= 2; // (12 bits of fraction then)
        slot.att = static_cast<uint16_t>(0x3FF - std::clamp(volume >> 16, 0, 0x3FF));
        slot.lfo = 0, slot.lfo_time = 1;
    }
    std::array<int, 3> timers{}; // (8 bits of fraction)
    dsp_ = Dsp{};
    Dsp& d = dsp_;
    s.io(d.rbp), s.io(d.rbl), s.io(d.coef), s.io(d.madrs), s.io(d.mpro), s.io(d.temp), s.io(d.mems), s.io(d.dec);
    s.io(d.mixs), s.io(d.exts), s.io(d.efreg), s.io(d.stopped), s.io(d.last_step);
    s.io(ring_), s.io(bufptr_), s.io(noise_), s.io(timers), s.io(mcieb_), s.io(mcipd_);
    s.io(midi_), s.io(midi_w_), s.io(midi_r_);
    for (std::size_t t = 0; t < 3; ++t) timer_[t] = static_cast<uint8_t>(timers[t] >> 8), timer_load_[t] = -1;
    delay_ = {}, delay_write_ = {}, delay_ptr_ = 0;
    noise_ = 1, sample_count_ = 0;
}

// What indexes a table: the envelopes' levels, the DSP's last step and the ring buffers' positions.
void Scsp::check_loaded() const {
    for (const Slot& slot : slots_)
        if (slot.att > 0x3FF || slot.eg > EgState::Release) throw std::runtime_error("save state: an SCSP envelope out of range");
    if (dsp_.last_step < 0 || dsp_.last_step > static_cast<int>(dsp_.steps.size()))
        throw std::runtime_error("save state: the SCSP DSP's last step out of range");
    if (bufptr_ >= ring_.size() || delay_ptr_ >= kStackDelay)
        throw std::runtime_error("save state: the SCSP ring buffer's position out of range");
}

} // namespace m3
