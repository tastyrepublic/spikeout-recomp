# Team voice

Players of a network game or an arcade link room talk to each other: push-to-talk, the voices mixed into the game's
own sound, nothing through any server but the room's own path. The idea and much of the sound side come from the DIY
Game Lab fork's room voice (github.com/diygamelab-ai/diygamelab-spikeout-recomp, GPL-3.0); its account, its sign-in
and its own relay are left out (the owner's choice, 2026-12-15).

## For players

- **Sound > Voice chat** (on by default): the others are heard; nothing is sent until Push-to-talk is pressed, and the
  microphone is opened only then (the first press), so nobody is asked for it who never talks.
- **Controls > Push-to-talk**: T on the keyboard, the right stick pressed on a pad (any player's). **Sound > Voice
  mode**: Hold (talk while held) or Toggle (each press turns the microphone on or off). Not while the menu is open.
- **Sound > Voice volume** (0-200%), **Sound > Echo cancellation** (on: the game's sound and the voices taken out of
  the microphone; off is fine with headphones).
- The seat list: a microphone after each name, as tall as the name's capitals (the owner's choices): green talking,
  white on and silent, grey and crossed off; none, a build or seat without voice. Our own row: a green TALKING badge.

## How it works

- `src/voice/voice_engine.*` (no window, device or network): the encoder (Opus 1.5.2, 48 kHz mono, 20 ms frames,
  24 kbit/s, VOIP; in-band error correction on, planned for 10% loss; DTX), sending only speech with 100 ms before it
  and 300 ms after it; the receiver (each seat's packets back in order, 40 ms waited before a voice starts, a lost
  packet rebuilt from the next one's error correction or concealed, a long gap skipped, all seats mixed with the fork's
  soft limiter); the echo canceller (SpeexDSP 1.2.1: its echo canceller, 250 ms of echo path, and its preprocessor's
  leftover-echo and noise suppression).
- `src/net/voice_link.*`: what goes in the datagrams. A hello each second (and at once when it changes): voice on or
  off and this machine's X25519 public key, a fresh pair each room. Voice frames: one Opus packet each, locked for the
  one seat it goes to (XChaCha20-Poly1305, Monocypher; the key from both public keys, the room's id and the shared
  secret), numbered (losses, order, replays: a window of 64).
- The rooms carry them as their own datagram kind, to one seat, never on the reliable channel and never waited for:
  network play's `Session::send_voice` / `take_voice` (kVoice, protocol 20), arcade link's `DirectRoom::send_voice` /
  `take_voice` (kVoice, direct protocol 2). Never to or from a spectator.
- `tools/voice_chat.hpp` (the window): the microphone (SDL), the room hookup each frame drawn, and `VoiceTap`: the
  voices mixed into the game's own output on its audio thread (one output, as the cabinet's speakers; the front pair
  with four channels), and that output's sound given back to the echo canceller, so it cancels exactly what was played.

Network effect: a new datagram kind in both rooms, so the protocols went up (network play 19 -> 20, arcade link 1 -> 2):
older builds can't join newer rooms. Voice never touches the game's inputs, states or link, and its datagrams are small
(about 2-3 KB a second for each player talking, nothing in silence).

## Measured (tools/voice_quality.cpp)

`voice_quality loss VOICE.wav OUTDIR` and `voice_quality echo VOICE.wav GAME.wav OUTDIR`: numbers and WAV files to
listen to. The score is the mean log-spectral distance against the original over the speech frames (dB, lower is
closer): a rough measure, for comparing the cases, not a listening score.

2026-12-15, a synthesized voice (Windows' speech, 26 s), losses at random (5, 10, 15%) and in runs (5b, 10b):

| case | bytes/s | 0% | 5% | 10% | 15% | 5% runs | 10% runs |
|---|---|---|---|---|---|---|---|
| correction off, 24k | 2373 | 7.88 | 8.05 | 8.35 | 8.48 | 8.17 | 9.64 |
| correction on, 24k | 2187 | 7.96 | 8.01 | 8.15 | 8.22 | 8.08 | 9.06 |
| correction on, 28k | 2697 | 7.96 | 8.01 | 8.16 | 8.22 | 8.06 | 9.03 |
| correction on, 32k | 3105 | 7.85 | 7.90 | 8.04 | 8.11 | 7.97 | 8.95 |

At 24 kbit/s the correction costs a little with no loss (7.88 -> 7.96) and gains from 5% loss on, most in runs of
losses (9.64 -> 9.06). 32 kbit/s with the correction is the best everywhere, for 30% more bytes (still about 3 KB a
second). Default for now: on at 24k; the owner listens to the WAVs and chooses.

The echo canceller (`voice_quality echo`, 2026-12-15): the same voice, the game's attract sound played back into the
microphone 40 ms later, softened and at 40%. The echo alone: 18.1 dB taken out after 3 s of learning (SpeexDSP's echo
canceller 13 dB, its preprocessor the rest). Also tried: 16 kHz (19.5 dB, but only half the voice's band), 10 and 5 ms
frames (under 1 dB more), a shorter echo path (100 ms: a little more taken out, rooms with longer echoes left with
it). The reference is our own queue: SpeexDSP's buffered calls hold it a frame back (an echo heard sooner was never
cancelled: a first measure took only 2 dB out) and drop frames when two come between captures. Over speech the
preprocessor also softens the voice a little (the score 5.1 -> 8.5 dB): to be judged by ear, and against WebRTC's
canceller later.

## Tests

- Unit: `tests/test_voice_link.cpp` (locking, replays, seats, keys), `tests/test_voice_engine.cpp` (push-to-talk,
  a lost packet rebuilt from the next one's correction, packets out of order, the echo canceller).
- `tools/voice-window-test.ps1 -Voice VOICE.wav`: two windows talk with a recording in place of the microphone
  (SPIKEOUT_TEST_VOICE_IN) and write what they heard (SPIKEOUT_TEST_VOICE_OUT), in network play (an internet room
  joined by its code) and in an arcade link LAN room. 2026-12-15: both pass, each window hearing speech 57-58% of the
  time against the recording's 59% (ratio 0.96-0.98).
- gamerun has no voice (it plays no sound to talk over): the voice datagrams that come to it are kept (64 at most) and
  never read. Nothing of the game's sync passes through voice.

## Internet cases (2026-12-15, tools/internet-tests.sh, UK South + Central India + this PC)

11 of 12 pass, 0 hash checks differed on every machine in every case (two, relay, three, four, vanish, spectator,
spectators, oneboard, oneboard-rb, mixed, mixed-host1). stall failed only on its gap limit (the host held 566 ms):
the known rollback re-run listed for after 0.2.0, not voice (gamerun has none; only the protocol number changed for
it). Local: onepc-net-tests all the same; onepc-tests 14/14 the same (with build/onepc/cam3.rec the newer copy every
other worktree has: the old October one made slave-tasks, -shadow, -handback and -apart differ, on main too).
