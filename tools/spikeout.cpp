// spikeout: the recompiled game in a window (SDL3).
//
//   spikeout <rom_dir> [--scale N] [--netboard sim] [--frames N] [--mute] [--quads]
//                     [--midi-burst] [--dma-instant] [--sound-volume N] [--music-volume N]
//                     [--boards N] [--no-gpu] [--soft-3d] [--render-scale N] [--fifo]
//                     [--sleep-pacing]
//
// The game runs on its own thread, paced to the Model 3's 57.524 Hz (waiting
// busy between frames; --sleep-pacing sleeps, saving power but letting the
// CPU slow down, which made some frames late); the
// window shows the tile generator's 2D layers and the Real3D's picture. The
// sound and music boards play through the default audio device (--mute: not
// at all).
//
// Esc (or a pad's Guide, its touchpad, or Back + Start) opens the menu, which
// pauses the game: Display (render scale, antialiasing, quads, the 3D
// renderer, fullscreen), Sound (the effects' and the music's volumes),
// Controls (player 1's keys or pad buttons), Game (reset, the arcade's test
// menu, a service credit) and Quit. Its choices are kept in settings.ini
// (tools/settings.hpp), written when the menu closes; options on the command
// line win over them for that run. Without a GPU (--no-gpu) there is no menu
// and Esc quits.
//
// Keys (as set in Controls):  player 1: 5 coin, 1 start, arrows, Z beat,
// X charge, C jump, V shift;  player 2: 6 coin, 2 start, I J K L, A beat,
// S charge, D jump, F shift. F2 test, F1 service, Tab (held) as fast as it
// goes, F12 a screenshot (spikeout-<frame>.png).
// Pads (as set in Controls; player 1 the one chosen there, else the first,
// player 2 the next): d-pad or left stick, A beat, X charge, B jump, Y shift,
// Start, Back coin. (The menu shows player 1's controls only; player 2's
// stay in settings.ini, for --boards 2.)
//
// --boards N (2-4) runs N cabinets linked in a ring, as in an arcade: each
// is a complete board with its own player, the window split between them
// (side by side, or 2 x 2). Board 0 is set up as the master and the others
// as slaves (tools::kLinkSettingAddr). They take turns on their threads
// every few display lines (gamerun --boards). Player 1's keys drive board 0
// (F5-F8 move them to board 1-4); player 2's drive board 1. Only board 0's
// sound plays. A testing aid: linked play is meant to be one cabinet per
// computer.
//
// The window draws through the GPU (Vulkan, Direct3D 12, Metal); without one
// it says so and quits (the owner's choice); --no-gpu draws through SDL's 2D
// renderer (developers: no menu then). On the GPU the
// 3D is drawn there too (gpu::Real3dGpu), one board only; --soft-3d (or the
// menu) keeps it in software. The render scale draws the 3D N times as large
// each way (Auto: as large as the window shows it), antialiasing that again
// and averages it down (the 2D layers stay 496x384). Each frame is shown as
// it finishes, its 3D drawn once, presented in mailbox mode where the GPU
// has it (no tearing; --fifo: plain vsync, which on some Windows setups
// shows only every second or third refresh; gpu::Device::open).
//
// --record FILE records the run from power-on (tools::Recording: the
// inputs each frame, and main RAM's hash now and then), to play again with
// gamerun --replay FILE; a restart starts FILE-2 and so on.
//
// Save states (one board): F9 saves the game as it is at the end of the
// frame (spikeout-<frame>.state, the same as gamerun --save-state writes,
// so gamerun --load-state runs on from it exactly); F10 starts again from
// the last one saved (after a restart, the newest in the saves folder: issue
// 27); --load-state FILE starts from FILE. In a network game
// F9 saves every cabinet together (spikeout-net-<frame>.state, as gamerun
// --save-state writes linked boards: gamerun --boards N --parallel
// --load-state FILE runs on from it); F10 doesn't load those.
//
// Smooth motion (the menu, or --smooth; the GPU 3D only): a picture each
// refresh of the display (whatever its rate, timed as the game's frames
// are), its 3D placed between the last two frames (m3::interpolate_camera:
// the game's camera blended, docs/smooth-motion.md; SPIKEOUT_SMOOTH_GUESS=1
// the models matched between frames, m3::interpolate) by an
// even display clock a frame behind the game's, pulled a tenth of the way to
// it each picture (after vf3-recomp's: the pictures drawn when a pass
// happened to run would show the motion unevenly). The 2D is the newest
// frame's.
//
// --frames N quits after N frames and writes the last one to
// spikeout-<N>.png (for testing). --quads draws quads whole, as Supermodel's
// "quad rendering" option. --fog-over-nothing draws scroll fog in frames
// with no 3D too, as Supermodel (the ranking after the staff credits:
// orange). --midi-burst sends the sound board its bytes with
// Supermodel's timing instead of the serial chip's; --dma-instant finishes
// Real3D DMA copies at once (Supermodel, MAME). --sound-volume and
// --music-volume set the sound effects (the two SCSPs) and the music board
// apart, in percent (0-200, default 100).
//
// Built only when CMake's SPIKEOUT_ROM_DIR is set (it links the recompiled
// game).
#include "games/games.hpp"
#include "games/spikeofe_camera.hpp"
#include "games/spikeofe_hooks.hpp"
#include "games/spikeofe_models.hpp"
#include "recomp/context.hpp"
#include "recomp/frame_timing.hpp"
#include "runtime/bus.hpp"
#include "runtime/commboard.hpp"
#include "runtime/rom.hpp"
#include "runtime/real3d_render.hpp"
#include "runtime/tilegen.hpp"
#include "runtime/widescreen.hpp"
#include "runtime/real3d_interp.hpp"
#include "game_setup.hpp"
#include "game_thread.hpp"
#include "game_history.hpp" // (a network game's timeline and changes, for the reports)
#include "recording.hpp"
#include "png_write.hpp"
#include "arcade_settings.hpp"
#include "net_frame.hpp"
#include "netplay.hpp"
#include "relay_keeper.hpp" // (a relay asked for again while there is none: issue 52)
#include "room_rejoin.hpp" // (back to the room after losing everyone in it at once: issue 52)
#include "direct_link.hpp"
#include "net/compress.hpp"
#include "net/install.hpp"
#include "net/update.hpp"
#include "one_board.hpp"
#include "rollback.hpp"
#include "delay_tuner.hpp"
#include "frame_skip.hpp"
#include "bot_presses.hpp" // (tests: SPIKEOUT_TEST_BOT)
#include "speed_report.hpp"
#include "settings.hpp"
#include "voice_chat.hpp"    // (team voice: docs/voice.md)
#include "player_report.hpp" // (spikeout.log, crash reports, Report a problem)
#include "pad_layouts.hpp"   // (layouts for pads and sticks SDL has none for: the community database, a generic one)
#include "net_record.hpp"    // (a network game recorded: its state and every seat's inputs, gamerun --net-replay)
#include "pc_condition.hpp"   // (how busy this PC is, for the reports)
#include "solo_report.hpp"    // (how fast the game runs played alone, for the reports)
#include "problem_report.hpp" // (problems noticed in network play: a locked bundle each, a hang watchdog)
#include "ui/assets.hpp" // (the app's icon)
#ifdef SPIKEOUT_JIT
#include "jit/jit.hpp" // (spikeout-jit: the game translated from the ROM set at the first start, LLVM)
#endif
#ifdef SPIKEOUT_INTERP
#include "interp/interp.hpp" // (spikeout-interp, the iPad's: the game run from the ROM set by the interpreter, no JIT)
#endif
#include "touch_controls.hpp" // (a touch screen's buttons: the iPad's)
#include "external_screen.hpp" // (the game on a monitor connected to the iPad)
#ifdef SPIKEOUT_IOS
#include "ios_files.hpp" // (the Files app's picker for the ROM set)
#endif
#ifdef SPIKEOUT_GPU
#include "gpu/present.hpp"
#include "gpu/real3d_gpu.hpp"
#include "ui/menu.hpp"
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // (the console: main)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <cerrno>
#include <filesystem>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <set>
#include <thread>
#include <vector>

namespace {

constexpr int kWidth = m3::TilegenRenderer::kWidth, kHeight = m3::TilegenRenderer::kHeight;
constexpr std::size_t kMaxBoards = 4;
#ifdef SPIKEOUT_IOS
constexpr bool kTouchDevice = true; // (a touch screen first: the menu's button always drawn)
// (iOS: always the whole screen, and an app never quits itself (the system closes it): no Fullscreen, no Quit)
constexpr bool kWholeScreenOnly = true;
#else
constexpr bool kTouchDevice = false;
constexpr bool kWholeScreenOnly = false;
#endif
// The iPad: linked games by Arcade link only for now, its own cabinet and no other (the owner, 2026-12-21: network play,
// every cabinet on every machine, was reported not to hold full speed there, an M4 too; the interpreter runs them all).
// The menu offers neither Join nor Host a game, nor watching; the rest of network play is as it was, to be put back.
// SPIKEOUT_TEST_ARCADE_ONLY=1: the same on a computer, to see it.
bool arcade_link_only() {
#ifdef SPIKEOUT_IOS
    return true;
#else
    static const bool test = std::getenv("SPIKEOUT_TEST_ARCADE_ONLY") != nullptr;
    return test;
#endif
}
constexpr uint32_t kTurnLines = 8; // display lines a linked board runs before passing the turn on

// The calling thread's name, for debuggers, crash dumps and per-thread measurements (Windows 10 1607 and later:
// looked up at run time; elsewhere nothing).
void name_this_thread([[maybe_unused]] const wchar_t* name) {
#ifdef _WIN32
    using Set = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static const Set set = [] {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        return k ? reinterpret_cast<Set>(reinterpret_cast<void*>(GetProcAddress(k, "SetThreadDescription"))) : nullptr;
    }();
    if (set) set(GetCurrentThread(), name);
#endif
}

// Smooth motion's matching (m3::CameraBlend::prepare: which model in one frame is which in the next) on a thread of
// its own, so no picture holds it (~1.7 ms in a fight: at 240 a second, a picture has 4.2). The window hands each new
// frame's 3D scene over (`submit`, a copy, as it kept one before); the thread keeps the frame before, matches the pair
// and publishes both frames with their match (a Pair: the match points into its own two scenes). A picture takes the
// newest published (`take`) and blends from it only if it's for the frames on screen; until then the newer frame is
// drawn as it is. The window never waits for it.
class SmoothMatcher {
public:
    struct Pair {
        m3::Real3dScene a, b;
        m3::CameraBlend blend;
        bool on = false;                       // blends (false: a cut, or no frame before)
        uint64_t before = ~0ull, number = ~0ull, version = ~0ull; // the frames' numbers and the newer's version
        double seconds = 0;                    // the matching's time
    };
    SmoothMatcher() : thread_([this] { run(); }) {}
    ~SmoothMatcher() {
        {
            std::lock_guard guard(lock_);
            quit_ = true;
        }
        wake_.notify_one();
        thread_.join();
    }
    SmoothMatcher(const SmoothMatcher&) = delete;
    SmoothMatcher& operator=(const SmoothMatcher&) = delete;
    // A new frame (`models`: models matched too, not only the camera). A frame not yet taken is replaced: only the
    // newest is matched.
    void submit(const m3::Real3dScene& scene, uint64_t number, uint64_t version, bool models) {
        auto job = std::make_unique<Job>();
        job->scene = scene;
        job->number = number, job->version = version, job->models = models;
        {
            std::lock_guard guard(lock_);
            job_ = std::move(job);
        }
        wake_.notify_one();
    }
    // The newest published pair, if one came since the last take (the one before is given back to be reused).
    void take(std::unique_ptr<Pair>& current) {
        std::lock_guard guard(lock_);
        if (!ready_) return;
        spare_ = std::move(current);
        current = std::move(ready_);
    }
    // The matching's time for the frames since asked (s), and how many
    double take_seconds(uint64_t& pairs) {
        std::lock_guard guard(lock_);
        const double s = seconds_;
        pairs = pairs_;
        seconds_ = 0, pairs_ = 0;
        return s;
    }

private:
    struct Job {
        m3::Real3dScene scene;
        uint64_t number = 0, version = 0;
        bool models = true;
    };
    void run() {
        name_this_thread(L"smooth matching");
        m3::Real3dScene held; // the frame before (the last one matched)
        uint64_t held_number = ~0ull;
        for (;;) {
            std::unique_ptr<Job> job;
            std::unique_ptr<Pair> pair;
            {
                std::unique_lock guard(lock_);
                wake_.wait(guard, [&] { return quit_ || job_; });
                if (quit_) return;
                job = std::move(job_);
                pair = std::move(spare_);
            }
            if (!pair) pair = std::make_unique<Pair>();
            const auto start = std::chrono::steady_clock::now();
            pair->b = std::move(job->scene);
            pair->number = job->number, pair->version = job->version;
            const bool follows = held_number != ~0ull && held_number + 1 == job->number;
            pair->before = follows ? held_number : ~0ull;
            if (follows) pair->a = std::move(held);
            held = pair->b; // (the next pair's frame before)
            held_number = job->number;
            pair->on = follows && pair->blend.prepare(pair->a, pair->b, job->models);
            pair->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::lock_guard guard(lock_);
            seconds_ += pair->seconds;
            ++pairs_;
            ready_ = std::move(pair);
        }
    }
    std::mutex lock_;
    std::condition_variable wake_;
    std::unique_ptr<Job> job_;
    std::unique_ptr<Pair> ready_, spare_;
    double seconds_ = 0;
    uint64_t pairs_ = 0;
    bool quit_ = false;
    std::thread thread_; // (last: started once the rest is made)
};

struct Stop {}; // thrown from the frame callback to end the run

class Sound;

// One board's picture and inputs.
struct Screen {
    std::vector<uint32_t> frame = std::vector<uint32_t>(kWidth * kHeight, 0xFF000000u); // last finished frame
    uint64_t frame_number = 0;
    std::string stopped; // why the game stopped, once it has
    // Inputs, active low, as the I/O board shows them: the three bytes in one word, written and read whole (the window's
    // thread reads the keys and pads, the game's thread takes them at its frame's start: one moment's buttons, never
    // half of one read and half of the next; issue 7).
    struct InputBytes {
        uint8_t bank0 = 0xFF, bank1 = 0xFF, controls = 0xFF;
    };
    std::atomic<uint32_t> input_word{0xFFFFFFu};
    void set_input(const InputBytes& b) {
        input_word.store(uint32_t{b.bank0} | uint32_t{b.bank1} << 8 | uint32_t{b.controls} << 16, std::memory_order_release);
    }
    InputBytes input() const {
        const uint32_t w = input_word.load(std::memory_order_acquire);
        return {static_cast<uint8_t>(w), static_cast<uint8_t>(w >> 8), static_cast<uint8_t>(w >> 16)};
    }
    // The board's memory that a cabinet keeps switched off: the settings
    // EEPROM (64 words) and the backup RAM (rankings). The game takes them as
    // it starts and gives them back as it stops; the window keeps them in
    // files (empty: none yet, a new board).
    std::vector<uint16_t> eeprom;
    std::vector<uint8_t> backup;
    m3::Bus* bus = nullptr; // while the game runs (the menu reads the settings with the game paused)
};

// What the window and the game threads share.
struct Shared {
    std::mutex lock;
    std::array<Screen, kMaxBoards> screens;
    std::size_t boards = 1;
    std::atomic<bool> quit{false}, fast{false}, paused{false};
    // When the shown board's next frame starts (steady clock, ns; 0: not known): the window reads the keys and pads
    // just before it, so the frame runs with them fresh
    std::atomic<int64_t> next_due{0};
    // Problems noticed in network play (tools/problem_report.hpp): their bundles saved, locked; the game thread's beat
    // for the hang watchdog (armed while a network game runs). Set up in main.
    tools::problems::Saver* problems = nullptr;
    tools::problems::Watchdog* watchdog = nullptr;
    std::atomic<uint64_t> shown_frame{0}; // (the shown board's frames done, for a problem's note)
    uint64_t max_frames = 0; // 0: run until the window is closed
    // --record FILE: board 0's run recorded (tools::Recording), from power-on;
    // each restart a file of its own (FILE, then FILE-2 ...)
    std::string record_path;
    int recordings = 0;
    // Save states (one board): F9 asks board 0 to save at the end of its
    // frame (spikeout-<frame>.state, as gamerun --save-state writes them);
    // `load_path` is loaded as board 0 starts (F10 restarts it with the last
    // one saved, or --load-state's).
    std::atomic<bool> save_request{false};
    std::string load_path, last_state; // (under `lock`)
    std::string just_saved; // (under `lock`: F9's file just written, for its picture beside it; taken by the window)
    // (the owner's safeguards, 2026-11-04: each state's file says its format and the game code it was made by
    // (tools::state_file_bytes); the next save to `save_to` instead (the undo's, before a load); saves made so far; a short
    // notice at the bottom of the window (STATE SAVED, CAN'T LOAD: why), under `lock`)

    std::string save_to;
    // Where F9 saves and F12 screenshots go: the data folder's saves/ and screenshots/ (they went to the folder the game
    // was started in, which a shortcut or a launcher can make one it can't write: issue #12). "" at first: the start folder.
    std::string saves_dir, shots_dir;
    std::atomic<uint64_t> saves_done{0};
    std::string notice;
    std::chrono::steady_clock::time_point notice_until{};
    void say(const std::string& text, int seconds = 3) {
        std::lock_guard<std::mutex> guard(lock);
        if (text != notice || std::chrono::steady_clock::now() >= notice_until) std::printf("notice: %s\n", text.c_str()); // (what the player saw, for reports)
        notice = text, notice_until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    }
    // F9's file written off the game thread (its header, checksum and 28 MB to the disk held a frame up: a hitch at each
    // save); one at a time, joined before the next and at exit (declared after what it uses: destroyed first)
    std::jthread save_writer;
    bool net_save_key = false; // --net-save-key: F9 in network play saves every cabinet (spikeout-net-<frame>.state), for gamerun
    bool real_netboard = true;
    bool old_link = false; // --net-old-link: the link before the ring model (docs/fidelity.md)
    bool fog_over_nothing = false; // --fog-over-nothing: scroll fog with no 3D too, as Supermodel (docs/fidelity.md)
    std::atomic<bool> quads{false}; // draw quads whole
    bool midi_burst = false;        // Supermodel's MIDI timing
    bool dma_instant = false;       // Real3D DMA done at once (Supermodel, MAME)
    bool sleep_pacing = false;      // board 0 sleeps between frames, not waits busy
    Sound* sound = nullptr;         // nullptr: muted

    // The 3D drawn by the GPU (one board): the game thread leaves each
    // frame's scene and 2D layers here, and the window draws them.
    std::atomic<bool> gpu_3d{false};
    // Widescreen: how far the full-screen viewports are opened out each side,
    // in screen pixels (m3::Real3dSceneBuilder::set_extend; 0: the arcade's).
    std::atomic<int> extend{0};
    // And how far the game's HUD is moved out (Settings::hud_corners: the picture's sides, extend; 0 where it stays).
    std::atomic<int> hud_by{0};
    struct GpuFrame {
        m3::Real3dScene scene;
        std::vector<uint32_t> bottom, top;
        // widescreen: the layers as wide as the 3D (m3::WideLayer)
        std::vector<uint32_t> bottom_wide, top_wide;
        // the tile generator's control (which layers are above the 3D) and
        // scroll registers at the frame's end: smooth motion slides the sky
        uint32_t tile_control = 0;
        std::array<uint32_t, 4> tile_scroll{};
        // The 2D above the 3D opaque everywhere (the sides too): the 3D can't
        // be seen (the stage the game draws behind its logo), so isn't drawn.
        bool covered = false;
        uint64_t number = 0;
        uint64_t version = 0; // the same frame made again (paused, for a new picture shape): drawn again
        int extend = 0; // the widescreen extension the scene was built with
    } gpu_frame;
    // Texture RAM rows the game wrote, copied for the window (its copy kept
    // up to date with them; the GPU given only them).
    struct TextureRows {
        uint32_t first, count;
        std::vector<uint16_t> texels;
    };
    std::vector<TextureRows> texture_rows;

    // Frames the boards have finished (all of them together): the window
    // waits on it, to show each frame as it is done.
    uint64_t frames_done = 0;
    std::condition_variable frame_done;

    // Network play (Mode B, docs/netplay.md): every board of the session
    // runs here, at once (meeting every kTurnLines lines, as gamerun
    // --parallel), only this player's (`local`) drawn and heard; every
    // board's inputs come from the table, this player's sent to the others
    // `input_delay` frames ahead. The boards start as the host started them.
    tools::NetPlay* netplay = nullptr;
    tools::InputTable* inputs = nullptr;
    std::size_t local = 0;
    // Direct connect (docs/direct-connect.md): this PC's own cabinet only, its link the room's (the simulated board,
    // tools::direct_netboard); `direct_seat` its place on the ring (0: the master). Never paused, no save states.
    net::DirectRoom* direct = nullptr;
    uint8_t direct_seat = 0;
    std::atomic<uint64_t> input_delay{0}; // (Auto: changed in play, read by the boards each frame)
    net::StartInfo net_start;
    // Every board's state: saved for a machine that asks (a player joining
    // the game in progress, or one out of step), or (`net_state`, unpacked)
    // the host's to run on from; then the boards run unpaced until they've
    // caught up with the others (and a cabinet joined in progress is taken).
    tools::LinkedState linked;
    std::atomic<bool> net_save_request{false}; // F9 in network play: every board's state in a file
    // A network game recorded (tools/net_record.hpp): wanted as it starts (every board's state saved once, as F9 does),
    // then each frame's inputs as they settle, written by the shown board's thread
    std::atomic<bool> net_record_wanted{false};
    // The game's own "Communication error" seen in this network game (issues 22, 24, 30): its bundle saved once a game
    std::atomic<bool> comm_error_noted{false};
    tools::net_record::Writer net_rec;
    tools::net_record::HashTable net_hashes; // (the machines' settled RAM hashes, into it: net_record.hpp version 2)
    std::mutex recordings_lock;
    std::vector<std::string> game_recordings; // (this network game's NAME.inputs files: sent when it ends, if allowed)
    std::vector<uint8_t> net_state;
    // (SPIKEOUT_FRAME_SPLIT: the window thread's share, the 3D drawn and the picture shown (with its wait for the
    // display), each picture's, summed until the game thread's split line takes them)
    std::atomic<uint64_t> gpu_draw_us{0}, gpu_show_us{0}, gpu_pictures{0};
    std::string gpu_split_line() {
        const uint64_t n = gpu_pictures.exchange(0), d = gpu_draw_us.exchange(0), s = gpu_show_us.exchange(0);
        if (!n) return "nothing shown";
        char b[200];
        std::snprintf(b, sizeof b, "%llu pictures: 3D drawn %.2f ms, shown %.2f ms each (with the wait for the display)",
                      static_cast<unsigned long long>(n), static_cast<double>(d) / 1000.0 / static_cast<double>(n),
                      static_cast<double>(s) / 1000.0 / static_cast<double>(n));
        return b;
    }
    std::atomic<bool> catching_up{false};
    // (and too slow to meet the room yet: watching it, its game shown, the seat kept until this PC keeps up
    // (tools::net_frame::CatchUp::watching; docs/slow-players.md, step 4))
    std::atomic<bool> watching{false};
    // (and caught up as far as asking for the cabinet, short of its frame yet (tools::net_frame::behind_own_seat): the
    // loading screen's "Taking your cabinet" kept, nothing drawn, as catching up; the shown board's)
    std::atomic<bool> to_seat{false};
    // (frame skip on: tools/frame_skip.hpp, docs/slow-players.md step 6; "FRAME SKIP" in the FPS corner)
    std::atomic<bool> frame_skip{false};
    // (stepping aside, step 7: tools::net_frame::SlowPlay; our inputs ours to this frame, our board's state to the others at
    // its end, then watching as a joiner of our own seat; 0: none)
    std::atomic<uint64_t> aside_frame{0};
    // (the shown board waiting for the others' inputs since then (steady_clock ticks; 0: not waiting), at that frame: the
    // dimmed cover's "WAITING FOR ..." past half a second (step 7, the owner's list, 2026-11-26))
    std::atomic<int64_t> input_wait_from{0};
    std::atomic<uint64_t> input_wait_frame{0};
    // Auto, the board mode by speed (tools/net_frame.hpp, gamerun --net-auto-board the same): made anew each start
    std::unique_ptr<tools::net_frame::AutoBoard> auto_board = std::make_unique<tools::net_frame::AutoBoard>();
    std::atomic<uint64_t> catch_up_behind{0}; // (frames still to catch up, the shown board's; 0 not known yet)
    std::atomic<uint64_t> catch_up_start{0};  // (and as many when catching up started: the loading bar)
    // A spectator (docs/netplay.md, "Spectators"): no seat; every board run here on inputs all in (no one board, no
    // rollback), net::kWatchLag frames behind the players; the board shown (`local`) changed with the arrows or a pad's
    // shoulders. `watched`: the board threads' copy, each taking it at its next frame's start.
    bool spectating = false;
    std::atomic<std::size_t> watched{0};
    // On one board, another player chosen (docs/netplay.md, "Switching on one board"): every other cabinet made whole
    // (its player's backup run on here: the module's "every board again"), then the module set up again with that
    // player's board staying. ~0: none under way.
    std::atomic<std::size_t> switch_to{~std::size_t{0}};
    std::atomic<bool> switch_started{false};
    std::chrono::steady_clock::time_point switch_started_at{};
    // One board a PC (docs/netplay.md, "One board a PC in the window"): only this player's board
    // run whole here, the other cabinets made from their players' buttons (tools/one_board.hpp),
    // each run whole as a shadow where that can't follow it (held whole until every player is in
    // and the game is calm; a time over, a coin), a shadow from its machine's real board. Auto (the
    // default; --net-auto-board): every board, none of it, until this PC can't run them at full
    // speed; --net-one-board from the start; --net-every-board never. Each board registers its part
    // as it starts; the module is set up
    // where they meet, every board stopped. Nothing sent differs: the others needn't do the same.
    enum class OneBoard { automatic, always, never } one_board = OneBoard::automatic;
    // Rollback (--net-rollback N, tools::rollback): every board running up to N frames ahead on guessed inputs, going
    // back together when a guess was wrong (0: none, as delay-based play). The run's, while it runs.
    uint64_t rollback_frames = 0, rollback_wanted = 0; // (wanted: --net-rollback's; the run's what this machine's memory can keep)
    uint64_t rollback_depth = 0; // (rollback's history: the long window, as memory allows; a quiet player guessed that far)
    std::unique_ptr<tools::rollback::Linked> rollback;
    std::atomic<uint64_t> sync_slowed{0}, sync_sooner{0}, sync_free{0}; // (rollback's time sync: frames slowed, sooner, unpaced)
    // (a network game's smoothness, as its player saw it, for its numbers (tools/problem_report.hpp part 2): the shown
    // board's frames paced, the stutters among them (a gap over 1.5 frames), the longest gap; from net_begin)
    std::atomic<uint8_t> room_stage{0}, room_area{0}; // (the shown board's stage and area, for the room's listing: stage_of)
    // (the room's arcade difficulty + 1, 0 not known: board 0's EEPROM, the master cabinet's, whose setting linked play
    // uses; a host waiting to start: its own cabinet's)
    std::atomic<uint8_t> room_difficulty{0};
    std::atomic<uint64_t> room_id{0}; // (the network game's session id: reports from one room matched; 0 none)
    // (a network game's areas and the game's raw stage ids gone through, for its numbers: which areas players reach, to name
    // the ones the bot never went to (area_name); bits by area_of's number - 1, and by the id at 0x10402C; from net_begin)
    std::atomic<uint64_t> areas_seen[2] = {0, 0};
    std::atomic<uint32_t> stage_ids_seen{0};
    std::atomic<uint64_t> net_frames{0}, net_stutters{0};
    std::atomic<int64_t> net_worst_ms{0};
    tools::RollbackEnd rollback_end; // (and ending, before watching again: every guess settled first)
    std::atomic<uint64_t> rollback_from{0}; // (rollback's snapshots and guesses from this frame on: a joiner's, once caught up)
    std::unique_ptr<tools::one_board::Game> one_board_game; // (this run's, else none)
    std::array<tools::one_board::Board*, kMaxBoards> one_board_parts{};
    // (the game threads whose part (its board, bus, context: run_game's own) is still there: none is let go until no
    // thread runs any more (run_game's PartsKept). The staying board's rules read the others' parts; one let go first, a
    // bad memory access as the game stopped for a watcher's fresh state, net-window-cases w5, 2026-12-04. gamerun's
    // boards outlive its threads as is)
    std::mutex parts_lock;
    std::condition_variable parts_left;
    std::size_t parts_kept = 0;
    std::atomic<bool> one_board_wanted{false};            // (asked: set up at the next meeting)
    std::atomic<bool> one_board_back{false};              // (every board again: the module gone at a meeting, once it can be)
    m3::LinkRing* ring = nullptr;                         // (the run's: a board's packets counted with its state)
    std::atomic<uint64_t> one_board_frame{~0ull};         // the hand-over (~0: none yet)
    // Leaving a game this machine runs one board of: the others told of a frame half a second ahead, this board's
    // state at its end sent to each (they run the cabinet on whole from it), then the goodbye.
    std::atomic<bool> parting_wanted{false}, parted{false};
    // (--frames on one board: the run ends at that parting, as gamerun's (g_parted_after); our inputs end there, so a
    // frame past it waited for them for good, the window's cover on: net-window-cases w5, 2026-11-29)
    std::atomic<bool> parting_ends_run{false};
    uint64_t parting_frame = 0;
    bool state_pending = false; // (every board's state asked for: once every board runs whole here)
    // (rollback: every board's state wanted, taken at a frame whose inputs are all in already: the game a little
    // slower meanwhile (pace), as the far players' inputs come up to it; no wait for them at the frame)
    std::atomic<bool> capture_armed{false};
    std::chrono::steady_clock::time_point capture_armed_at{};
    uint64_t whole_until = 0;
    tools::net_frame::SeatNews seat_news; // (one board here: partings, players gone, seats taken)
    // This board's backups on the other machines (one board here: tools::backup), the seats sent one (changes from it
    // next); and the game's ROMs (a board whose player went run on from its backup).
    tools::backup::Maker backups;
    std::set<uint8_t> backup_bases;
    const m3::RomSet* roms = nullptr;
};

// The input bits a player's actions are (bank 0: coin, start; the controls byte).
struct InputBit {
    bool bank0;
    int bit;
};
constexpr std::array<InputBit, tools::kActions> kActionBits = {{
    {true, 0}, {true, 4}, {false, 5}, {false, 4}, {false, 7}, {false, 6}, {false, 0}, {false, 1}, {false, 3}, {false, 2},
}};

// An axis past this counts as pressed (a stick's direction, a trigger).
constexpr int kAxisPressed = 16000;

// The left stick as the cabinet's 8-way lever: past a round dead zone (kStickDeadZone of the stick's reach), the
// direction is one of eight equal 45-degree slices, as an arcade lever's gate gives (each axis past a half before:
// diagonals over 31 degrees of the circle, straight ones over 59; Supermodel's two-thirds leave diagonals 5).
constexpr double kStickDeadZone = 0.30;
struct StickDirections {
    bool up = false, down = false, left = false, right = false;
};
StickDirections stick_directions(int x, int y) {
    const double fx = x / 32767.0, fy = -y / 32767.0; // (up positive)
    if (fx * fx + fy * fy < kStickDeadZone * kStickDeadZone) return {};
    const double turns = std::atan2(fy, fx) / (2 * 3.14159265358979323846); // -0.5 .. 0.5
    const int slice = (static_cast<int>(std::lround(turns * 8)) + 8) % 8;     // 0 right, 1 up-right, 2 up ... 7 down-right
    StickDirections d;
    d.right = slice == 7 || slice == 0 || slice == 1;
    d.up = slice >= 1 && slice <= 3;
    d.left = slice >= 3 && slice <= 5;
    d.down = slice >= 5 && slice <= 7;
    return d;
}

// A player's pad: which of the actions it holds, by their buttons (tools::Settings::pad_buttons).
// The left stick moves too, unless one of the actions is set to one of its axes.
std::array<bool, tools::kActions> pad_actions(SDL_Gamepad* pad, const std::array<int, tools::kActions>& buttons) {
    std::array<bool, tools::kActions> held{};
    if (!pad) return held;
    bool stick_used = false;
    for (std::size_t a = 0; a < tools::kActions; ++a) {
        const int code = buttons[a];
        if (code >= tools::kPadAxis) {
            const auto axis = static_cast<SDL_GamepadAxis>((code - tools::kPadAxis) / 2);
            const int v = SDL_GetGamepadAxis(pad, axis);
            held[a] = (code - tools::kPadAxis) % 2 ? v > kAxisPressed : v < -kAxisPressed;
            stick_used = stick_used || axis == SDL_GAMEPAD_AXIS_LEFTX || axis == SDL_GAMEPAD_AXIS_LEFTY;
        } else if (code > 0) {
            held[a] = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(code - 1));
        }
    }
    if (!stick_used) {
        const auto d = stick_directions(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
        using A = tools::Action;
        auto set = [&](A a, bool on) { held[static_cast<std::size_t>(a)] = held[static_cast<std::size_t>(a)] || on; };
        set(A::Up, d.up);
        set(A::Down, d.down);
        set(A::Left, d.left);
        set(A::Right, d.right);
    }
    return held;
}

// The game's stage as the lists show it (the owner, 2026-11-12: "the lobby room shows which stage the game is in"): from
// the board's RAM, the game's mode (0x10400A: 7 playing, 3 the attract) and its stage id (0x10402C), found across the
// bot's run to the end (docs/bot.md): 7 stage 1 (and the attract), 3 stage 2 (its bonus round too), 6 the shipyard, 4
// another of stage 3's routes, 5 the final stage (the hedge maze, the opera house, the last boss). 0 not playing, 1-3
// those stages, 4 the final one (kStageNames).
uint8_t stage_of(m3::Bus& bus) {
    if (bus.read8(0x10400A) != 7) return 0;
    switch (bus.read8(0x10402C)) {
    case 7: return 1;
    case 3: return 2;
    case 5: return 4;
    default: return 3; // (stage 3's routes: the shipyard 6, another 4, and those the bot never took)
    }
}
constexpr const char* kStageNames[] = {"", "Stage 1", "Stage 2", "Stage 3", "Final Stage"}; // (as the game's stage cards)
// The areas' names, by area_of's number (the area table's + 1), as the stages' places are called (the full clear's
// chapters, docs/bot.md): the areas the bot's run to the end went through, each seen in a screenshot. Others: the stage
// alone.
const char* area_name(int area) {
    switch (area - 1) { // (the table's own numbers, 2026-11-12: each area's script found in the run, then seen)
    case 75: return "Spiker's Base";
    case 86: return "To the Docks";
    case 87: return "Docks"; // (Phoenix, the boss, fought in it too)
    case 4: case 6: case 1: return "Diesel Town"; // (the street under the overpass, the fenced alley, the back yard)
    case 2: return "Warehouse";
    case 5: case 9: return "Industrial Zone"; // (the yard, then the rooftop walkway and Randolph's fight)
    case 74: case 77: case 78: case 79: case 81: return "Shipyard";
    case 29: return "Hedge Maze";
    case 30: return "Outside the Opera House";
    case 49: return "Reception Hall";
    case 51: return "Theater";
    case 52: return "Reaper Gang";
    case 53: return "Mikhail";
    default: return nullptr; // (story scenes, between areas (36), the route's choice (84), routes the bot never took)
    }
}
// A started game in the lists: "stage 2 · Warehouse", "stage 3", or "playing" (an older host's, or not in a stage yet).
std::string playing_text(int stage, int area) {
    if (stage <= 0 || stage >= static_cast<int>(std::size(kStageNames))) return "playing";
    const char* where = area_name(area);
    return std::string(kStageNames[stage]) + (where ? std::string(" \xC2\xB7 ") + where : "");
}
// The game's area: its number in the game's area table (0xA1D24: 8 bytes an area, its set-up script then its script),
// found by the script the area task runs (its +16, 0x11BA90; docs/bot.md "The route"), + 1; 0 none found.
uint8_t area_of(m3::Bus& bus) {
    if (bus.read8(0x10400A) != 7) return 0;
    const uint32_t script = bus.read32(0x11BA90);
    for (uint32_t n = 0; n < 128; ++n)
        if (bus.read32(0xA1D24 + 8 * n + 4) == script) return static_cast<uint8_t>(n + 1);
    return 0;
}

// A pad's layout as its player set it, for the project to make it a built-in layout (the owner, 2026-11-12: sticks SDL
// has no layout for, on the generic one, and pads set up by hand: their players' own choices are the right layout).
// Sent with the reports, as a game's numbers are (tools/problem_report.hpp part 2: the lobby's /v1/stats, "kind":"pad").
// What the pad is (its name, its USB IDs, SDL's GUID and layout, how it's reached) and each action's input: nothing of
// the player's. "" if the pad's set as it came (nothing learnt).
std::string pad_layout_json(SDL_Gamepad* pad, const std::array<int, tools::kActions>& buttons) {
    using tools::problems::json_text;
    if (!pad || buttons == tools::kDefaultPad) return {};
    SDL_Joystick* j = SDL_GetGamepadJoystick(pad);
    const std::string guid = tools::pads::guid_text(SDL_GetJoystickGUID(j));
    char ids[16];
    std::snprintf(ids, sizeof ids, "%04x:%04x", SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad));
    const char* path = SDL_GetGamepadPath(pad);
    const std::string p = path ? path : "";
    const std::string reached = p.rfind("XInput", 0) == 0 ? "xinput" : p.find("HID") != std::string::npos ? "hid" :
                                p.rfind("/dev/input", 0) == 0 ? "evdev" : p.empty() ? "" : "other";
    std::string mapping;
    if (char* m = SDL_GetGamepadMapping(pad)) mapping = m, SDL_free(m);
    const char* name = SDL_GetGamepadName(pad);
    std::string j_text = "{\"kind\":\"pad\",\"version\":" + json_text(net::kVersion) + ",\"os\":" + json_text(tools::report::os_name()) +
                         ",\"name\":" + json_text(name ? name : "") + ",\"ids\":" + json_text(ids) + ",\"guid\":" + json_text(guid) +
                         ",\"reached\":" + json_text(reached) +
                         ",\"generic\":" + (tools::pads::generic_guids().count(guid) ? "true" : "false") +
                         ",\"type\":" + json_text(SDL_GetGamepadStringForType(SDL_GetGamepadType(pad)) ? SDL_GetGamepadStringForType(SDL_GetGamepadType(pad)) : "") +
                         ",\"mapping\":" + json_text(mapping) + ",\"actions\":{";
    for (std::size_t a = 0; a < tools::kActions; ++a)
        j_text += std::string(a ? "," : "") + json_text(tools::kActionKeys[a]) + ":" + std::to_string(buttons[a]);
    return j_text + "}}";
}

// A pad input's name in the menu (a pad given: its face buttons as that pad labels them, A or Cross, ...).
std::string pad_input_name(int code, SDL_Gamepad* pad) {
    if (code <= 0) return "None";
    // (a stick on the generic layout: named as it has them, "Button 3", "Hat up": its own labels aren't A or Cross)
    if (std::string generic = tools::pads::generic_name(pad, code, tools::kPadAxis); !generic.empty()) return generic;
    if (code >= tools::kPadAxis) {
        const int axis = (code - tools::kPadAxis) / 2;
        const bool positive = (code - tools::kPadAxis) % 2;
        static constexpr const char* kAxes[] = {"Left stick", "Left stick", "Right stick", "Right stick", "LT", "RT"};
        static constexpr const char* kDirs[] = {"left", "right", "up", "down", "left", "right", "up", "down"};
        if (axis >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER) return axis < 6 ? kAxes[axis] : "Axis " + std::to_string(axis);
        return std::string(kAxes[axis]) + " " + kDirs[axis * 2 + (positive ? 1 : 0)];
    }
    const auto b = static_cast<SDL_GamepadButton>(code - 1);
    if (b <= SDL_GAMEPAD_BUTTON_NORTH) {
        // (a pad reached through XInput sends an Xbox pad's buttons whatever SDL calls it: a Qanba stick in its XInput
        // mode, 2c22:2003, was named a PS3 pad by its maker's ID, its buttons shown as Cross and Circle; players' reports
        // of 2026-11-12)
        const char* path = pad ? SDL_GetGamepadPath(pad) : nullptr;
        const bool xinput = path && std::strncmp(path, "XInput", 6) == 0;
        const SDL_GamepadButtonLabel label = pad && !xinput ? SDL_GetGamepadButtonLabel(pad, b)
                                                            : SDL_GetGamepadButtonLabelForType(SDL_GAMEPAD_TYPE_XBOX360, b);
        switch (label) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return "A";
        case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
        case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
        case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "Cross";
        case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "Circle";
        case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "Square";
        case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "Triangle";
        default: break;
        }
    }
    static constexpr const char* kNames[] = {"South",       "East",     "West",      "North",        "Back",
                                             "Guide",       "Start",    "Left stick press", "Right stick press", "LB",
                                             "RB",          "D-pad up", "D-pad down", "D-pad left",  "D-pad right",
                                             "Misc",        "Right paddle 1", "Left paddle 1", "Right paddle 2", "Left paddle 2",
                                             "Touchpad"};
    const auto i = static_cast<std::size_t>(b);
    return i < std::size(kNames) ? kNames[i] : "Button " + std::to_string(i);
}

// Keys and pads to the I/O boards' input bytes (bits clear while pressed):
// player 1's onto board `focus`, player 2's onto board 1 when there is one.
// Each cabinet's bytes worked out first, then each stored once: the game thread reads them at its frame's start, with
// no lock (issue 7, 2026-11-18: they were set to 0xFF, nothing held, and then to the buttons held; a frame starting in
// between saw every button let go for that frame, a charge fired early a level lower: c2 as c1, c4 as c3).
// (`touch`: the touch screen's buttons held, player 1's)
void read_inputs(Shared& shared, std::size_t focus, const tools::Settings& settings, const std::array<SDL_Gamepad*, 2>& pads,
                 bool test, bool service, const std::array<bool, tools::kActions>& touch = {}) {
    const bool* k = SDL_GetKeyboardState(nullptr);
    using Bytes = Screen::InputBytes;
    std::array<Bytes, kMaxBoards> bytes{};
    auto apply = [&](Bytes& s, std::size_t player) {
        const auto held = pad_actions(pads[player], settings.pad_buttons[player]);
        for (std::size_t a = 0; a < tools::kActions; ++a) {
            const int key = settings.keys[player][a];
            if (!(held[a] || (key > 0 && k[key]) || (player == 0 && touch[a]))) continue;
            if (kActionBits[a].bank0) s.bank0 = static_cast<uint8_t>(s.bank0 & ~(1u << kActionBits[a].bit));
            else s.controls = static_cast<uint8_t>(s.controls & ~(1u << kActionBits[a].bit));
        }
    };
    if (shared.boards > 1 && focus != 1 && bytes.size() > 1) apply(bytes[1], 1);
    Bytes& p1 = bytes[focus];
    apply(p1, 0);
    if (k[SDL_SCANCODE_F2] || test) p1.bank0 = static_cast<uint8_t>(p1.bank0 & ~(1u << 2));
    if (k[SDL_SCANCODE_F1] || service) p1.bank0 = static_cast<uint8_t>(p1.bank0 & ~(1u << 3));
    for (std::size_t i = 0; i < bytes.size(); ++i) shared.screens[i].set_input(bytes[i]);
    shared.fast = k[SDL_SCANCODE_TAB];
}

// The sound board plays on the audio device's clock, as the real one runs
// on its own crystal: SDL asks for samples as it needs them, and the board
// takes the game's MIDI bytes as they arrive. A slow frame on the main
// board (the software 3D) then delays a sound command by that much instead
// of starving the device, which crackled. The bytes keep the spacing the
// serial line gave them: each plays at its arrival time plus an offset,
// set a frame ahead of the device whenever a byte would be late (or far
// ahead, running fast with Tab).
// The sound outputs (Settings::speakers): the cabinet's front and rear pairs
// mixed into stereo, both on one output of four channels (front left and
// right, rear left and right: SDL's quad; SDL fits them to an output of
// other channels, mixing them down on a stereo one), or each pair on an
// output of its own (named; empty: the default).
struct SpeakerSetup {
    int mode = 0; // 0 stereo, 1 four channels, 2 two outputs
    std::string front, rear;
};

// An output by its name (empty or not there: the default).
SDL_AudioDeviceID audio_device(const std::string& name) {
    SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (name.empty()) return found;
    int n = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
    for (int i = 0; i < n; ++i)
        if (const char* d = SDL_GetAudioDeviceName(ids[i]); d && name == d) found = ids[i];
    SDL_free(ids);
    return found;
}

class Sound {
public:
    Sound(const m3::RomSet& roms, int sound_volume, int music_volume, const SpeakerSetup& speakers)
        : roms_(roms), sound_volume_(sound_volume), music_volume_(music_volume), board_(fresh_board()) {
        open(speakers);
    }

    // A game started from power-on (a network game's start, back to single play after one): the sound and music
    // boards as at power-on too, as the window's first start has them. They are the window's, not a board's: kept
    // across a game started again, the music the last game played went on until the new one's sound program took
    // the board over, seconds into its boot (the owner, 2026-11-28: a network game left, its music for a few seconds
    // before single play). A state loaded after this sets them as it has them.
    void power_on() {
        auto board = fresh_board(); // (made outside the lock: the audio thread plays on meanwhile)
        std::lock_guard<std::mutex> guard(lock_);
        board_ = std::move(board);
        midi_.clear();
        anchored_ = false;
    }
    ~Sound() { close(); }

    // The outputs again (the board keeps playing).
    void open(const SpeakerSetup& speakers) {
        close();
        mode_ = speakers.mode;
        const int channels = mode_ == 1 ? 4 : 2;
        const SDL_AudioSpec spec{SDL_AUDIO_S16, channels, m3::Scsp::kSampleRate};
        stream_ = SDL_OpenAudioDeviceStream(audio_device(mode_ == 0 ? "" : speakers.front), &spec, &Sound::feed, this);
        if (!stream_) {
            std::fprintf(stderr, "spikeout: no sound: %s\n", SDL_GetError());
            return;
        }
        if (mode_ == 2) { // the rear pair, fed from the front's callback
            const SDL_AudioSpec rear{SDL_AUDIO_S16, 2, m3::Scsp::kSampleRate};
            rear_ = SDL_OpenAudioDeviceStream(audio_device(speakers.rear), &rear, nullptr, nullptr);
            if (!rear_) std::fprintf(stderr, "spikeout: no rear output: %s\n", SDL_GetError());
        }
        if (!paused_) {
            SDL_ResumeAudioStreamDevice(stream_);
            if (rear_) SDL_ResumeAudioStreamDevice(rear_);
        }
    }

    // From the game thread: the MIDI bytes that arrived during a frame
    // (empties the list).
    void send(std::vector<m3::SerialByte>& midi) {
        if (stream_) {
            std::lock_guard<std::mutex> guard(lock_);
            for (const m3::SerialByte& b : midi) midi_.push_back({b.value, static_cast<double>(b.cycle) * kSamplesPerCycle});
        }
        midi.clear();
    }
    void set_volumes(int sound, int music) {
        std::lock_guard<std::mutex> guard(lock_);
        sound_volume_ = sound, music_volume_ = music;
        board_->set_volumes(sound, music);
    }
    // Save states, as tools::FrameSound keeps them: the board, and the MIDI
    // bytes it hasn't played yet (loaded, they play as soon as they can;
    // `cycle`: the game's time now).
    void state(m3::State& s, uint64_t cycle) {
        std::lock_guard<std::mutex> guard(lock_);
        board_->state(s);
        double due = 0;
        s.io(due);
        std::vector<uint8_t> waiting;
        for (const Byte& b : midi_) waiting.push_back(b.value);
        s.io(waiting);
        if (s.loading()) {
            midi_.clear();
            for (uint8_t b : waiting) midi_.push_back({b, static_cast<double>(cycle) * kSamplesPerCycle});
            anchored_ = false;
        }
    }
    // What the music board plays (SPIKEOUT_NET_DEBUG's reports).
    std::optional<m3::Dsb2::NowPlaying> music_now() {
        std::lock_guard<std::mutex> guard(lock_);
        if (const m3::Dsb2* dsb = board_->music()) return dsb->now_playing();
        return std::nullopt;
    }
    // Team voice: the voices mixed into what this output plays, and what it played kept for the echo canceller.
    void set_voice_tap(tools::VoiceTap* tap) { voice_tap_ = tap; }
    // Silent and still while the game is paused (the menu).
    void pause(bool on) {
        paused_ = on;
        for (SDL_AudioStream* s : {stream_, rear_}) {
            if (!s) continue;
            if (on) SDL_PauseAudioStreamDevice(s);
            else SDL_ResumeAudioStreamDevice(s);
        }
    }

private:
    static constexpr double kSamplesPerCycle =
        static_cast<double>(m3::Scsp::kSampleRate) / static_cast<double>(ppc::CpuState::kCoreClockHz);
    static constexpr double kLead = m3::Scsp::kSampleRate / recomp::FrameTiming::kRefreshHz; // a frame
    struct Byte {
        uint8_t value;
        double time; // in samples of emulated time
    };

    static void SDLCALL feed(void* self, SDL_AudioStream* stream, int additional, int) {
        static_cast<Sound*>(self)->play(stream, additional);
    }

    void close() {
        if (stream_) SDL_DestroyAudioStream(stream_); // stops the callbacks first
        if (rear_) SDL_DestroyAudioStream(rear_);
        stream_ = rear_ = nullptr;
    }

    void play(SDL_AudioStream* stream, int bytes) {
        const int channels = mode_ == 1 ? 4 : 2, rendered = mode_ == 0 ? 2 : 4;
        const auto frames = static_cast<std::size_t>(bytes + 2 * channels - 1) / static_cast<std::size_t>(2 * channels);
        buffer_.resize(static_cast<std::size_t>(rendered) * frames);
        std::size_t done = 0;
        std::lock_guard<std::mutex> guard(lock_);
        while (done < frames) {
            std::size_t until = frames;
            // Into the board's FIFO as it has room; the rest waits here.
            while (!midi_.empty() && board_->midi_waiting() < 192) {
                const double pos = static_cast<double>(played_ + done);
                double at = midi_.front().time + offset_;
                if (!anchored_ || at < pos || at > pos + 4 * kLead) {
                    offset_ = pos + kLead - midi_.front().time;
                    at = pos + kLead;
                    anchored_ = true;
                }
                const double into = at - static_cast<double>(played_);
                if (into >= static_cast<double>(frames)) break;
                if (const auto sample = static_cast<std::size_t>(into); sample > done) {
                    until = sample;
                    break;
                }
                board_->midi_in(midi_.front().value);
                midi_.pop_front();
            }
            board_->render(buffer_.data() + static_cast<std::size_t>(rendered) * done, until - done, rendered);
            done = until;
        }
        if (tools::VoiceTap* tap = voice_tap_.load()) tap->mix(buffer_.data(), frames, rendered); // (the front pair's)
        played_ += frames;
        if (mode_ != 2) {
            SDL_PutAudioStreamData(stream, buffer_.data(), static_cast<int>(frames * 2 * static_cast<std::size_t>(channels)));
            return;
        }
        // Two outputs: the front pair here, the rear pair to the other one
        // (its own clock: what it hasn't played after a few frames is dropped,
        // so it can't fall behind).
        front_.resize(2 * frames);
        rear_buffer_.resize(2 * frames);
        for (std::size_t i = 0; i < frames; ++i) {
            front_[2 * i] = buffer_[4 * i];
            front_[2 * i + 1] = buffer_[4 * i + 1];
            rear_buffer_[2 * i] = buffer_[4 * i + 2];
            rear_buffer_[2 * i + 1] = buffer_[4 * i + 3];
        }
        SDL_PutAudioStreamData(stream, front_.data(), static_cast<int>(frames * 4));
        if (rear_) {
            if (SDL_GetAudioStreamQueued(rear_) > static_cast<int>(4 * kLead * 4)) SDL_ClearAudioStream(rear_);
            SDL_PutAudioStreamData(rear_, rear_buffer_.data(), static_cast<int>(frames * 4));
        }
    }

    std::unique_ptr<m3::SoundBoard> fresh_board() const {
        auto board = std::make_unique<m3::SoundBoard>(roms_.region(m3::RomRegionId::SoundProgram),
                                                      roms_.region(m3::RomRegionId::SoundSamples));
        tools::attach_music(*board, roms_);
        board->set_volumes(sound_volume_, music_volume_);
        return board;
    }

    const m3::RomSet& roms_;
    int sound_volume_, music_volume_;
    std::unique_ptr<m3::SoundBoard> board_;
    std::mutex lock_;
    std::deque<Byte> midi_;
    uint64_t played_ = 0; // samples
    double offset_ = 0;   // device samples minus emulated samples
    bool anchored_ = false;
    std::vector<int16_t> buffer_, front_, rear_buffer_;
    SDL_AudioStream* stream_ = nullptr; // (with the callback)
    SDL_AudioStream* rear_ = nullptr;   // two outputs: the rear pair's
    int mode_ = 0;                      // SpeakerSetup::mode
    std::atomic<tools::VoiceTap*> voice_tap_{nullptr};
    bool paused_ = false;
};

// Board `index`: run until quit. Board 0 paces the run (the others take
// turns with it); with one board there are no turns.
// Tests (SPIKEOUT_TEST_PRESS): a button held from a frame, as gamerun --press holds it.
struct TestPress {
    bool bank0 = false; // (else the controls byte)
    int bit = 0;
    uint64_t frame = 0, frames = 6;
};
std::vector<TestPress> parse_test_presses(const char* list) {
    static const struct {
        const char* name;
        bool bank0;
        int bit;
    } kButtons[] = {{"coin", true, 0},   {"start", true, 4},  {"beat", false, 0}, {"charge", false, 1},
                    {"shift", false, 2}, {"jump", false, 3},  {"down", false, 4}, {"up", false, 5},
                    {"right", false, 6}, {"left", false, 7}};
    std::vector<TestPress> out;
    if (!list) return out;
    const std::string text = list;
    for (size_t at = 0; at < text.size();) {
        const size_t comma = std::min(text.find(',', at), text.size());
        const std::string one = text.substr(at, comma - at);
        at = comma + 1;
        const size_t sign = one.find('@');
        if (sign == std::string::npos) continue;
        TestPress p;
        const std::string name = one.substr(0, sign);
        const auto button = std::find_if(std::begin(kButtons), std::end(kButtons), [&](const auto& b) { return name == b.name; });
        if (button == std::end(kButtons)) continue;
        p.bank0 = button->bank0, p.bit = button->bit;
        char* end = nullptr;
        p.frame = std::strtoull(one.c_str() + sign + 1, &end, 0);
        if (end && *end == ':') p.frames = std::strtoull(end + 1, nullptr, 0);
        out.push_back(p);
    }
    return out;
}

void run_game(const m3::RomSet& roms, std::size_t index, m3::LinkRing* ring, tools::Turns& turns, Shared& shared) {
    static constexpr const char* kBoardNames[] = {"game board 1", "game board 2", "game board 3", "game board 4"};
    tools::report::name_thread(index < std::size(kBoardNames) ? kBoardNames[index] : "a game board"); // (a crash report says which)
    const m3::GameSpec& game = m3::games::kSpikeoutFinalEdition;
    const std::vector<recomp::FunctionEntry> functions = tools::game_functions();
    Screen& out = shared.screens[index];
    m3::Bus bus(roms);
    bus.set_security_key(game.security_key);
    const int64_t clock_start = tools::set_rtc_to_host(bus);
    tools::RecordingWriter recording;
    // Network play: every machine's boards the same from power-on (the
    // host's clock, settings and backup RAM); only this player's board drawn and heard.
    const bool networked = shared.netplay != nullptr;
    std::size_t shown = networked ? shared.local : 0; // the board the window shows, and plays (a spectator: changes)
    bool pictured = !networked || index == shown;
    bool came_into_view = false; // (a spectator's: this board shown from this frame: texture RAM taken afresh)
    {
        std::lock_guard<std::mutex> guard(shared.lock);
        if (out.eeprom.size() == 64) std::copy(out.eeprom.begin(), out.eeprom.end(), bus.eeprom().words().begin());
        if (out.backup.size() == m3::Bus::kBackupRamSize) std::copy(out.backup.begin(), out.backup.end(), bus.backup_ram().begin());
        if (networked) { // each board from its player's own cabinet (the host's country)
            const net::StartInfo& start = shared.net_start;
            bus.rtc().set_time(start.clock, 0);
            const std::vector<uint8_t> eeprom = tools::seat_eeprom(start, index);
            const auto words = tools::eeprom_words(eeprom);
            if (eeprom.size() == 128) std::copy(words.begin(), words.end(), bus.eeprom().words().begin());
            else bus.eeprom().erase_all(); // (a cabinet with none (gamerun's): a blank chip, as a fresh board has it, and gamerun)
            if (index < start.backup.size() && start.backup[index].size() == m3::Bus::kBackupRamSize)
                std::copy(start.backup[index].begin(), start.backup[index].end(), bus.backup_ram().begin());
            else
                std::fill(bus.backup_ram().begin(), bus.backup_ram().end(), uint8_t{0});
        }
        out.bus = &bus;
        if (index == 0 && !networked && !shared.record_path.empty()) {
            std::string path = shared.record_path;
            if (++shared.recordings > 1) {
                const size_t dot = path.find_last_of('.');
                const std::string n = "-" + std::to_string(shared.recordings);
                path = dot == std::string::npos ? path + n : path.substr(0, dot) + n + path.substr(dot);
            }
            if (recording.open(path, clock_start, bus.eeprom().words(), bus.backup_ram()))
                std::printf("spikeout: recording to %s\n", path.c_str());
            else
                std::printf("spikeout: can't record to %s\n", path.c_str());
        }
    }
    if (shared.direct) bus.use_netboard(tools::direct_netboard(*shared.direct)); // (direct connect: the room's link)
    else if (shared.real_netboard) {
        m3::CommBoardOptions options;
        if (shared.old_link) options.use_old_link();
        bus.use_netboard(std::make_unique<m3::CommBoard>(ring ? ring->port(index) : nullptr, options));
    }
    else if (ring) bus.use_netboard(std::make_unique<m3::SimNetBoard>(ring->port(index)));
    bus.midi_burst = shared.midi_burst;
    bus.dma_timed = !shared.dma_instant;
    const bool linked = ring != nullptr || shared.direct != nullptr;
    const std::size_t ring_place = shared.direct ? shared.direct_seat : index;
    const uint8_t link_setting = ring_place == 0 ? 1 : 2; // master, slave

    recomp::Context c(bus, functions);
    const std::vector<recomp::FunctionEntry> blocks = tools::game_blocks();
    c.set_blocks(blocks);
    m3::games::install_spikeout_hooks(c);
    recomp::FrameTiming timing;
    c.set_scheduler(&timing);
    const std::function<void(m3::State&)> sound_state =
        shared.sound && index == shown ? std::function<void(m3::State&)>([&](m3::State& s) { shared.sound->state(s, c.cycles()); })
                                   : std::function<void(m3::State&)>();
    bool loaded = false;    // from a save state: the run resumes there
    tools::net_frame::Hashes hashes; // (the RAM hashes for the others; rollback: once their frames are settled)
    hashes.settled = [&shared](uint64_t f, std::size_t i, uint64_t h) { shared.net_hashes.put(f, i, h); }; // (and the recording's)
    tools::net_frame::CatchUp catch_up; // (run on from a state: catching up with the others)
    std::string load_error; // a state that doesn't fit stops the board, saying why
    if (index == 0 && !networked) {
        std::string path;
        {
            std::lock_guard<std::mutex> guard(shared.lock);
            path.swap(shared.load_path);
        }
        if (!path.empty()) {
            try {
                tools::StateFile f = tools::read_state_file(tools::read_file(path));
                const bool other = !f.matches(); // (another version's, or from before the header: tried, said)
                m3::State s(std::move(f.state));
                tools::board_state(s, c, timing, sound_state);
                loaded = true;
                std::printf("spikeout: loaded %s (frame %llu)%s\n", path.c_str(), static_cast<unsigned long long>(timing.frames()),
                            other ? " (a save from another version of the game, or from before saves said theirs: tried)" : "");
            } catch (const std::exception& e) {
                load_error = path + ": " + e.what();
                std::printf("spikeout: can't load %s\n", load_error.c_str());
            }
            if (recording.is_open()) {
                recording.close();
                std::printf("spikeout: not recording (a recording starts at power-on)\n");
            }
        }
    }
    // Network play: every board as the host had them (a game joined in
    // progress, or ours put back in step).
    if (networked && index < shared.linked.loaded.size() && !shared.linked.loaded[index].empty()) {
        try {
            m3::State s(std::move(shared.linked.loaded[index]));
            tools::board_state(s, c, timing, sound_state);
            loaded = true;
        } catch (const std::exception& e) {
            load_error = std::string("the host's state: ") + e.what();
            std::printf("spikeout: can't run on from %s\n", load_error.c_str());
        }
    }
    // One board a PC: this board's part, registered (set up at a meeting, when it's wanted: set_up_one_board).
    tools::one_board::Board part(c, bus, timing, index);
    part.inputs = shared.inputs;
    tools::one_board::Game* const one_board = shared.one_board_game.get();
    if (one_board) {
        std::lock_guard guard(shared.lock);
        shared.one_board_parts[index] = &part;
    }
    // (this part, and the board it is made of, kept until every game thread has stopped running: Shared::parts_kept.
    // Its turn finished first, so that none waits on it at a meeting meanwhile)
    bool turn_finished = false;
    {
        std::lock_guard guard(shared.parts_lock);
        ++shared.parts_kept;
    }
    struct PartsKept {
        Shared& shared;
        tools::Turns& turns;
        std::size_t index;
        bool& finished;
        ~PartsKept() {
            if (!finished) turns.finish(index), finished = true;
            std::unique_lock lock(shared.parts_lock);
            if (--shared.parts_kept == 0) shared.parts_left.notify_all();
            else shared.parts_left.wait(lock, [this] { return shared.parts_kept == 0; });
        }
    } parts_kept{shared, turns, index, turn_finished};
    const bool goes = one_board && index != shown; // (handed over at shared.one_board_frame, if it comes)
    tools::net_frame::AutoBoard& auto_board = *shared.auto_board; // (Auto: this game's)
    m3::TilegenRenderer tilegen;
    m3::Real3dRenderer real3d;
    real3d.set_fog_over_nothing(shared.fog_over_nothing);
    std::vector<uint32_t> screen(kWidth * kHeight);

    using clock = std::chrono::steady_clock;
    auto start = clock::now();
    uint64_t paced_from = timing.frames(); // frame count at `start` (a save state's, loaded)
    static const bool meet_timing = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr; // (its reports, below)
    double meet_ms = 0, pass_ms = 0, side_ms_before = 0;
    // Tests: SPIKEOUT_FRAME_SPLIT=1 prints every 300 frames the shown board's frame in parts, as a slow PC's would be
    // measured (docs/slow-players.md, step 1): the 2D drawn line by line as it runs, the GPU frame built, the wait for
    // the pace, the rest (the game's logic, the sound and link boards, side runs); the window's thread its own (the GPU
    // frame drawn and shown, gpu_split).
    static const bool split_on = std::getenv("SPIKEOUT_FRAME_SPLIT") != nullptr;
    double split_2d_ms = 0, split_build_ms = 0, split_pace_ms = 0, split_frame_ms = 0;
    auto split_last = clock::now();
    // Frame skip (network play, the shown board: tools/frame_skip.hpp, by this PC's own work a frame): whether the last
    // frame was paced (measured: a rollback's quiet re-runs aren't), and this frame left undrawn
    tools::FrameSkip frame_skip;
    tools::net_frame::SlowPlay slow_play; // (step 7: too slow for the room in play: stepping aside)
    bool paced_known = false, skip_this = false;
    double draw_ms = 0; // (frame skip: this frame's drawing, the wall clock: the 2D lines, the GPU frame built)
    timing.on_display_line = [&](uint32_t line) {
        if (line == 0 && shared.spectating && shared.watched != shown) { // (a spectator's view changed: from this frame)
            shown = shared.watched;
            const bool now = index == shown;
            came_into_view = now && !pictured;
            pictured = now;
        }
        if (pictured && !(shared.catching_up && !shared.watching) && !shared.to_seat && !skip_this && !(shared.rollback && shared.rollback->quiet(index, timing.frames() + 1))) { // (a board not shown needn't draw its 2D: the game never reads it back)
            const auto drawing = clock::now();
            if (line == 0) tilegen.begin_frame();
            tilegen.draw_line(bus, static_cast<int>(line));
            const double drawn = std::chrono::duration<double, std::milli>(clock::now() - drawing).count();
            draw_ms += drawn;
            if (split_on) split_2d_ms += drawn;
        }
        if (linked && line % kTurnLines == kTurnLines - 1) {
            bus.netboard().sync(c.cycles());
            const auto met = meet_timing ? clock::now() : clock::time_point{};
            // (the other cabinets' side runs waiting for their players' buttons in it: not this PC's work either. Counted
            // as work, a far room without rollback (the side runs waiting ~5 ms a frame for a 140 ms player's buttons)
            // made a fast PC "22.7 ms a frame": it stepped aside, and watched for good, the internet case oneboard,
            // 2026-12-05. held_wait_seconds is this thread's alone)
            const bool staying = one_board && part.cabinets; // (the board whose side runs wait: the others' threads only read)
            const double held_before = staying ? one_board->held_wait_seconds() : 0.0;
            tools::one_board::Game::meet(part, line); // (--net-one-board: the other cabinet's blocks due)
            const double held_ms = staying ? 1000 * (one_board->held_wait_seconds() - held_before) : 0.0;
            const auto passing = clock::now();
            turns.pass(index, !(one_board && shared.one_board_frame != ~0ull)); // (a board running its frame, every board here: spun on a while at the meeting)
            const double waited = std::chrono::duration<double, std::milli>(clock::now() - passing).count();
            auto_board.wait(index, waited + held_ms); // (Auto: not this board's work)
            if (meet_timing) // (SPIKEOUT_NET_DEBUG: the module's link runs at the meetings, and the meetings' waits)
                meet_ms += std::chrono::duration<double, std::milli>(passing - met).count(), pass_ms += waited;
            if (shared.rollback && shared.rollback->rewind(index)) throw tools::rollback::Rewound{}; // (gone back, with the others)
        }
    };
    // Board 0 paces them all to the Model 3's refresh: it holds each finished
    // frame until it is due, so frames reach the window evenly spaced however
    // long each took to run. (Tab runs free; after it, or the menu, pacing
    // starts again from there.)
    bool repace = false;
    // (how smoothly the shown board runs: tools/speed_report.hpp, the same as gamerun --pace; each paced frame after its
    // wait, a stall too; Tab, catching up and the menu start it again)
    tools::SpeedReport speed;
    // (a frame over a second late in a network game: a problem bundle, tools/problem_report.hpp)
    speed.on_gap = [&shared](double gap) { // (a network game's numbers: the shown board's frames)
        if (!shared.netplay) return;
        ++shared.net_frames;
        if (gap > tools::SpeedReport::kStutter * 1000.0 / recomp::FrameTiming::kRefreshHz) ++shared.net_stutters;
        const auto ms = static_cast<int64_t>(gap);
        for (int64_t w = shared.net_worst_ms.load(); ms > w && !shared.net_worst_ms.compare_exchange_weak(w, ms);) {}
    };
    speed.on_long_gap(tools::problems::kStallMs, [&shared](uint64_t frame, double ms) {
        if (shared.netplay && shared.problems)
            shared.problems->note("stall", "a frame " + std::to_string(static_cast<long long>(ms)) + " ms late", frame);
    });
    bool paced_last = false; // (this board shown at its last frame's end)
    auto pace_now = [&] {
        if (index != shown) return void(paced_last = false);
        // (shown again after a while out of view (a spectator's switch, issue 18): its pacing and its measure start
        // again from here, or the time it was away counted as one frame that late: 806 s "stalls" in a report)
        if (!paced_last) paced_last = true, repace = true;
        // (a spectator from a game's start: its first frames wait for the inputs to come kWatchLag frames behind the
        // players' (about 2 s, by design): not a stall, and not a problem bundle at every watch)
        if (shared.spectating && timing.frames() <= 2) repace = true;
        shared.shown_frame = timing.frames();
        if (shared.watchdog) shared.watchdog->beat_here(); // (the hang watchdog: the shown board's thread, finishing a frame)
        // (tests, tools/problem_report.hpp: SPIKEOUT_TEST_HANG=FRAME:SECONDS stands this thread still that long at that
        // frame of a network game (a hang over 10 s); SPIKEOUT_TEST_STALL=FRAME:MS one frame that late (a stall), once each)
        if (shared.netplay) {
            static auto test_wait = [](const char* name) -> std::pair<uint64_t, uint64_t> {
                const char* v = std::getenv(name);
                if (!v) return {~0ull, 0};
                char* end = nullptr;
                const uint64_t at = std::strtoull(v, &end, 10);
                return {at, end && *end == ':' ? std::strtoull(end + 1, nullptr, 10) : 0};
            };
            static const auto hang = test_wait("SPIKEOUT_TEST_HANG"), stall = test_wait("SPIKEOUT_TEST_STALL");
            static std::atomic<bool> hung{false}, stalled{false};
            if (timing.frames() >= hang.first && !hung.exchange(true)) std::this_thread::sleep_for(std::chrono::seconds(hang.second));
            if (timing.frames() >= stall.first && !stalled.exchange(true)) std::this_thread::sleep_for(std::chrono::milliseconds(stall.second));
        }
        // (catching up: run on from a state, behind the others; and on to our seat's frame: tools/net_frame.hpp)
        const bool to_seat = shared.netplay && tools::net_frame::behind_own_seat(*shared.netplay, timing.frames());
        if (index == shown) shared.to_seat = to_seat;
        if (shared.fast || shared.catching_up || to_seat || repace) {
            start = clock::now();
            paced_from = timing.frames();
            repace = shared.fast || shared.catching_up || to_seat;
            speed.frame_end(timing.frames(), true);
            return;
        }
        // Rollback's time sync: ahead of another player by more than a few frames (as their inputs show): this frame
        // a little later (more the further ahead: the game at 50-95% until they are close); well behind the one furthest on:
        // a little sooner (the game at up to 110%), or, far behind, not held to the pace (catching up after a stall).
        // Without it a machine runs on ahead of a slower or stalled one
        // as far as the window, and every input of the other's then takes it back that far.
        if (shared.rollback && shared.netplay) {
            const auto lead = shared.netplay->lead(shown);
            // (the timeline, once a second: the lead it goes by, and what it did since: a slow player slowing everyone)
            if (timing.frames() % 57 == 0) {
                static uint64_t slowed_was = 0, sooner_was = 0, free_was = 0;
                const uint64_t slowed = shared.sync_slowed, sooner = shared.sync_sooner, unpaced = shared.sync_free;
                net::events::add(net::events::Kind::sync, 0xFF, 0xFF, static_cast<uint64_t>(std::max<int64_t>(0, lead.ahead)),
                                 static_cast<uint64_t>(std::max<int64_t>(0, lead.behind)),
                                 "slowed " + std::to_string(slowed - slowed_was) + " sooner " + std::to_string(sooner - sooner_was) +
                                     " unpaced " + std::to_string(unpaced - free_was));
                slowed_was = slowed, sooner_was = sooner, free_was = unpaced;
            }
            if (std::getenv("SPIKEOUT_NET_DEBUG") && timing.frames() % 30 == 0) // (SPIKEOUT_NET_DEBUG: the lead it goes by)
                std::printf("spikeout: frame %llu: ahead %lld, behind %lld\n", static_cast<unsigned long long>(timing.frames()),
                            static_cast<long long>(lead.ahead), static_cast<long long>(lead.behind));
            // (behind: this frame a little earlier, a fiftieth of a frame for each frame beyond, up to a tenth (the game's
            // sound commands come that much faster: run unpaced, the music raced); far behind (a stall): unpaced)
            static tools::TimeSync sync; // (the rule: tools/netplay.hpp; gamerun --pace the same)
            const auto step = sync.step(lead.ahead, lead.behind);
            if (step.free) {
                ++shared.sync_free;
                paced_known = true; // (frame skip: measured)
                start = clock::now();
                paced_from = timing.frames();
                speed.frame_end(timing.frames()); // (unpaced, far behind: a stall, counted)
                return;
            }
            if (step.sooner) ++shared.sync_sooner;
            if (step.slowed) ++shared.sync_slowed;
            if (step.later != 0)
                start += std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(step.later / recomp::FrameTiming::kRefreshHz));
            // (every board's state wanted, at a frame whose inputs are all in (Shared::capture_armed): each frame 0.3 of
            // one later, the far players' inputs coming up to the game: ~0.3 s at 77% for one 70 ms away)
            if (shared.capture_armed)
                start += std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(0.3 / recomp::FrameTiming::kRefreshHz));
        }
        auto due = start + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(
                                     static_cast<double>(timing.frames() - paced_from) / recomp::FrameTiming::kRefreshHz));
        auto now = clock::now();
        paced_known = true; // (frame skip: measured)
        if (shared.spectating && shared.inputs) { // (a spectator: a late frame kept as lag, not caught up: tools::WatchPace)
            const double moved = tools::WatchPace::shift(std::chrono::duration<double>(now - due).count(),
                                                         tools::WatchPace::spare(*shared.inputs, shared.boards, timing.frames()));
            if (moved != 0) {
                const auto by = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(moved));
                start += by, due += by;
            }
        }
        if (now - due > std::chrono::milliseconds(250)) { // too far behind: don't try to catch up
            start = now;
            paced_from = timing.frames();
            speed.frame_end(timing.frames()); // (a stall: counted)
            return;
        }
        // Waited out busy (yielding): a thread that sleeps most of each frame
        // lets the CPU clock its core down (Windows' balanced power plan),
        // and one frame in twenty then ran 15-27 ms instead of 5, showing as
        // a hitch. --sleep-pacing sleeps (saves power; sleeping also wakes up
        // to a millisecond or two late, so the last of it is waited out).
        shared.next_due = std::chrono::duration_cast<std::chrono::nanoseconds>(due.time_since_epoch()).count();
        if (shared.netplay) shared.netplay->frame_due(timing.frames(), due); // (the room timing plan: lateness measured against it)
        if (shared.sleep_pacing && due - now > std::chrono::milliseconds(2))
            std::this_thread::sleep_until(due - std::chrono::milliseconds(2));
        while (clock::now() < due) std::this_thread::yield();
        speed.frame_end(timing.frames());
        // (SPIKEOUT_NET_DEBUG: a long wait here said, with the time sync's view: a frame held back)
        static const bool pace_debug = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr;
        if (pace_debug && due - now > std::chrono::milliseconds(200) && shared.netplay) {
            const auto lead = shared.netplay->lead(shown);
            std::printf("spikeout: frame %llu paced %.0f ms (ahead %lld, behind %lld)\n", static_cast<unsigned long long>(timing.frames()),
                        std::chrono::duration<double, std::milli>(due - now).count(), static_cast<long long>(lead.ahead),
                        static_cast<long long>(lead.behind));
        }
    };
    // (frame skip's measure, tools/frame_skip.hpp: the wall clock from one pace's end to the next's start, less the wait
    // for the other players' inputs in it (read_inputs, below): this PC's own time for the frame)
    auto after_pace = clock::now();
    double inputs_waited_ms = 0, frame_work_ms = 0, frame_ran_ms = 0;
    auto pace = [&] { // (timed for SPIKEOUT_FRAME_SPLIT: the frame's spare time, what a slower PC would use up first)
        const auto waiting = clock::now();
        frame_work_ms = std::chrono::duration<double, std::milli>(waiting - after_pace).count() - inputs_waited_ms;
        inputs_waited_ms = 0;
        pace_now();
        after_pace = clock::now();
        if (split_on && index == shown) split_pace_ms += std::chrono::duration<double, std::milli>(after_pace - waiting).count();
    };
    m3::Real3dSceneBuilder builder;
    m3::games::SpikeoutCamera game_camera;
    m3::games::SpikeoutModels model_names; // which models make one animation (smooth motion)
    model_names.load(roms);
    builder.set_model_nodes(model_names.nodes());
    builder.set_fog_over_nothing(shared.fog_over_nothing);
    m3::WideLayer wide_bottom, wide_top;
    std::vector<uint32_t> no_hud; // (Widescreen HUD: the picture above the 3D without it)
    Shared::GpuFrame gpu_frame;
    int built_extend = 0;  // the widescreen extension the last frame was made with (asked for)
    uint64_t rebuilt = 0;  // frames made again, paused (GpuFrame::version)
    // The frame for the window: its scene and 2D layers (widescreen: made as wide).
    auto build_gpu_frame = [&] {
        built_extend = shared.extend;
        builder.set_extend(built_extend);
        // (the HUD as the 2D was drawn: the tile generator's shift was set with its extension, a frame ago)
        builder.set_hud_viewport(m3::games::kRadarViewport, m3::games::kRadarPriority,
                                 tilegen.extend() == built_extend ? tilegen.hud_shift() : 0);
        model_names.refresh(bus.ram());
        builder.build(bus.real3d(), gpu_frame.scene);
        model_names.tag(gpu_frame.scene);
        game_camera.read(bus.ram(), gpu_frame.scene); // (smooth motion's camera)
        gpu_frame.extend = builder.extend();
        gpu_frame.bottom.assign(tilegen.bottom().begin(), tilegen.bottom().end());
        gpu_frame.top.assign(tilegen.top().begin(), tilegen.top().end());
        if (gpu_frame.extend > 0) {
            const bool drawn = tilegen.extend() == gpu_frame.extend; // the tile generator's own sides
            wide_bottom.build(tilegen.bottom(), drawn ? tilegen.bottom_side() : std::span<const uint32_t>(),
                              gpu_frame.extend, gpu_frame.bottom_wide, false,
                              drawn ? tilegen.bottom_own() : std::span<const uint32_t>(),
                              drawn ? tilegen.bottom_real() : std::span<const uint8_t>());
            wide_top.build(drawn ? m3::WideLayer::without_hud(tilegen.top(), tilegen.hud_home(), tilegen.hud_under(), no_hud) : tilegen.top(),
                           drawn ? tilegen.top_side() : std::span<const uint32_t>(), gpu_frame.extend,
                           gpu_frame.top_wide, true, drawn ? tilegen.top_own() : std::span<const uint32_t>(),
                           drawn ? tilegen.top_real() : std::span<const uint8_t>());
            if (drawn) m3::WideLayer::put_hud(gpu_frame.top_wide, tilegen.hud()); // (Widescreen HUD)
        }
        tilegen.set_extend(gpu_frame.extend);
        tilegen.set_hud_shift(std::min(shared.hud_by.load(), gpu_frame.extend));
        {
            const std::vector<uint32_t>& above = gpu_frame.extend > 0 ? gpu_frame.top_wide : gpu_frame.top;
            gpu_frame.covered = !above.empty() && std::all_of(above.begin(), above.end(), [](uint32_t p) { return (p >> 24) != 0; });
        }
        gpu_frame.number = timing.frames();
        gpu_frame.version = rebuilt;
        gpu_frame.tile_control = bus.tile_reg(0x20);
        for (uint32_t n = 0; n < 4; ++n) gpu_frame.tile_scroll[n] = bus.tile_reg(0x60 + 4 * n);
    };
    bool textures_whole = true; // the next frame sends all of texture RAM
    bool inputs_started = false; // (network play: the frames before the first, with an input delay, set to none)
    // Tests: SPIKEOUT_NET_DEBUG=1 prints, every 300 frames, how long the
    // shown board's frames took to run (from the end of one frame's waits
    // to the end of the next frame), and its waits for the inputs.
    static const bool timing_debug = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr;
    auto run_started = clock::now(), frame_ended = clock::now();
    double run_ms = 0, input_ms = 0, frame_ms = 0, end_ms = 0;
    timing.on_frame_end = [&] {
        // (rollback: a frame run again after going back, drawn and heard nothing: shown and heard the first time)
        const bool quiet = shared.rollback && shared.rollback->quiet(index, timing.frames());
        // (and catching up with the others, run on from a state: nobody looks; the sound still plays, so the music goes on)
        // (watching: shown, catching up unpaced all the same, so its seat comes as soon as this PC is fast enough)
        const bool unseen = quiet || (shared.catching_up && !shared.watching) || shared.to_seat; // (and on to our cabinet's frame: still the loading screen)
        bool paced_after = false; // (a picture: held after it is shown, below)
        // (tests: SPIKEOUT_EARLY_INPUTS=1, the old order: the picture held before it is shown, the inputs read after it)
        static const bool early_inputs = std::getenv("SPIKEOUT_EARLY_INPUTS") != nullptr;
        tools::one_board::Game::end_frame(part); // (one board: the other cabinet's frame ends with this board's)
        if (networked && index == shown && !quiet) tools::net_frame::test_slow_play(timing.frames()); // (tests: SPIKEOUT_TEST_PLAY_MS)
        const double ran_ms = std::chrono::duration<double, std::milli>(clock::now() - run_started).count();
        auto_board.frame_end(index, ran_ms); // (Auto)
        // (frame skip's measure, below: the frame's run as this PC's own work, the busiest board's, not this board's run
        // with its waits at the meetings, where the others wait for the other players' inputs: an every-board joiner with
        // no rollback, a host at delay 0 with it, waited ~13 ms of its 17 there, frame skip on for good, 2026-11-29)
        frame_ran_ms = ran_ms;
        // (One board, Auto: tools/net_frame.hpp's AutoBoard, below, as gamerun --net-auto-board)
        // (a spectator on one board switching players: every other cabinet whole first, from their backups; set up
        // again around the new one once the module is gone, in the turns' meeting)
        if (one_board && index == shown && shared.switch_to != ~std::size_t{0} && !shared.switch_started &&
            shared.one_board_frame != ~0ull) {
            shared.switch_started = true;
            shared.switch_started_at = std::chrono::steady_clock::now();
            std::printf("spikeout: switching to seat %zu: every cabinet whole here first (from their backups)\n",
                        shared.switch_to.load() + 1);
            tools::one_board::Game::keep_whole(part), shared.one_board_back = true;
        }
        if (one_board && index == shown && shared.one_board == Shared::OneBoard::automatic) { // (tools/net_frame.hpp, AutoBoard)
            const bool switched = shared.one_board_frame != ~0ull;
            const bool timed = switched ? tools::one_board::Game::on_side_runs(part) : !shared.one_board_wanted;
            double ms = 0;
            const auto verdict = auto_board.decide(timing.frames(), switched, timed, shared.fast || shared.catching_up || shared.to_seat, ms);
            tools::net_frame::auto_board_said(verdict, ms, auto_board.every_board_ms(), "spikeout");
            if (verdict == tools::net_frame::AutoBoard::Verdict::one_board) shared.one_board_wanted = true;
            if (verdict == tools::net_frame::AutoBoard::Verdict::every_board_again)
                tools::one_board::Game::keep_whole(part), shared.one_board_back = true;
        }
        // (each board's state: every 300 frames with detailed logging; in network play every minute anyway (the owner,
        // 2026-11-12: a report's log should say what each board was doing without detailed logging: one board's and a
        // spectator's above all)
        // (the game's stage, for the room's listing: the shown board's, once a second)
        if (networked && index == shown && timing.frames() % 60 == 0) {
            shared.room_stage = stage_of(bus), shared.room_area = area_of(bus);
            if (const uint8_t a = shared.room_area.load(); a > 0 && a <= 128) shared.areas_seen[(a - 1) / 64] |= 1ull << ((a - 1) % 64);
            if (bus.read8(0x10400A) == 7 && bus.read8(0x10402C) < 32) shared.stage_ids_seen |= 1u << bus.read8(0x10402C);
        }
        if (networked && index == 0 && timing.frames() % 60 == 0) { // (the room's difficulty: the master cabinet's setting)
            const tools::ArcadeSettings arcade{bus.eeprom().words()};
            const int d = arcade.valid() ? arcade.difficulty() : -1;
            shared.room_difficulty = static_cast<uint8_t>(d >= 0 && d < 5 ? d + 1 : 0);
        }
        const uint64_t board_every = timing_debug ? 300 : networked ? 3600 : 0;
        if (board_every && timing.frames() % board_every == 0 && !(shared.rollback && shared.rollback->quiet(index, timing.frames()))) {
            const uint32_t logic = bus.read32(0x1000A8);
            static thread_local uint32_t logic_before2 = 0;
            const bool side = one_board && shared.one_board_frame != ~0ull && index != shown;
            std::printf("spikeout: board %zu at %llu: game logic +%u; inputs %02x %02x %02x %02x; %s%s%s\n", index,
                        static_cast<unsigned long long>(timing.frames()), logic - logic_before2, bus.inputs.bank0, bus.inputs.bank1,
                        bus.inputs.controls, bus.inputs.controls2, bus.netboard().describe().c_str(), index == shown ? "; shown" : "",
                        side ? "; on side runs (one board)" : "");
            logic_before2 = logic;
            std::fflush(stdout);
        }
        // (tests: SPIKEOUT_TEST_WATCH_TEXT=STRING, every 30 frames this board's tile layers searched for it: the frame it
        // shows and goes, printed, as gamerun --watch-text (one reader, tools::tile_text_row): issues 22 and 24's
        // "Communication error" on a window's own screens)
        if (static const char* watch = std::getenv("SPIKEOUT_TEST_WATCH_TEXT"); watch && *watch && timing.frames() % 30 == 0) {
            static thread_local bool seen = false;
            const std::string row = tools::tile_text_row(bus.tile_ram(), watch);
            if (!row.empty() != seen) {
                seen = !row.empty();
                std::printf("watch-text: board %zu frame %llu: %s%s\n", index, static_cast<unsigned long long>(timing.frames()),
                            seen ? "shown: " : "gone", seen ? row.c_str() : "");
                std::fflush(stdout);
            }
        }
        if (timing_debug && index == shown) {
            const auto now = clock::now();
            run_ms += std::chrono::duration<double, std::milli>(now - run_started).count();
            frame_ms += std::chrono::duration<double, std::milli>(now - frame_ended).count();
            frame_ended = now;
            if (timing.frames() % 300 == 0) {
                // (and the game's own logic counter: 300 more a 300 frames at full speed; docs/fidelity.md)
                const uint32_t logic = bus.read32(0x1000A8);
                static thread_local uint32_t logic_before = 0;
                const double side_ms = part.cabinets ? 1000 * part.cabinets->whole_seconds() - side_ms_before : 0;
                side_ms_before += side_ms;
                std::printf("spikeout: board %zu, frames to %llu: %.2f ms a frame (%.2f running, %.2f its end, %.2f waiting for "
                            "inputs; of the running %.2f side runs, %.2f at meetings, %.2f waiting at them), game logic +%u\n",
                            index, static_cast<unsigned long long>(timing.frames()), frame_ms / 300, run_ms / 300, end_ms / 300,
                            input_ms / 300, side_ms / 300, meet_ms / 300, pass_ms / 300, logic - logic_before);
                meet_ms = pass_ms = 0;
                logic_before = logic;
                if (shared.sound)
                    if (const auto m = shared.sound->music_now())
                        std::printf("spikeout: board %zu at %llu: music %s %06x-%06x at %06x, volume %02x %02x\n", index,
                                    static_cast<unsigned long long>(timing.frames()), m->playing ? "playing" : "stopped", m->start,
                                    m->end, m->pos, m->volume_left, m->volume_right);
                std::fflush(stdout);
                run_ms = input_ms = frame_ms = end_ms = 0;
            }
        }
        if (came_into_view) textures_whole = true, came_into_view = false; // (a spectator's: another board's textures before)
        if (unseen) {
            textures_whole = true; // (texture RAM put back as it was: the GPU takes it afresh)
            // (catching up: not paced, but the pacing's start kept current: else the first frame after waited out, at
            // the game's speed, every frame caught up (13-21 s after a join over the internet, everyone held))
            if (shared.catching_up || shared.to_seat) pace();
        } else if (!pictured) {
            pace(); // (no picture: another player's board)
        } else if (skip_this) {
            pace(); // (frame skip: this frame left undrawn, its texture rows kept for the next one drawn)
        } else if (shared.gpu_3d && index == shown) { // the scene and layers for the window to draw
            const m3::Real3d& mem = bus.real3d();
            const auto building = clock::now();
            build_gpu_frame();
            // (tests: SPIKEOUT_TEST_DRAW_MS=N[@UNTIL[:M]], each drawn frame N ms longer (to frame UNTIL, M ms from there), as
            // a PC slow to draw: frame skip's test; @UNTIL:M, one that gets a little faster: its trial's)
            static const char* test_draw = std::getenv("SPIKEOUT_TEST_DRAW_MS");
            static const long test_draw_ms = test_draw ? std::atol(test_draw) : 0;
            static const char* test_draw_at = test_draw ? std::strchr(test_draw, '@') : nullptr;
            static const uint64_t test_draw_until = test_draw_at ? std::strtoull(test_draw_at + 1, nullptr, 0) : ~0ull;
            static const long test_draw_after = test_draw_at && std::strchr(test_draw_at, ':') ? std::atol(std::strchr(test_draw_at, ':') + 1) : 0;
            if (const long ms = timing.frames() < test_draw_until ? test_draw_ms : test_draw_after; ms > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            if (split_on) split_build_ms += std::chrono::duration<double, std::milli>(clock::now() - building).count();
            // The texture RAM rows written since the last frame, copied for
            // the window (all of them the first time, or after the software 3D).
            std::vector<Shared::TextureRows> rows;
            {
                auto runs = bus.real3d().take_written_rows();
                if (textures_whole) runs.assign(1, {0u, m3::Real3d::kTextureHeight});
                textures_whole = false;
                for (const auto& [first, count] : runs) {
                    const auto from = mem.texture_ram().begin() + static_cast<std::ptrdiff_t>(size_t{first} * m3::Real3d::kTextureWidth);
                    rows.push_back({first, count, std::vector<uint16_t>(from, from + static_cast<std::ptrdiff_t>(size_t{count} * m3::Real3d::kTextureWidth))});
                }
            }
            draw_ms += std::chrono::duration<double, std::milli>(clock::now() - building).count(); // (frame skip; SPIKEOUT_TEST_DRAW_MS's sleep too: drawing slowly)
            if (early_inputs) pace(); else paced_after = true;
            std::lock_guard<std::mutex> guard(shared.lock);
            std::swap(shared.gpu_frame, gpu_frame);
            for (auto& r : rows) shared.texture_rows.push_back(std::move(r));
            out.frame_number = timing.frames();
        } else {
            const auto drawing = clock::now();
            real3d.set_quads(shared.quads);
            real3d.render(bus.real3d());
            tilegen.composite(screen, real3d.image());
            draw_ms += std::chrono::duration<double, std::milli>(clock::now() - drawing).count();
            textures_whole = true; // (the GPU, if turned on again, takes texture RAM afresh)
            if (early_inputs) pace(); else paced_after = true;
            std::lock_guard<std::mutex> guard(shared.lock);
            out.frame.swap(screen);
            out.frame_number = timing.frames();
        }
        if (pictured && !unseen && !skip_this) { // (network play: only the shown board; another's frame would wake the window for nothing to show)
            {
                std::lock_guard<std::mutex> guard(shared.lock);
                ++shared.frames_done;
            }
            shared.frame_done.notify_one();
        }
        // A frame with a picture: shown as soon as it is made (above), then held here until the next is due, its
        // inputs read by the window just before (Shared::next_due): as Supermodel, the pad read, the frame run and
        // its picture shown at once. (It was held before it was shown, its inputs read after: 1.5 frames later.)
        // The sound's commands still go at the frame's time, as before.
        if (paced_after) pace();
        // Frame skip (network play, the shown board; tools/frame_skip.hpp, docs/slow-players.md step 6): from this PC's
        // work for the frame and its drawing, and whether leaving drawing out helped, whether the next is drawn. Catching up
        // and on to our seat: nothing drawn anyway, started afresh. A rollback's quiet re-runs aren't paced: no measure.
        if (networked && index == shown) {
            // (nor in a room's start, its first AutoBoard::kAfterBoot frames, as Auto: the game boots there (its loads, and
            // with linked cabinets its network test, ~90 frames of ~20 ms on the owner's PC, four boards each spinning on
            // the network board's busy bit), the boot screen shown, nobody playing; frame skip came on there on the
            // owner's fast PC, 2026-11-28)
            if (shared.catching_up || shared.to_seat || timing.frames() < tools::net_frame::AutoBoard::kAfterBoot) {
                frame_skip.reset();
            } else if (paced_known) {
                // (its work: from the last pace to this one, the wait for the others' inputs off (pace, above); its drawing)
                if (static const bool dbg = std::getenv("FRAME_SKIP_DEBUG") != nullptr; dbg && timing.frames() % 10 < 2) // (tests: its parts)
                    std::printf("frame skip measure: frame %llu: work %.2f ms (the run %.2f of it, the busiest board's own %.2f), "
                                "drawing %.2f; skipped %d\n",
                                static_cast<unsigned long long>(timing.frames()), frame_work_ms, frame_ran_ms,
                                auto_board.busiest_last_ms(), draw_ms, skip_this ? 1 : 0);
                using Change = tools::FrameSkip::Change;
                // (this PC's own: the run's part taken as the busiest board's own work (its run less its meetings'
                // waits, AutoBoard's), the rest of the frame (its end, drawing) as measured)
                const double own_ms = std::max(0.0, frame_work_ms - frame_ran_ms) + auto_board.busiest_last_ms();
                const Change change = frame_skip.frame_end(own_ms, draw_ms, skip_this);
                switch (change) {
                case Change::none: break;
                case Change::on:
                    std::printf("spikeout: frame skip on at frame %llu (this PC's work %.1f ms a frame on average, %.1f of it drawing; "
                                "%llu frames skipped so far; tried without again in %llu frames)\n",
                                static_cast<unsigned long long>(timing.frames()), frame_skip.average_ms(), frame_skip.draw_ms(),
                                static_cast<unsigned long long>(frame_skip.skipped()),
                                static_cast<unsigned long long>(frame_skip.next_trial_in()));
                    break;
                case Change::off:
                    std::printf("spikeout: frame skip off at frame %llu (this PC's work %.1f ms a frame on average; %llu frames "
                                "skipped so far)\n",
                                static_cast<unsigned long long>(timing.frames()), frame_skip.average_ms(),
                                static_cast<unsigned long long>(frame_skip.skipped()));
                    break;
                case Change::off_no_help:
                    std::printf("spikeout: frame skip off at frame %llu: it didn't help (%.1f ms a frame saved, %.1f ms of drawing "
                                "left out a frame; the time goes elsewhere); not tried again for %llu frames\n",
                                static_cast<unsigned long long>(timing.frames()), frame_skip.saved_ms(), frame_skip.draw_ms() / 2,
                                static_cast<unsigned long long>(frame_skip.retry_in()));
                    break;
                case Change::trial:
                    std::printf("spikeout: frame skip off at frame %llu for a trial: every frame drawn again, to see if this PC "
                                "keeps up now\n",
                                static_cast<unsigned long long>(timing.frames()));
                    break;
                case Change::kept_off:
                    std::printf("spikeout: frame skip stays off at frame %llu: every frame drawn keeps up (%.1f ms a frame on "
                                "average)\n",
                                static_cast<unsigned long long>(timing.frames()), frame_skip.average_ms());
                    break;
                }
                if (change != Change::none) std::fflush(stdout);
            }
            // (a report's history: the frame's work and drawing, watching too; one board: the shown board's own work)
            if (paced_known || (shared.watching && !quiet))
                tools::history::frames().add(std::max(0.0, frame_work_ms - frame_ran_ms) +
                                                 (shared.one_board_frame.load() != ~0ull ? auto_board.last_work_ms(shown) : auto_board.busiest_last_ms()),
                                             draw_ms);
            paced_known = false;
            static const bool no_skip = std::getenv("SPIKEOUT_NO_FRAME_SKIP") != nullptr; // (tests: measured, never skipped)
            skip_this = frame_skip.skip_next() && !unseen && !no_skip;
            shared.frame_skip = frame_skip.on();
        }
        if (!networked && index == shown && paced_known) { // (a game alone: the frame's work and drawing, for its reports)
            tools::solo::frames().add(frame_work_ms, draw_ms);
            paced_known = false;
        }
        if (!networked && index == shown && (frame_skip.on() || skip_this || shared.frame_skip)) {
            // (out of network play again (the room left, single play going on): frame skip off, every frame drawn. Only
            // network play set these, so they stayed as the room left them: "FRAME SKIP" shown in single play, and every
            // other frame undrawn there if it was on, the owner's windows, 2026-11-28)
            frame_skip.reset();
            skip_this = false;
            shared.frame_skip = false;
            std::printf("spikeout: frame skip off at frame %llu: out of network play (every frame drawn)\n",
                        static_cast<unsigned long long>(timing.frames()));
            std::fflush(stdout);
        }
        draw_ms = 0;
        if (split_on && index == shown) { // (SPIKEOUT_FRAME_SPLIT: every 300 frames, a frame's parts on average)
            const auto now = clock::now();
            split_frame_ms += std::chrono::duration<double, std::milli>(now - split_last).count();
            split_last = now;
            if (timing.frames() % 300 == 0) {
                const double n = 300, rest = (split_frame_ms - split_2d_ms - split_build_ms - split_pace_ms) / n;
                std::printf("frame split: board %zu, frames to %llu: %.2f ms a frame = 2D %.2f + GPU frame built %.2f + the rest "
                            "(logic, sound, link, side runs) %.2f + waiting for the pace %.2f; window thread %s%s\n",
                            index, static_cast<unsigned long long>(timing.frames()), split_frame_ms / n, split_2d_ms / n,
                            split_build_ms / n, rest, split_pace_ms / n, shared.gpu_split_line().c_str(),
                            unseen ? " (not shown: catching up)" : "");
                std::fflush(stdout);
                split_2d_ms = split_build_ms = split_pace_ms = split_frame_ms = 0;
            }
        }
        if (shared.sound && index == shown && !quiet) shared.sound->send(bus.midi_out());
        else bus.midi_out().clear();
        if (linked && timing.frames() < tools::kLinkSettingFrames) bus.write8(tools::kLinkSettingAddr, link_setting);
        // The menu: held here, between frames, until it closes. The picture
        // shape changed meanwhile: this frame made again for it (its 3D from
        // the Real3D's memory as it is, its 2D drawn again from the layers as
        // they are).
        while (shared.paused && !networked && !shared.direct && !shared.quit) { // (network play goes on: the others play)
            repace = true;
            const int extend_wanted = shared.extend;
            const int hud_wanted = std::min(shared.hud_by.load(), extend_wanted);
            if (shared.gpu_3d && index == shown &&
                (extend_wanted != built_extend || extend_wanted != tilegen.extend() || hud_wanted != tilegen.hud_shift())) {
                // (the 2D drawn again for it too, its sides and the HUD (Widescreen HUD turned on or off) where they
                // now go: the layers as the frame left them)
                tilegen.set_extend(extend_wanted);
                tilegen.set_hud_shift(hud_wanted);
                tilegen.redraw(bus);
                build_gpu_frame();
                gpu_frame.version = ++rebuilt;
                std::lock_guard<std::mutex> guard(shared.lock);
                std::swap(shared.gpu_frame, gpu_frame);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (networked) { // this player's inputs in (and out), then every board's for the next frame from the table
            const uint64_t frame = timing.frames();
            if (index == shown && tools::net_frame::hold_alone(shared.netplay->session(), frame, [&] { return shared.quit.load(); }, "spikeout"))
                repace = true;
            // Every board's state, asked for: saved at the end of a frame
            // every board is yet to finish (the last to save sends it: start_games).
            // One board a PC: another machine's shadow of this player's board wants its state at the end of this frame
            // (taken where a save state is, without the sound board; sent compressed, with its packets' counts).
            // This board's backup on every other machine now and then, for one board a PC's (any of them may run this
            // board on side runs): the pages changed since the last, or whole to a machine with none of it; packed and
            // sent off this thread (tools::backup).
            // (at the snapshot point; a shadow's request too: the backups first)
            // (the steps in tools/net_frame.hpp, shared with gamerun)
            const auto board_walk = [&](m3::State& st) { tools::board_state(st, c, timing, {}); };
            const auto backup_now = [&, board_walk](uint64_t at, const std::vector<uint8_t>& must = {}) {
                tools::net_frame::backup_now(*shared.netplay, shared.backups, shared.backup_bases, shared.boards, index, shared.ring, at, board_walk, must);
            };
            if (index == shown && shared.real_netboard &&
                tools::net_frame::backup_due(*shared.netplay, shared.backups, *shared.inputs, shared.rollback != nullptr, shared.boards, index, frame))
                c.request_snapshot([backup_now, frame](uint32_t) { backup_now(frame); });
            // (a player joining in progress: every machine's copies of the boards as at its seat's frame, as gamerun)
            if (shared.real_netboard) {
                if (index == shown)
                    tools::net_frame::JoinBases::own_frame_end(*shared.netplay, shared.boards, shown, frame, *shared.inputs,
                                                               shared.rollback.get(), shared.backups, shared.backup_bases, c, shared.ring, board_walk);
                else
                    tools::net_frame::JoinBases::board_frame_end(*shared.netplay, index, shown, frame, *shared.inputs, shared.rollback.get(),
                                                                 shared.boards, c, shared.ring, board_walk);
            }
            // Leaving (Shared::parting_wanted): the others told of a frame a little ahead; at its end, this board's state
            // to every one of them.
            if (index == shown && one_board && shared.parting_wanted && !shared.parting_frame) {
                shared.parting_frame = frame + tools::one_board::Game::kAskAhead;
                shared.netplay->session().announce_parting(shared.parting_frame);
                std::printf("spikeout: leaving after frame %llu\n", static_cast<unsigned long long>(shared.parting_frame));
            }
            // Too slow for the room in play (step 7, tools/net_frame.hpp SlowPlay): stepping aside, told a little ahead
            // (as leaving is), this board's state to the others at that frame's end; then watching, a joiner of our own
            // seat (catching up, shown), until this PC keeps up (CatchUp: the seat asked for again).
            if (index == shown && !shared.aside_frame) {
                auto& session = shared.netplay->session();
                const bool playing = !shared.spectating && !shared.catching_up && !shared.rollback_end.ending() && !shared.to_seat && session.seated() && !session.stepped_aside();
                const bool alone_now = one_board && shared.one_board_frame != ~0ull;
                const bool board_left = shared.one_board == Shared::OneBoard::automatic && !alone_now && !shared.one_board_wanted &&
                                        auto_board.may_switch();
                const double ran = alone_now ? auto_board.last_work_ms(shown) : auto_board.busiest_last_ms();
                const auto room = shared.netplay->room_frame(shown);
                if (slow_play.frame_end(frame, playing, ran, room ? std::optional<uint64_t>(room->game) : std::nullopt, board_left, session.room_signature(), "spikeout")) {
                    const uint64_t at = frame + std::max<uint64_t>(tools::one_board::Game::kAskAhead, shared.input_delay + 2);
                    if (shared.netplay->step_aside(shown, at)) {
                        shared.aside_frame = at;
                        std::printf("spikeout: stepping aside after frame %llu\n", static_cast<unsigned long long>(at));
                    }
                }
            }
            if (index == shown) {
                if (!shared.netplay->later_states.empty())
                    tools::net_frame::answer_later(*shared.netplay, shared.rollback.get(), frame, "spikeout", &shared.backups,
                                                   [&, board_walk](uint64_t at, const std::vector<uint8_t>& seats) {
                                                       return tools::net_frame::backup_now(*shared.netplay, shared.backups, shared.backup_bases,
                                                                                           shared.boards, index, shared.ring, at, board_walk, seats,
                                                                                           true).taken;
                                                   });
                if (tools::net_frame::later_state_again(*shared.netplay, frame)) // (a frame kept for later, run again: taken anew)
                    c.request_snapshot([&, board_walk, frame](uint32_t) {
                        tools::net_frame::later_state(*shared.netplay, frame, {}, shared.ring, index, board_walk, "spikeout", &shared.backups);
                    });
                const bool aside_now = shared.aside_frame && frame == shared.aside_frame; // (our board's state to all, as leaving)
                const bool parting = (shared.parting_frame && frame == shared.parting_frame) || aside_now;
                const std::vector<uint8_t> seats = tools::net_frame::board_requests(*shared.netplay, shared.boards, index, frame, parting);
                // (leaving with no machine wanting this board's state (every other runs every board): parted here, as
                // gamerun's leave_next. The run's end waited on the state's sending that never came: the window ran on
                // past its parting, its own inputs stopped there, and stood for good: net-window-cases w5, 2026-12-07)
                if (parting && !aside_now && seats.empty()) {
                    shared.parted = true;
                    if (shared.parting_ends_run) {
                        shared.quit = true;
                        if (shared.watchdog) shared.watchdog->arm(false);
                        shared.inputs->close();
                    }
                }
                if (!seats.empty()) // (one state for all who asked)
                    c.request_snapshot([&, seats, frame, parting, aside_now, backup_now, board_walk](uint32_t) {
                        const auto when = tools::net_frame::board_state_when(*shared.netplay, *shared.inputs, shared.rollback != nullptr,
                                                                             shared.boards, shown, frame, seats, parting, one_board,
                                                                             &shared.backups);
                        if (when == tools::net_frame::StateNow::later) { // (not final yet: sent once it is, answer_later)
                            tools::net_frame::later_state(*shared.netplay, frame, seats, shared.ring, index, board_walk, "spikeout",
                                                          !parting && shared.real_netboard ? &shared.backups : nullptr);
                            return;
                        }
                        if (when == tools::net_frame::StateNow::again) return;
                        if (tools::net_frame::state_by_backup(shared.real_netboard, parting, aside_now, shared.backups)) {
                            // (by backup to those that get them; whole to the rest)
                            const auto [by_backup, whole] = tools::net_frame::backup_or_whole(*shared.netplay, seats);
                            if (!by_backup.empty()) {
                                backup_now(frame, by_backup);
                                tools::net_frame::board_by_backup(*shared.netplay, frame, by_backup, "spikeout");
                            }
                            if (!whole.empty()) tools::net_frame::board_whole(*shared.netplay, shared.ring, index, frame, whole, board_walk, "spikeout");
                        } else {
                            tools::net_frame::board_whole(*shared.netplay, shared.ring, index, frame, seats, board_walk, "spikeout");
                        }
                        if (parting && !aside_now) {
                            shared.parted = true;
                            if (shared.parting_ends_run) { // (the frames end here: the wait for the next one let go)
                                shared.quit = true;
                                if (shared.watchdog) shared.watchdog->arm(false);
                                shared.inputs->close();
                            }
                        }
                    });
                if (aside_now) { // (stepped aside: watching from here, a joiner of our own seat; CatchUp asks for it again)
                    shared.aside_frame = 0;
                    // (rollback: no guesses or snapshots until caught up again, as a joiner's: g22je -Players 4, 2026-12-03;
                    // off, and the watching begun, once the guesses made are settled: below)
                    shared.rollback_end.begin(frame);
                    std::printf("spikeout: stepped aside at frame %llu: watching, the seat kept\n", static_cast<unsigned long long>(frame));
                }
            }
            // (one board: from the hand-over every other board runs whole here (a shadow from its machine's real board,
            // asked for: Game::want_whole) before every board's state is saved; a board whose player went without a
            // parting can't be)
            const bool alone = one_board && shared.one_board_frame != ~0ull;
            if (index == shown && alone) shared.seat_news.frame_end(*shared.netplay, *one_board, frame);
            // (every board's state for a player joining or a spectator: tools/net_frame.hpp)
            if (index == shown)
                tools::net_frame::Capture{shared.capture_armed, shared.capture_armed_at, shared.state_pending, shared.whole_until}
                    .frame_end(*shared.netplay, shared.rollback != nullptr, shown, frame, shared.linked.capture_frame,
                               alone ? one_board : nullptr, "spikeout");
            // F9: every board's state in a file, the same way (gamerun --boards N
            // --parallel --load-state runs on from it).
            if (index == shown && shared.linked.capture_frame == 0 && shared.net_save_request.exchange(false)) {
                if (alone && !one_board->all_whole()) {
                    std::printf("spikeout: no save state: not every board runs whole here (one board)\n");
                } else {
                    shared.linked.to_file = true;
                    shared.linked.path = shared.saves_dir + "spikeout-net-" + std::to_string(frame + 2) + ".state";
                    shared.linked.capture_frame = frame + 2;
                }
            }
            // The game recorded (tools/net_record.hpp): every board's state once, as F9 saves it (caught up first: a
            // game joined in progress from where this machine runs it), then each frame's inputs as every seat's are in.
            if (index == shown && shared.net_record_wanted && shared.linked.capture_frame == 0 && !shared.catching_up &&
                !shared.net_save_request) {
                shared.net_record_wanted = false;
                if (alone && !one_board->all_whole()) {
                    std::printf("net: this game not recorded: not every board runs whole here (one board)\n");
                } else {
                    const std::string base = shared.saves_dir + "net-game-" + tools::report::detail::stamp();
                    shared.linked.to_file = true;
                    shared.linked.path = base + ".state";
                    // (112 MB raw: packed (about 9 MB) and written on a thread of its own, the game not held for it;
                    // gamerun reads it packed)
                    shared.linked.write_elsewhere = [](std::string path, std::vector<uint8_t> bytes) {
                        std::thread([path = std::move(path), bytes = std::move(bytes)] {
                            const std::vector<uint8_t> packed = net::compress(bytes);
                            if (tools::write_file(path, packed))
                                std::printf("net: the recording's state: %s (%zu KB, %zu KB packed)\n", path.c_str(), bytes.size() / 1024,
                                            packed.size() / 1024);
                            else
                                std::printf("net: the recording's state can't be written: %s\n", path.c_str());
                        }).detach();
                    };
                    shared.linked.capture_frame = frame + 2;
                    if (shared.net_rec.start(base + ".inputs", shared.boards, frame + 2)) {
                        std::printf("net: this game recorded from frame %llu: %s.state and .inputs (gamerun --net-replay)\n",
                                    static_cast<unsigned long long>(frame + 2), base.c_str());
                        std::lock_guard guard(shared.recordings_lock);
                        shared.game_recordings.push_back(base + ".inputs");
                        net::events::record_to(base + ".events"); // (the whole game's network timeline beside it)
                    }
                    tools::net_record::prune(shared.saves_dir);
                }
            }
            if (index == shown && shared.net_rec.open()) {
                std::vector<tools::net_record::Inputs> in(shared.boards);
                for (uint64_t f = shared.net_rec.next(); shared.inputs->all_set(f, shared.boards); f = shared.net_rec.next()) {
                    bool all = true;
                    for (std::size_t b = 0; b < shared.boards && all; ++b)
                        if (const auto got = shared.inputs->get(b, f)) in[b] = *got;
                        else all = false; // (let go already: the recording stops short of it)
                    if (!all) {
                        std::printf("net: the recording stops at frame %llu (its inputs let go before it was written)\n",
                                    static_cast<unsigned long long>(f));
                        shared.net_rec.close();
                        break;
                    }
                    shared.net_rec.frame(in, &shared.net_hashes);
                }
            }
            // The game's own "Communication error" (issues 22, 24 and 30: every board showing it at once, every machine in
            // step, so the emulated cabinets disagreeing; never made here yet): looked for every 30 frames on the shown
            // board's screen (a 16 KB read), and once a game a problem bundle saved with every board's state of that
            // moment beside the recording from the game's start (its replay run to here should show it; if not, the
            // state tells where it parted). Costs nothing more till it shows; nothing sent, nothing in the build id.
            // (tests: SPIKEOUT_TEST_PROBLEM_AT=FRAME:KIND, a problem of that kind noted at that frame of a network game: its
            // bundle, the join state in it, its save again kAfter later)
            if (static const char* at = std::getenv("SPIKEOUT_TEST_PROBLEM_AT"); at && *at && index == shown && shared.problems) {
                static const unsigned long long at_frame = std::strtoull(at, nullptr, 10);
                static const std::string kind = std::strchr(at, ':') ? std::strchr(at, ':') + 1 : "stall";
                if (frame == at_frame) shared.problems->note(kind, "a test's (SPIKEOUT_TEST_PROBLEM_AT)", frame);
            }
            // (tests: SPIKEOUT_TEST_COMM_TEXT=STRING watched for instead: a text any game shows)
            static const std::string comm_text = [] {
                const char* t = std::getenv("SPIKEOUT_TEST_COMM_TEXT");
                return std::string(t && *t ? t : "Communication error");
            }();
            if (index == shown && frame % 30 == 0 && !shared.comm_error_noted && shared.problems &&
                !tools::tile_text_row(bus.tile_ram(), comm_text).empty()) {
                shared.comm_error_noted = true;
                const std::string row = tools::tile_text_row(bus.tile_ram(), comm_text);
                std::string what = "the game's Communication error on the screen at frame " + std::to_string(frame) + ": ";
                for (std::size_t i = 0, n = 0; i < row.size(); ++i) // (its row, spaces run together)
                    if (row[i] != ' ' || (n && what.back() != ' ')) what += row[i], ++n;
                std::printf("spikeout: %s\n", what.c_str());
                net::events::add(net::events::Kind::note, 0xFF, 0xFF, frame, 0, "communication error on the screen at frame " + std::to_string(frame));
                // (just after our join (600 frames, 10 s, from the state's): the error came with the room's state, its cause
                // before our join: the host asked for a report of its own, with the room's history (Session::ask_report))
                if (shared.net_start.state_frame && frame <= *shared.net_start.state_frame + 600)
                    shared.netplay->session().ask_report(frame, what);
                if (shared.linked.capture_frame == 0 && !(alone && !one_board->all_whole())) {
                    // (every board's state, as F9 saves it, two frames on; packed off the game thread, then the bundle)
                    shared.linked.to_file = true;
                    shared.linked.path = "comm-error.state";
                    shared.linked.write_elsewhere = [problems = shared.problems, what, frame](std::string path, std::vector<uint8_t> bytes) {
                        std::thread([problems, what, frame, path = std::move(path), bytes = std::move(bytes)] {
                            const std::vector<uint8_t> packed = net::compress(bytes);
                            tools::problems::Note n{"comm-error", what, frame, {}, {}, {}};
                            n.files.push_back({path, std::string(packed.begin(), packed.end())});
                            problems->note(std::move(n));
                        }).detach();
                    };
                    shared.linked.capture_frame = frame + 2;
                } else {
                    shared.problems->note("comm-error", what + " (no boards' state: " +
                                                            (shared.linked.capture_frame ? "a save under way)" : "not every board whole here)"),
                                          frame);
                }
            }
            if (shared.netplay->resync_pending()) throw Stop{}; // (out of step: again from the host's state)
            // Tests: SPIKEOUT_TEST_POKE=B:ADDR=VALUE@FRAME (hex address and
            // value) writes a byte of board B's RAM at the end of FRAME, on
            // this machine only: its boards then differ from the others'.
            static const char* test_poke = std::getenv("SPIKEOUT_TEST_POKE");
            if (test_poke) {
                unsigned b = 0, addr = 0, value = 0;
                unsigned long long at = 0;
                if (std::sscanf(test_poke, "%u:%x=%x@%llu", &b, &addr, &value, &at) == 4 && b == index && at == frame) {
                    bus.write8(addr, static_cast<uint8_t>(value));
                    std::printf("spikeout: test poke, board %u %06x = %02x at frame %llu\n", b, addr, value, at);
                }
            }
            // Run on from a state: caught up with the others (as far as the
            // furthest of their inputs: one seat alone may be a cabinet whose
            // player left, its inputs stopped where they did), our cabinet then.
            // (tools/net_frame.hpp; Auto may go to one board for a machine that isn't gaining)
            // (stepped aside, or our cabinet not taken after all: rollback off once every guess made is settled, then
            // watching: tools::RollbackEnd, as gamerun)
            if (index == shown && tools::net_frame::rollback_ended(shared.rollback_end, shared.rollback.get(), frame, "spikeout"))
                shared.catching_up = true, shared.watching = true, shared.rollback_from = ~0ull;
            if (index == shown && shared.catching_up) {
                // (a catch-up going on past 20 s: a "join" problem report, its timeline and recording, as a stall's)
                if (!catch_up.on_stuck && shared.problems)
                    catch_up.on_stuck = [&shared](const std::string& what, uint64_t at) { shared.problems->note("join", what, at); };
                // (a watcher run on from a fresh state: its boards, and this catch-up, made anew; watching on)
                if (shared.watching && !catch_up.watching && !catch_up.from) catch_up.keep_watching();
                // (this frame's own work, as SlowPlay measures it: a watcher's pace proved before its seat is asked for)
                catch_up.work(one_board && shared.one_board_frame != ~0ull ? auto_board.last_work_ms(shown) : auto_board.busiest_last_ms(), "spikeout");
                const bool done = catch_up.frame_end(*shared.netplay, shared.boards, shown, shared.spectating, frame, "spikeout");
                shared.catch_up_behind = catch_up.behind; // (for the loading screen)
                shared.catch_up_start = catch_up.start_behind;
                shared.watching = catch_up.watching;
                if (done) {
                    shared.rollback_from = frame + tools::net_frame::kCatchUpRollbackAhead; // (rollback: snapshots and guesses again, every board from there)
                    shared.catching_up = false, shared.watching = false;
                    // (Auto: too slow catching up for every board, one board at once: docs/slow-players.md, step 3)
                    if (shared.one_board == Shared::OneBoard::automatic && !shared.spectating && shared.one_board_game &&
                        shared.one_board_frame == ~0ull && !shared.one_board_wanted &&
                        auto_board.slow_catch_up(catch_up.speed, tools::net_frame::CatchUp::kEveryBoardSpeed, "spikeout")) {
                        shared.one_board_wanted = true;
                        shared.say("THIS PC IS SLOW FOR EVERY BOARD: ONE BOARD FROM NOW ON", 6);
                    }
                    shared.netplay->session().take_seat(catch_up.take_at, catch_up.take_frame, catch_up.take_rate); // (a cabinet joined in progress; else nothing)
                }
            } else if (index == shown && shared.netplay && !shared.spectating && !shared.rollback_end.ending()) {
                // (our cabinet's frame still ahead: reached before the room gets there, else moved or not taken after
                // all: tools::net_frame::SeatPromise; cancelled, watching again as a step aside's)
                static tools::net_frame::SeatPromise promise;
                if (promise.frame_end(*shared.netplay, shown, frame, "spikeout")) shared.rollback_end.begin(frame); // (as a step aside's)
            }
            if (index == shown) {
                const Screen::InputBytes now = out.input();
                tools::InputTable::Inputs in{now.bank0, now.bank1, now.controls, 0xFF};
                // Tests: SPIKEOUT_TEST_PRESS=NAME@FRAME[:N],... (gamerun --press's names) holds this player's
                // NAME for N frames (6) from FRAME instead of the keys and pads: a run gamerun can repeat.
                // (tests: SPIKEOUT_TEST_BOT=SEED[@FROM], this window played by a bot instead: tools/bot_presses.hpp)
                static const std::vector<TestPress> test_presses = [index] {
                    std::vector<TestPress> presses = parse_test_presses(std::getenv("SPIKEOUT_TEST_PRESS"));
                    if (const char* bot = std::getenv("SPIKEOUT_TEST_BOT")) {
                        const char* at = std::strchr(bot, '@');
                        const auto seed = static_cast<uint32_t>(std::strtoul(bot, nullptr, 0));
                        const uint64_t from = at ? std::strtoull(at + 1, nullptr, 0) : 1200;
                        std::string list;
                        for (const tools::BotPress& p : tools::bot_presses(seed, static_cast<int>(index), from))
                            list += std::string(list.empty() ? "" : ",") + p.name + "@" + std::to_string(p.frame) + ":" + std::to_string(p.frames);
                        const auto more = parse_test_presses(list.c_str());
                        presses.insert(presses.end(), more.begin(), more.end());
                    }
                    return presses;
                }();
                if (!test_presses.empty()) {
                    in.bank0 = in.controls = 0xFF;
                    for (const TestPress& p : test_presses)
                        if (frame >= p.frame && frame < p.frame + p.frames)
                            (p.bank0 ? in.bank0 : in.controls) &= static_cast<uint8_t>(~(1u << p.bit));
                }
                if (shared.input_delay && !inputs_started) shared.netplay->local(index, frame, {});
                inputs_started = true;
                shared.netplay->local(index, frame + shared.input_delay, in);
            }
            // (after our own inputs of the frame: the authority's fill of the empty cabinets comes with them; before,
            // with no input delay, the wait below was for them, on this thread: the host stopped for good at a join)
            // (rollback: only a frame that won't be run again: every input of it in, none guessed wrong; else when it is)
            if (tools::net_frame::capture_now(*shared.inputs, shared.rollback != nullptr, shared.boards, shown, frame, shared.linked.capture_frame))
                c.request_snapshot([&](uint32_t) {
                    m3::State s(tools::kBoardStateBytes); // (its room at once: grown, it was copied over and over)
                    // A cabinet whose sound this machine doesn't run carries this machine's own
                    // sound board: whoever takes that cabinet (a player joining, or put back in
                    // step) then has music (the owner's choice, 2026-10-30). In the game every
                    // cabinet's music board plays the same track, at most two MPEG frames apart
                    // (gamerun --music-hash), so a cabinet in the game is in step at once; one
                    // still waiting (attract, select) plays this machine's track until its own
                    // game sends its tune (coin, the select, entering the game: it answers them,
                    // where a sound board that never ran didn't, the start-up exchange made only
                    // at power-on missing: no music until a reload). A moment of this machine's
                    // own sound effects may come with it.
                    const bool carry = !sound_state && shared.sound;
                    const std::function<void(m3::State&)> carried =
                        carry ? std::function<void(m3::State&)>([&](m3::State& st) { shared.sound->state(st, c.cycles()); })
                              : sound_state;
                    tools::board_state(s, c, timing, carried);
                    shared.linked.board_saved(index, std::move(s.data())); // (once a board: a rollback saves again, gamerun's note)
                });
            // (--net-one-board: a shadow of another cabinet is exact in what it sends, not in all of its RAM)
            // (rollback: once every board's inputs up to that frame are in and none guessed wrong, and this board has
            // run it again if it went back: kept until then)
            // (tests: SPIKEOUT_RAM_HASHES=B@FROM:FILE, board B's main RAM a hash a 4 KB page each frame from FROM, as gamerun
            // --ram-hashes writes them: a row each time a frame runs (again, after a going back), compared with a gamerun's)
            // (tests: SPIKEOUT_RAM_DUMP_RANGE=B:LO-HI@FROM:N:FILE, board B's RAM LO-HI (hex) each frame for N frames from
            // FROM, a row each time a frame runs: the frame, the logic counter (0x1000A8), the bytes; gamerun
            // --ram-dump's rows, for tools/debug/dumpcmp.ps1 and dumpruns.ps1)
            if (static const char* spec = std::getenv("SPIKEOUT_RAM_DUMP_RANGE"); spec && *spec) {
                static unsigned dump_board = 0, lo = 0, hi = 0;
                static unsigned long long dump_from = 0, dump_frames = 0;
                static std::FILE* file = [&] {
                    char path[512] = {};
                    return std::sscanf(spec, "%u:%x-%x@%llu:%llu:%511[^\n]", &dump_board, &lo, &hi, &dump_from, &dump_frames, path) == 6 &&
                                   hi > lo
                               ? std::fopen(path, "wb")
                               : nullptr;
                }();
                if (file && index == dump_board && frame >= dump_from && frame < dump_from + dump_frames) {
                    const uint32_t head[2] = {static_cast<uint32_t>(frame), bus.read32(0x1000A8)};
                    std::fwrite(head, sizeof head, 1, file);
                    std::fwrite(bus.ram().data() + lo, 1, hi - lo, file);
                    std::fflush(file);
                }
            }
            if (static const char* spec = std::getenv("SPIKEOUT_RAM_HASHES"); spec && *spec) {
                static unsigned board_wanted = 0;
                static unsigned long long from = 0;
                static std::FILE* file = [&] {
                    char path[512] = {};
                    return std::sscanf(spec, "%u@%llu:%511[^\n]", &board_wanted, &from, path) == 3 ? std::fopen(path, "wb") : nullptr;
                }();
                if (file && index == board_wanted && frame >= from) {
                    const auto ram = bus.ram();
                    const std::size_t pages = ram.size() / 4096;
                    std::vector<uint32_t> row(2 + pages);
                    row[0] = static_cast<uint32_t>(frame), row[1] = bus.read32(0x1000A8);
                    for (std::size_t p = 0; p < pages; ++p) {
                        uint64_t h = 0xcbf29ce484222325ull;
                        const uint64_t* w = reinterpret_cast<const uint64_t*>(ram.data() + p * 4096);
                        for (std::size_t i = 0; i < 512; ++i) h = (h ^ w[i]) * 0x100000001b3ull, h ^= h >> 29;
                        row[2 + p] = static_cast<uint32_t>(h ^ (h >> 32));
                    }
                    std::fwrite(row.data(), sizeof(uint32_t), row.size(), file);
                    if (frame % 16 == 0) std::fflush(file);
                }
            }
            hashes.frame_end(*shared.netplay, *shared.inputs, shared.rollback != nullptr, shared.boards, index, frame, bus.ram(),
                             !(goes && frame > shared.one_board_frame));
            const auto waited = clock::now();
            // (one board: no guesses around a switch between side runs and whole, Game::may_guess; rollback: the frames
            // it may run again keep theirs)
            tools::net_frame::Read read;
            read.guess = shared.rollback && frame >= shared.rollback_from && shared.rollback_end.may_guess(frame) && (!one_board || one_board->may_guess(frame));
            read.ahead = shared.rollback_frames, read.quiet_ahead = tools::rollback::quiet_ahead(shared.rollback_depth);
            read.keep = shared.rollback ? shared.rollback_depth + 2 : 0;
            if (shared.net_rec.open()) read.keep = std::max<uint64_t>(read.keep, 16); // (the recording reads them a little later)
            if (index == shown) shared.input_wait_frame = frame + 1, shared.input_wait_from = waited.time_since_epoch().count();
            const auto got = tools::net_frame::read_inputs(*shared.inputs, index, frame, read);
            if (index == shown) shared.input_wait_from = 0;
            const double input_wait = std::chrono::duration<double, std::milli>(clock::now() - waited).count();
            inputs_waited_ms += input_wait; // (frame skip: not this PC's time)
            if (timing_debug) input_ms += input_wait;
            if (!got || shared.quit) throw Stop{};
            bus.inputs.bank0 = got->bank0;
            bus.inputs.bank1 = got->bank1;
            bus.inputs.controls = got->controls;
            bus.inputs.controls2 = got->controls2;
        } else {
            const Screen::InputBytes now = out.input();
            bus.inputs.bank0 = now.bank0;
            bus.inputs.bank1 = now.bank1;
            bus.inputs.controls = now.controls;
        }
        if (index == 0 && !networked && shared.save_request.exchange(false))
            c.request_snapshot([&](uint32_t) {
                std::string path = shared.saves_dir + "spikeout-" + std::to_string(timing.frames()) + ".state";
                bool undo = false; // (the game as it was before a load: F9 goes back to it a few seconds)
                {
                    std::lock_guard<std::mutex> guard(shared.lock);
                    if (!shared.save_to.empty()) path = std::exchange(shared.save_to, {}), undo = true;
                }
                auto failed = [&shared, path, undo](const std::string& why) {
                    std::printf("spikeout: no save state %s: %s\n", path.c_str(), why.c_str());
                    if (!undo) shared.say(why.rfind("can't write", 0) == 0 ? "CAN'T SAVE: THE SAVES FOLDER CAN'T BE WRITTEN" : "CAN'T SAVE: " + why);
                    ++shared.saves_done;
                };
                try {
                    // (the board taken here, at its frame's end; the file made and written on a thread of its own)
                    const auto taking = std::chrono::steady_clock::now();
                    m3::State s(tools::kBoardStateBytes); // (its room at once: grown, it was copied over and over)
                    tools::board_state(s, c, timing, sound_state);
                    // (where in the game, for the Saves page: header version 3)
                    const tools::ArcadeSettings arcade{bus.eeprom().words()}; // (and the cabinet's difficulty, as the lobby shows it)
                    const int level = arcade.valid() ? arcade.difficulty() : -1;
                    const uint64_t frame = timing.frames();
                    const auto stage = static_cast<uint8_t>(stage_of(bus)), area = static_cast<uint8_t>(area_of(bus));
                    const auto difficulty = static_cast<uint8_t>(level >= 0 && level < 5 ? level + 1 : 0);
                    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - taking).count();
                    if (shared.save_writer.joinable()) shared.save_writer.join(); // (the last one first: F9 pressed fast)
                    shared.save_writer = std::jthread([&shared, path, undo, frame, stage, area, difficulty, took, failed,
                                                       data = std::move(s.data())] {
                        const auto writing = std::chrono::steady_clock::now();
                        errno = 0;
                        if (!tools::write_file(path, tools::state_file_bytes(frame, data, stage, area, difficulty))) {
                            failed(std::string("can't write it") + (errno ? std::string(" (") + std::strerror(errno) + ")" : ""));
                            return;
                        }
                        if (!undo) {
                            {
                                std::lock_guard<std::mutex> guard(shared.lock);
                                shared.last_state = path, shared.just_saved = path; // (its picture written beside it: the Saves page)
                            }
                            shared.say("STATE SAVED (FRAME " + std::to_string(frame) + ")");
                        }
                        std::printf("spikeout: saved %s (taken in %.1f ms in the frame, written in %.0f ms off it)\n", path.c_str(), took,
                                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - writing).count());
                        ++shared.saves_done;
                    });
                } catch (const std::exception& e) {
                    failed(e.what());
                }
            });
        if (recording.is_open()) {
            const auto frame = static_cast<uint32_t>(timing.frames());
            if (frame % tools::Recording::kHashEvery == 0) recording.hash(frame, tools::Recording::ram_hash(bus.ram()));
            recording.inputs(frame, {bus.inputs.bank0, bus.inputs.bank1, bus.inputs.controls, bus.inputs.controls2});
        }
        // (rollback: this board's snapshot after the frame, the last asked: another state taken here leaves no cut)
        // (not while catching up: every input of those frames is in, none guessed; all the boards from the same frame on)
        // (lazy: only the frames a going back may need, Linked::wants, the same for every board; the first from
        // rollback_from always. The boards filled here told first, by the shown one: those aren't waited for)
        // (tools/net_frame.hpp)
        if (shared.rollback)
            tools::net_frame::rollback_frame_end(*shared.rollback, shared.netplay, index == shown, shared.boards, index, timing.frames(),
                                                 shared.rollback_from, c);
        // (--frames in a network game run on one board: this board handed over before the end, as leaving does)
        if (shared.max_frames && networked && one_board && index == shown && shared.one_board_frame != ~0ull &&
            timing.frames() + tools::one_board::Game::kAskAhead + 5 == shared.max_frames)
            shared.parting_ends_run = true, shared.parting_wanted = true;
        if (shared.max_frames && timing.frames() >= shared.max_frames) {
            shared.quit = true;
            if (shared.watchdog) shared.watchdog->arm(false); // (the frames end here: not a hang)
        }
        if (shared.quit) throw Stop{};
        run_started = clock::now(); // (SPIKEOUT_NET_DEBUG: the next frame runs from here)
        if (timing_debug && index == shown) {
            const double end = std::chrono::duration<double, std::milli>(run_started - frame_ended).count();
            end_ms += end;
            if (end > 300) // (one long: when, and where it waited)
                std::printf("spikeout: board %zu frame %llu: its end took %.0f ms\n", index,
                            static_cast<unsigned long long>(timing.frames()), end);
        }
    };

    // Rollback: this board's snapshots (its state where it starts kept first: a first guess's frame before)
    if (shared.rollback) {
        shared.rollback->attach(index, [&](m3::State& st) {
            // (one board: the boards on side runs, made by this one's module, their network boards with it; first:
            // board_state ends with its check that nothing follows it)
            if (part.cabinets) {
                std::lock_guard guard(shared.rollback->parts_lock()); // (none made whole or handed back meanwhile)
                for (std::size_t b = 0; b < shared.boards; ++b)
                    if (b != index && shared.one_board_parts[b] && !shared.rollback->active(b))
                        shared.one_board_parts[b]->bus.netboard().state(st);
            }
            tools::board_state(st, c, timing, {});
        });
        shared.rollback->save(index, timing.frames());
    }
    std::string why;
    bool failed = false; // (a board failed: the game stops for every board, tools::Turns::abort)
    turns.wait(index);
    for (bool resume = loaded;;) {
        try {
            if (!load_error.empty()) throw recomp::GuestError(c.cpu.pc, "save state " + load_error);
            c.run(c.cpu.pc, resume); // (Context::run: resumed or called, its loop restarts taken)
            why = "the reset code returned";
        } catch (const tools::rollback::Rewound&) { // (rollback: on from this board's snapshot)
            resume = true;
            continue;
        } catch (const tools::one_board::HandedBack& h) { // (--net-one-board: the other cabinet's shadow stopped, made on from there)
            if (one_board->handed_back(part, turns, h.count, why)) { // (a shadow again later)
                why.clear();
                resume = true;
                continue;
            }
        } catch (const Stop&) {
        } catch (const tools::Turns::Aborted& a) { // (another board failed: the game stopped for every board)
            why = "the game stopped: " + a.reason;
        } catch (const recomp::MissingCode& e) {
            why = e.what(), failed = true;
        } catch (const recomp::GuestError& e) {
            why = e.what(), failed = true;
        } catch (const std::exception& e) { // (a shadow's state that won't load, say: the game stops, said; uncaught, the
                                            // window ended with no word, or another board waited for this one for good)
            why = std::string("error: ") + e.what(), failed = true;
        }
        break;
    }
    if (failed) {
        std::printf("spikeout: board %zu failed at frame %llu: %s: the game stops\n", index,
                    static_cast<unsigned long long>(timing.frames()), why.c_str());
        tools::faults::note("board " + std::to_string(index) + " failed: " + why);
        turns.abort("board " + std::to_string(index) + " failed: " + why);
    }
    tools::one_board::Game::stopped(part); // (--net-one-board: this player's board stopped, the other's shadow with it)
    if (part.cabinets && one_board) // (one board: what the other cabinets' side runs cost, and the waits for their buttons)
        std::printf("spikeout: other cabinets: %llu side runs, %.2f s in them (%.2f s with their set-ups); their buttons "
                    "waited for %llu times, %.2f s\n%s",
                    static_cast<unsigned long long>(part.cabinets->side_runs()), part.cabinets->side_seconds(),
                    part.cabinets->whole_seconds(), static_cast<unsigned long long>(one_board->held_waits()),
                    one_board->held_wait_seconds(), part.cabinets->profile().c_str());
    if (shared.rollback && index == shown)
        std::printf("spikeout: rollback: %s; time sync: %llu frames slowed, %llu sooner, %llu run unpaced\n",
                    shared.rollback->report().c_str(), static_cast<unsigned long long>(shared.sync_slowed.load()),
                    static_cast<unsigned long long>(shared.sync_sooner.load()), static_cast<unsigned long long>(shared.sync_free.load()));
    if (index == shown && speed.measured()) std::printf("%s\n", speed.summary().c_str()); // (tools/speed_report.hpp)
    if (index == shown && shared.netplay) // (the made packets' check, all of it in one line: as gamerun's "Node check:")
        std::printf("net: node check: %s\n", shared.netplay->node_check().report().c_str());
    if (index == shown) { // (what must never happen, counted: as gamerun's "Faults:", read by the window tests: tools/faults.hpp)
        if (tools::faults::count()) std::printf("Faults: %u (the first: %s)\n", tools::faults::count(), tools::faults::first().c_str());
        else std::printf("Faults: 0\n");
    }
    turns.finish(index), turn_finished = true;
    std::lock_guard<std::mutex> guard(shared.lock);
    out.stopped = why.empty() ? "quit" : why;
    out.eeprom.assign(bus.eeprom().words().begin(), bus.eeprom().words().end());
    out.backup.assign(bus.backup_ram().begin(), bus.backup_ram().end());
    out.bus = nullptr;
}

// One board a PC, wanted: set up where the boards meet (every one stopped there), this player's board
// staying, the others held whole until the rules find the game calm.
void set_up_one_board(Shared& shared) {
    shared.one_board_wanted = false;
    // (the set-up gamerun's network play shares: tools/net_frame.hpp)
    tools::net_frame::OneBoardSetUp u{*shared.netplay};
    u.parts.assign(shared.one_board_parts.begin(), shared.one_board_parts.begin() + shared.boards);
    u.local = shared.local;
    u.slice = kTurnLines;
    u.ring = shared.ring;
    u.real_netboard = shared.real_netboard;
    u.roms = shared.roms;
    if (shared.old_link) u.link.use_old_link();
    u.configure = [&shared](m3::Bus& bus) { bus.midi_burst = shared.midi_burst, bus.dma_timed = !shared.dma_instant; };
    u.spectating = shared.spectating;
    u.rollback = shared.rollback.get();
    u.guess_ahead = shared.rollback_frames;
    u.rollback_from = &shared.rollback_from, u.rollback_end = &shared.rollback_end;
    u.inputs = shared.inputs;
    shared.one_board_frame = tools::net_frame::set_up_one_board(*shared.one_board_game, u);
    std::printf("spikeout: one board here from frame %llu: the other cabinet held whole until the game is calm, then made from "
                "its player's buttons\n",
                static_cast<unsigned long long>(shared.one_board_frame.load()));
}

// No GPU (the owner's choice, 2026-11-02: such a device doesn't run the game): said in the window in the menu's
// colours, drawn with SDL's 2D renderer (the menu itself needs the GPU) in its built-in 8x8 font, in plain words (the
// technical reason only in the log); until a key, a button or the window closed.
void show_no_gpu(SDL_Window* window) {
    SDL_Renderer* r = SDL_CreateRenderer(window, nullptr);
    if (!r) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Spikeout",
                                 "Spikeout needs a graphics card with Vulkan, Direct3D 12 or Metal, and its driver.", window);
        return;
    }
    SDL_ShowWindow(window);
    auto line = [&](const std::string& text, float y, float scale, SDL_Color c) {
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(r, &w, &h);
        SDL_SetRenderScale(r, scale, scale);
        SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
        const float x = (static_cast<float>(w) / scale - static_cast<float>(text.size()) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE) / 2;
        SDL_RenderDebugText(r, x, static_cast<float>(h) * y / scale, text.c_str());
        SDL_SetRenderScale(r, 1, 1);
    };
    for (bool done = false; !done;) {
        for (SDL_Event e; SDL_PollEvent(&e);)
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
                e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                done = true;
        SDL_SetRenderDrawColor(r, 0x0b, 0x0d, 0x12, 255);
        SDL_RenderClear(r);
        line("NO GRAPHICS CARD", 0.36f, 4, {0xff, 0xd3, 0x4a, 255});
        line("Spikeout needs a graphics card with Vulkan,", 0.50f, 2, {0xc8, 0xcc, 0xd4, 255});
        line("Direct3D 12 or Metal, and its driver.", 0.55f, 2, {0xc8, 0xcc, 0xd4, 255});
        line("Press any key to quit", 0.75f, 2, {0xff, 0xff, 0xff, 255});
        SDL_RenderPresent(r);
        SDL_Delay(30);
    }
    SDL_DestroyRenderer(r);
}

// Paths from and to UTF-8 (settings.ini, SDL's dialogs).
std::filesystem::path utf8_path(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}
std::string path_utf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// What's wrong with a ROM set's zip (or a folder of its files, given on the command line), in plain words ("": it
// has every file, the right sizes; checksums aren't read).
std::string rom_problem(const std::filesystem::path& path) {
    const auto& game = m3::games::kSpikeoutFinalEdition;
    auto count = [&](const std::filesystem::path& p, std::size_t& missing, std::size_t& wrong) {
        missing = wrong = 0;
        for (const m3::RomFileReport& r : m3::survey_rom_set(game, p)) {
            missing += r.status == m3::RomFileStatus::Missing;
            wrong += r.status == m3::RomFileStatus::WrongSize || r.status == m3::RomFileStatus::WrongChecksum;
        }
    };
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return "That file isn't there any more.";
    std::size_t missing = 0, wrong = 0;
    count(path, missing, wrong);
    std::size_t files = 0;
    for (const m3::RomRegionSpec& r : game.regions) files += r.files.size();
    if (missing == files) return "That isn't Spikeout: Final Edition's set.";
    if (missing != 0)
        return std::to_string(missing) + " of the set's " + std::to_string(files) + " files aren't in it.";
    if (wrong != 0) return std::to_string(wrong) + (wrong == 1 ? " file differs" : " files differ") + " from the real set (a bad dump?).";
    return {};
}

// A folder for a menu line, UTF-8: a long one as its root and its last two folders (a path has no spaces to wrap at).
[[maybe_unused]] std::string short_path(const std::filesystem::path& p) {
    const std::string whole = path_utf8(p);
    if (whole.size() <= 48) return whole;
    std::vector<std::filesystem::path> parts(p.begin(), p.end());
    while (!parts.empty() && parts.back().empty()) parts.pop_back();
    if (parts.size() < 4) return whole;
    const char sep = static_cast<char>(std::filesystem::path::preferred_separator);
    return path_utf8(p.root_path()) + "..." + sep + path_utf8(parts[parts.size() - 2]) + sep + path_utf8(parts.back());
}

// The start's screens: the ROM set chosen in the window (no location set yet, or the one set can't be used), "loading"
// while it's read, the JIT's "preparing the game". One drawing system owns the window for its whole life (issue 16:
// the window drawn into with SDL's 2D renderer, then handed to the GPU, was refused by Vulkan on some PCs,
// VK_ERROR_NATIVE_WINDOW_IN_USE_KHR, the start left frozen). With the GPU (use_gpu): the menu draws them, its pages
// and its loading screen (as a network game's joining screen), over a black picture. Without one (--no-gpu, or none
// SDL can use): SDL's 2D renderer, its 8x8 font, the menu's colours, its renderer then handed on to the game
// (take_renderer). The keys, a pad or the mouse choose the zip with the system's own dialog; checked at once.
// The system's dialog for the ROM set's zip; its answer comes on another thread (iPad: the Files app's picker, the zip
// copied into the app, its answer on the main thread).
void open_zip_dialog(SDL_DialogFileCallback answer, void* user, SDL_Window* window) {
#ifdef SPIKEOUT_IOS
    tools::ios::pick_zip(answer, user, window);
#else
    static const SDL_DialogFileFilter kZip[] = {{"Zip files", "zip"}, {"All files", "*"}};
    SDL_ShowOpenFileDialog(answer, user, window, kZip, 2, nullptr, false);
#endif
}

class RomScreen {
public:
    explicit RomScreen(SDL_Window* window) : window_(window) {}
    ~RomScreen() { close(); }
    void close() {
        if (r_) SDL_DestroyRenderer(r_);
        r_ = nullptr;
    }
#ifdef SPIKEOUT_GPU
    // The GPU's (opened before the start's first screen): the menu draws them (null: its fonts failed, nothing but black).
    void use_gpu(gpu::Presenter* presenter, ui::Menu* menu) { presenter_ = presenter, menu_ = menu; }
#endif
    // The 2D renderer, if a screen made one: the game's now (without the GPU; never a second one on the window).
    SDL_Renderer* take_renderer() { return std::exchange(r_, nullptr); }
    // The start's screens done: the game's picture from here.
    void done() {
#ifdef SPIKEOUT_GPU
        if (menu_) menu_->set_loading("");
#endif
    }

    // A location chosen and found good (nothing: the player quit); `why`: the last one's problem ("": none set).
    std::optional<std::filesystem::path> choose(std::string why) {
#ifdef SPIKEOUT_GPU
        if (presenter_) return choose_on_gpu(std::move(why));
#endif
        if (!open()) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Spikeout", "Spikeout needs its ROM set, spikeofe.zip.", window_);
            return std::nullopt;
        }
        int selected = 0;
        for (;;) {
            if (auto picked = take_picked(); picked && !picked->empty()) { // (empty: cancelled)
                std::filesystem::path p = utf8_path(*picked);
                why = rom_problem(p);
                if (why.empty()) return p;
            }
            for (SDL_Event e; SDL_PollEvent(&e);) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return std::nullopt;
                if (dialog_open_) continue;
                int act = -1;
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    const SDL_Scancode k = e.key.scancode;
                    if (k == SDL_SCANCODE_UP || k == SDL_SCANCODE_LEFT) selected = (selected + kButtons - 1) % kButtons;
                    if (k == SDL_SCANCODE_DOWN || k == SDL_SCANCODE_RIGHT || k == SDL_SCANCODE_TAB) selected = (selected + 1) % kButtons;
                    if (k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER || k == SDL_SCANCODE_SPACE) act = selected;
                    if (k == SDL_SCANCODE_ESCAPE) return std::nullopt;
                } else if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                    SDL_OpenGamepad(e.gdevice.which);
                } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                    const auto b = static_cast<SDL_GamepadButton>(e.gbutton.button);
                    if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) selected = (selected + kButtons - 1) % kButtons;
                    if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) selected = (selected + 1) % kButtons;
                    if (b == SDL_GAMEPAD_BUTTON_SOUTH || b == SDL_GAMEPAD_BUTTON_START) act = selected;
                } else if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    float x = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.x : e.button.x;
                    float y = e.type == SDL_EVENT_MOUSE_MOTION ? e.motion.y : e.button.y;
                    SDL_RenderCoordinatesFromWindow(r_, x, y, &x, &y);
                    const SDL_FPoint at{x, y};
                    for (int i = 0; i < kButtons; ++i)
                        if (SDL_PointInRectFloat(&at, &boxes_[static_cast<std::size_t>(i)])) {
                            selected = i;
                            if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) act = i;
                        }
                }
                if (act == 0) pick();
                if (act == 1) return std::nullopt;
            }
            draw(why, selected);
            SDL_Delay(16);
        }
    }

    // "Loading" over the window while the set is read (a few seconds from a zip).
    void loading() {
#ifdef SPIKEOUT_GPU
        if (presenter_) {
            if (menu_) menu_->set_loading("LOADING", -1, "Reading the ROM set...");
            present();
            return;
        }
#endif
        if (!r_) return;
        clear();
        line("LOADING", 0.42f, 4, kTitle);
        line("Reading the ROM set...", 0.56f, 2, kText);
        SDL_RenderPresent(r_);
    }

    // The JIT build's first start: the game being translated from the ROM set, how far (a share, 0-1) and what
    // it's doing; once only, later starts load it.
    void preparing(float share, const std::string& doing) {
#ifdef SPIKEOUT_GPU
        if (presenter_) { // (the joining screen's look: its bar, its steps)
            if (menu_)
                menu_->set_loading("PREPARING THE GAME", static_cast<int>(std::clamp(share, 0.0f, 1.0f) * 100), doing,
                                   "TRANSLATING THE GAME FROM YOUR ROM SET \xC2\xB7 FIRST START ONLY",
                                   {"ROM SET READ", "TRANSLATING", "STARTING"}, share >= 0.98f ? 2 : 1);
            present();
            return;
        }
#endif
        if (!r_ && !open()) return;
        clear();
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(r_, &w, &h);
        const float small = h < 600 ? 1.0f : 2.0f;
        line("PREPARING THE GAME", 0.30f, small * 2, kTitle);
        line("Translating the game from your ROM set.", 0.42f, small, kText);
        line("This happens on the first start only.", 0.47f, small, kText);
        const float bw = std::round(static_cast<float>(w) * 0.6f), bh = 14 * small;
        const SDL_FRect frame{std::round((static_cast<float>(w) - bw) / 2), std::round(static_cast<float>(h) * 0.56f), bw, bh};
        glossy_bar(frame, share);
        line(doing, 0.56f + bh / static_cast<float>(h) + 0.03f, small, kText);
        SDL_RenderPresent(r_);
    }

private:
    static constexpr int kButtons = 2;
    static constexpr SDL_Color kTitle{0xff, 0xd3, 0x4a, 255}, kText{0xc8, 0xcc, 0xd4, 255}, kWhite{0xff, 0xff, 0xff, 255},
        kProblem{0xff, 0x7a, 0x6a, 255};

#ifdef SPIKEOUT_GPU
    gpu::Presenter* presenter_ = nullptr;
    ui::Menu* menu_ = nullptr;
    // A black picture, the menu over it (its page or its loading screen).
    void present() {
        static const uint32_t kBlack[1] = {0xFF000000};
        presenter_->present(std::span<const uint32_t>(kBlack, 1), 1, 1);
    }
    std::optional<std::filesystem::path> choose_on_gpu(std::string why) {
        SDL_ShowWindow(window_);
        if (!menu_) { // (no menu: said in a message box, the system's dialog straight away)
            const std::string text = "Spikeout needs the arcade's ROM set, spikeofe.zip, as MAME and Supermodel have it." +
                                     (why.empty() ? std::string() : "\n\n" + why);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Spikeout", text.c_str(), window_);
            pick();
            for (;;) {
                if (auto picked = take_picked()) {
                    if (picked->empty()) return std::nullopt;
                    std::filesystem::path p = utf8_path(*picked);
                    why = rom_problem(p);
                    if (why.empty()) return p;
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Spikeout", why.c_str(), window_);
                    pick();
                }
                for (SDL_Event e; SDL_PollEvent(&e);)
                    if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) return std::nullopt;
                present();
                SDL_Delay(16);
            }
        }
        // (the loading screen as a question, as the mockup the owner chose: the title, what's needed, the reason in red,
        // two buttons; the keys, a pad or the mouse)
        static const std::vector<std::string> kLabels =
            kWholeScreenOnly ? std::vector<std::string>{"Choose the zip file"} : std::vector<std::string>{"Choose the zip file", "Quit"}; // (iOS: no Quit)
        const int buttons = static_cast<int>(kLabels.size());
        int selected = 0;
        auto show = [&] {
            menu_->set_loading("CHOOSE THE ROM SET", -1, dialog_open_ ? "Choose it in the window that opened." : why,
                               "SPIKEOUT NEEDS THE ARCADE'S ROM SET, SPIKEOFE.ZIP, AS MAME AND SUPERMODEL HAVE IT");
            menu_->set_loading_buttons(kLabels, selected, !dialog_open_);
        };
        auto leave = [&] {
            menu_->set_loading_buttons({});
            menu_->set_loading("");
        };
        for (;;) {
            if (auto picked = take_picked(); picked && !picked->empty()) { // (empty: cancelled)
                std::filesystem::path p = utf8_path(*picked);
                why = rom_problem(p);
                if (why.empty()) {
                    leave();
                    return p;
                }
            }
            for (SDL_Event e; SDL_PollEvent(&e);) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                    leave();
                    return std::nullopt;
                }
                if (dialog_open_) continue;
                int act = -1;
                if (e.type == SDL_EVENT_KEY_DOWN) {
                    const SDL_Scancode k = e.key.scancode;
                    if (k == SDL_SCANCODE_UP || k == SDL_SCANCODE_LEFT) selected = (selected + buttons - 1) % buttons;
                    if (k == SDL_SCANCODE_DOWN || k == SDL_SCANCODE_RIGHT || k == SDL_SCANCODE_TAB) selected = (selected + 1) % buttons;
                    if (k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER || k == SDL_SCANCODE_SPACE) act = selected;
                    if (k == SDL_SCANCODE_ESCAPE && buttons > 1) act = 1;
                } else if (e.type == SDL_EVENT_GAMEPAD_ADDED) {
                    SDL_OpenGamepad(e.gdevice.which); // (the game's own list later: SDL_GetGamepads)
                } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                    const auto b = static_cast<SDL_GamepadButton>(e.gbutton.button);
                    if (b == SDL_GAMEPAD_BUTTON_DPAD_UP) selected = (selected + buttons - 1) % buttons;
                    if (b == SDL_GAMEPAD_BUTTON_DPAD_DOWN) selected = (selected + 1) % buttons;
                    if (b == SDL_GAMEPAD_BUTTON_SOUTH || b == SDL_GAMEPAD_BUTTON_START) act = selected;
                } else if (e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    const bool click = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                    const int at = menu_->loading_button_at(click ? e.button.x : e.motion.x, click ? e.button.y : e.motion.y);
                    if (at >= 0) {
                        selected = at;
                        if (click && e.button.button == SDL_BUTTON_LEFT) act = at;
                    }
                }
                if (act == 0) pick();
                if (act == 1) {
                    leave();
                    return std::nullopt;
                }
            }
            show();
            present();
            SDL_Delay(16);
        }
    }
#endif

    bool open() {
        if (!r_) r_ = SDL_CreateRenderer(window_, nullptr);
        if (r_) SDL_SetRenderVSync(r_, 1);
        SDL_ShowWindow(window_);
        return r_ != nullptr;
    }
    void clear() {
        SDL_SetRenderDrawColor(r_, 0x0b, 0x0d, 0x12, 255);
        SDL_RenderClear(r_);
    }
    // A progress bar as the menu's (the owner's choice, 2026-11-17: glossy): a black outline, a sunken dark track, the
    // fill a light yellow top half and a darker bottom half, the ends round but the fill's far end flat until it's full
    // (the owner's choice, as every bar's). Drawn a pixel row at a time (SDL's 2D renderer has no gradients), each row
    // as long as the round ends allow at its height.
    void glossy_bar(const SDL_FRect& f, float share) {
        struct Rgb {
            float r, g, b;
        };
        auto lerp = [](Rgb a, Rgb b, float t) { return Rgb{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; };
        auto hex = [](uint32_t c) { return Rgb{float(c >> 16 & 0xFF), float(c >> 8 & 0xFF), float(c & 0xFF)}; };
        // one rounded shape (x, y, w, h), its colour by the height within it (0 top, 1 bottom); `flat`: its right end square
        auto shape = [&](float x, float y, float sw, float sh, auto colour, bool flat = false) {
            const float r = sh / 2;
            for (int row = 0; row < static_cast<int>(sh); ++row) {
                const float dy = std::abs(static_cast<float>(row) + 0.5f - r);
                const float in = r - std::sqrt(std::max(0.0f, r * r - dy * dy)); // (the round ends' inset at this row)
                const float len = sw - (flat ? 1 : 2) * in;
                if (len <= 0) continue;
                const Rgb c = colour((static_cast<float>(row) + 0.5f) / sh);
                SDL_SetRenderDrawColor(r_, static_cast<Uint8>(c.r), static_cast<Uint8>(c.g), static_cast<Uint8>(c.b), 255);
                const SDL_FRect line{x + in, y + static_cast<float>(row), len, 1};
                SDL_RenderFillRect(r_, &line);
            }
        };
        shape(f.x, f.y, f.w, f.h, [&](float) { return hex(0x000000); }); // (the outline)
        const float b = std::max(1.0f, std::round(f.h / 12));
        shape(f.x + b, f.y + b, f.w - 2 * b, f.h - 2 * b, [&](float t) { return lerp(hex(0x08090c), hex(0x262a33), t); });
        const float fill = (f.w - 2 * b) * std::clamp(share, 0.0f, 1.0f);
        if (fill >= (f.h - 2 * b) / 2) // (narrower than its round start: not drawn yet)
            shape(
                f.x + b, f.y + b, fill, f.h - 2 * b,
                [&](float t) {
                    return t < 0.5f ? lerp(hex(0xfff6c8), hex(0xffe06a), t * 2) : lerp(hex(0xe8a800), hex(0xffcf3a), t * 2 - 1);
                },
                share < 1.0f);
    }
    // A centred line at a height (a share of the window's), `scale` times the 8x8 font; its box in render pixels.
    SDL_FRect line(const std::string& text, float y, float scale, SDL_Color c) {
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(r_, &w, &h);
        const float tw = static_cast<float>(text.size()) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
        while (scale > 1 && tw * scale > static_cast<float>(w) * 0.95f) scale -= 1; // (a line wider than the window: smaller)
        SDL_SetRenderScale(r_, scale, scale);
        SDL_SetRenderDrawColor(r_, c.r, c.g, c.b, 255);
        const float x = (static_cast<float>(w) / scale - tw) / 2, ty = static_cast<float>(h) * y / scale;
        SDL_RenderDebugText(r_, x, ty, text.c_str());
        SDL_SetRenderScale(r_, 1, 1);
        return {x * scale, ty * scale, tw * scale, SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE * scale};
    }
    void draw(const std::string& why, int selected) {
        clear();
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(r_, &w, &h);
        const float small = h < 600 ? 1.0f : 2.0f;
        line("CHOOSE THE ROM SET", 0.22f, small * 2, kTitle);
        line("Spikeout needs the arcade's ROM set,", 0.36f, small, kText);
        line("spikeofe.zip, as MAME and Supermodel have it.", 0.41f, small, kText);
        if (!why.empty()) line(why, 0.48f, small, kProblem);
        static const char* kLabels[kButtons] = {"Choose the zip file", "Quit"};
        for (int i = 0; i < kButtons; ++i) {
            const SDL_FRect t = line(kLabels[i], 0.58f + 0.08f * static_cast<float>(i), small, i == selected ? kWhite : kText);
            const float pad = 8 * small;
            SDL_FRect box{t.x - 2 * pad, t.y - pad, t.w + 4 * pad, t.h + 2 * pad};
            boxes_[static_cast<std::size_t>(i)] = box;
            if (i == selected) {
                SDL_SetRenderDrawColor(r_, kTitle.r, kTitle.g, kTitle.b, 255);
                SDL_RenderRect(r_, &box);
            }
        }
        if (dialog_open_) line("Choose it in the window that opened.", 0.86f, small, kText);
        else line("Arrows and Enter, a pad, or the mouse", 0.86f, small, kText);
        SDL_RenderPresent(r_);
    }
    // The system's dialog (its answer comes on another thread: take_picked).
    void pick() {
        dialog_open_ = true;
        open_zip_dialog(&RomScreen::picked, this, window_);
    }
    static void SDLCALL picked(void* self, const char* const* files, int) {
        auto* s = static_cast<RomScreen*>(self);
        std::lock_guard guard(s->lock_);
        s->picked_ = files && files[0] ? std::string(files[0]) : std::string();
    }
    std::optional<std::string> take_picked() {
        std::lock_guard guard(lock_);
        auto p = std::move(picked_);
        picked_.reset();
        if (p) dialog_open_ = false;
        return p;
    }

    SDL_Window* window_;
    SDL_Renderer* r_ = nullptr;
    std::array<SDL_FRect, kButtons> boxes_{};
    std::mutex lock_;
    std::optional<std::string> picked_; // (empty: cancelled)
    bool dialog_open_ = false;
};

// The boards' screens side by side (2) or 2 x 2 (3, 4).
int grid_columns(std::size_t boards) { return boards == 1 ? 1 : 2; }
int grid_rows(std::size_t boards) { return boards <= 2 ? 1 : 2; }

std::string on_off(bool on) { return on ? "On" : "Off"; }
// (the question and the setting's words: tools/problem_report.hpp, part 2)
constexpr const char* kSendReportsText =
    "Any problem the game notices (a crash, the game or its start standing still, network games out of step) is sent to the "
    "project with what's needed to find its cause (the logs, the stacks, a network game's recording), locked so only the "
    "project can open them; and after each network game, its numbers (speed, delay, rollbacks, how long datagrams take, how busy this PC is) "
    "and buttons; how fast the game runs when you play alone, and this device's model; and a controller's layout if you set it "
    "up yourself. The numbers carry no names or internet addresses. "
    "It helps find and fix problems we can't see here.";

// The boards' EEPROM and backup RAM, kept between runs as a cabinet keeps
// them: nvram/board<N>.eeprom (64 words, high byte first) and
// nvram/board<N>.backup in the data folder. A missing or short file: a new
// board (the game sets its EEPROM up as it first starts).
void load_nvram(const std::string& folder, Shared& shared, std::size_t boards) {
    for (std::size_t b = 0; b < boards; ++b) {
        Screen& s = shared.screens[b];
        const std::string base = folder + "nvram/board" + std::to_string(b);
        std::ifstream e(base + ".eeprom", std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(e)), std::istreambuf_iterator<char>());
        s.eeprom.clear();
        if (bytes.size() == 128)
            for (std::size_t i = 0; i < 64; ++i)
                s.eeprom.push_back(static_cast<uint16_t>(static_cast<uint8_t>(bytes[2 * i]) << 8 | static_cast<uint8_t>(bytes[2 * i + 1])));
        std::ifstream r(base + ".backup", std::ios::binary);
        s.backup.assign(std::istreambuf_iterator<char>(r), std::istreambuf_iterator<char>());
        if (s.backup.size() != m3::Bus::kBackupRamSize) s.backup.clear();
    }
}

void save_nvram(const std::string& folder, const Shared& shared, std::size_t boards) {
    SDL_CreateDirectory((folder + "nvram").c_str());
    for (std::size_t b = 0; b < boards; ++b) {
        const Screen& s = shared.screens[b];
        const std::string base = folder + "nvram/board" + std::to_string(b);
        if (s.eeprom.size() == 64) {
            std::ofstream e(base + ".eeprom", std::ios::binary | std::ios::trunc);
            for (uint16_t w : s.eeprom) e.put(static_cast<char>(w >> 8)).put(static_cast<char>(w & 0xFF));
        }
        if (s.backup.size() == m3::Bus::kBackupRamSize) {
            std::ofstream r(base + ".backup", std::ios::binary | std::ios::trunc);
            r.write(reinterpret_cast<const char*>(s.backup.data()), static_cast<std::streamsize>(s.backup.size()));
        }
    }
}

// Network play from the menu: a game offered or joined, on this network
// (LAN discovery) or through the internet lobby, its players as they come,
// until it starts (then the window runs every board of it). Setting up
// through the lobby takes a few seconds, so it goes on a thread of its own.
struct NetGame {
    tools::InputTable table{net::kMaxSeats};
    std::unique_ptr<tools::NetPlay> play;
    std::unique_ptr<net::LobbyClient> lobby = std::make_unique<net::LobbyClient>(); // (another once its connection is gone)
    std::thread worker;
    tools::ListingKeeper keeper; // (hosting on the internet: the room's entry on the lobby)
    tools::RelayKeeper relay;    // (on the internet: a relay asked for again while there is none)
    bool addresses_changed = false; // (hosting: a relay come later, the lobby not told yet)
    bool host = false, internet = false, running = false;
    bool spectator = false; // (watching it: Session::watch)
    std::size_t listed_taken = 1; // (the host, on the internet: the players the lobby last heard of)
    int listed_stage = 0, listed_area = 0, listed_difficulty = 0;  // (and the game's stage and area it last heard of)
    uint8_t beacon_stage = 0, beacon_area = 0, beacon_difficulty = 0; // (the session's, for its beacons)
    std::atomic<bool> ready{false}, failed{false};
    std::chrono::steady_clock::time_point asked_at{}, told_at{}; // (joining or watching: since then no answer; last said then)
    mutable std::mutex lock;
    std::string status, code;
    std::string alone_from; // (gone on without this player, or "THE OTHERS": said with the room's new code once listed)
    bool room_gone = false; // (and that room no longer there: ours under its code)
    bool back_online = false; // (our own room, our connection gone a while: said once listed again)
    bool listed = false;      // (the host's choice: in the lobby's list, or by its code only)

    NetGame(uint64_t build) {
        play = std::make_unique<tools::NetPlay>(table, build, [this](const std::string& s) {
            std::printf("net: %s\n", s.c_str());
            set_status(s, true);
        });
    }
    ~NetGame() {
        keeper.drop(), relay.drop(); // (their threads use the session)
        if (worker.joinable()) worker.join();
        play.reset(); // (its thread first: it calls back into the table and the status)
    }
    net::Session& session() { return play->session(); }
    // What the room's page shows; in the log too as it changes (`logged`: the session's, printed already), so that a
    // report says why a join or a watch didn't happen (issue 18: the reason was only on the screen).
    void set_status(const std::string& s, bool logged = false) {
        std::lock_guard guard(lock);
        if (!logged && s != status) std::printf("net: shown: %s\n", s.c_str());
        status = s;
    }
    std::string get_status() const {
        std::lock_guard guard(lock);
        return status;
    }
    void fail(const std::string& why) {
        std::printf("net: failed: %s\n", why.c_str());
        failed = true;
        set_status(why, true);
    }
};

// This computer's player's name for the others: the one set in the menu,
// else its user's name (tools::clean_name's rules both).
std::string player_name(const tools::Settings& settings) {
    if (!settings.player_name.empty()) return settings.player_name;
    for (const char* var : {"USERNAME", "USER"})
        if (const char* v = std::getenv(var); v && *v)
            if (std::string name = tools::clean_name(v); !name.empty()) return name;
    return "PLAYER";
}

// An arcade link room's ring (docs/direct-connect.md; the owner's choices, 2026-11-17): the four cabinets always, 1P
// at the top and on round clockwise, a line for every pair coloured by its link's grade (the menu's .rl, .rs, .rn and
// .rt styles); seats not in this room grey, a seat in it nobody has taken "(FREE)"; seat `lit`'s links thick, with
// their times on them, the others thin and faint.
std::string direct_ring_rml(const net::DirectRoom::View& v, int lit) {
    static constexpr float kAt[4][2] = {{125, 32}, {218, 125}, {125, 218}, {32, 125}}; // (each seat's middle, dp)
    auto dp = [](float x) {
        char buf[24];
        std::snprintf(buf, sizeof buf, "%.1fdp", x);
        return std::string(buf);
    };
    std::string rml = "<div class=\"ring\">", times;
    for (int a = 0; a < 4; ++a)
        for (int b = a + 1; b < 4; ++b) {
            const float ax = kAt[a][0], ay = kAt[a][1], bx = kAt[b][0], by = kAt[b][1];
            const float len = std::hypot(bx - ax, by - ay), deg = std::atan2(by - ay, bx - ax) * 180.0f / 3.14159265f;
            const bool in = a < v.seats && b < v.seats && v.seat[a].present && v.seat[b].present;
            const auto& l = v.links[a][b];
            const tools::LinkGrade g = in ? tools::grade(l) : tools::LinkGrade::none;
            const bool on = in && (a == lit || b == lit);
            const char* look = !in || g == tools::LinkGrade::none || g == tools::LinkGrade::measuring ? "off"
                               : g == tools::LinkGrade::good                                          ? "g"
                               : g == tools::LinkGrade::warn                                          ? "y"
                                                                                                      : "r";
            rml += "<div class=\"rl " + std::string(look) + (on ? "" : " thin") + (in && !on ? " faint" : "") + "\" style=\"left: " +
                   dp(ax) + "; top: " + dp(ay - (on ? 2 : 1)) + "; width: " + dp(len) + "; transform: rotate(" + dp(deg).substr(0, dp(deg).size() - 2) +
                   "deg);\"></div>";
            if (on && l.direct && l.one_way_ms >= 0) {
                char t[24];
                std::snprintf(t, sizeof t, "%.1f ms", l.one_way_ms);
                times += "<div class=\"rt\" style=\"left: " + dp((ax + bx) / 2 - 28) + "; top: " + dp((ay + by) / 2 - 9) + ";\">" + t + "</div>";
            }
        }
    for (int s = 0; s < 4; ++s) {
        const bool in = s < v.seats;
        const std::string cls = std::string("rs") + (!in ? " out" : "") + (s == v.my_seat ? " me" : "") + (s == lit && in ? " sel" : "");
        rml += "<div class=\"" + cls + "\" style=\"left: " + dp(kAt[s][0] - 22) + "; top: " + dp(kAt[s][1] - 22) + ";\">" +
               std::to_string(s + 1) + "P</div>";
        std::string name = !in ? "-" : v.seat[s].present ? v.seat[s].name : "(FREE)";
        for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (name.size() > 12) name.resize(12);
        rml += "<div class=\"rn" + std::string(in ? "" : " out") + "\" style=\"left: " + dp(kAt[s][0] - 45) + "; top: " +
               dp(s == 0 ? kAt[s][1] - 44 : kAt[s][1] + 24) + ";\">" + name + "</div>";
    }
    return rml + times + "</div>";
}

// And its pings (the owner's choice, 2026-11-18: a dot from seat `lit` out to each player it is linked to and back, as
// the room's own pings), in the ring's moving layer (MenuPage::side_fx): the same only while the lit links are.
std::string direct_ring_fx_rml(const net::DirectRoom::View& v, int lit) {
    static constexpr float kAt[4][2] = {{125, 32}, {218, 125}, {125, 218}, {32, 125}}; // (as direct_ring_rml's)
    auto dp = [](float x) {
        char buf[24];
        std::snprintf(buf, sizeof buf, "%.1f", x);
        return std::string(buf);
    };
    if (lit < 0 || lit >= v.seats || !v.seat[lit].present) return {};
    std::string rml;
    for (int o = 0; o < v.seats; ++o) {
        if (o == lit || !v.seat[o].present || !v.links[lit][o].direct || v.links[lit][o].one_way_ms < 0) continue;
        const float ax = kAt[lit][0], ay = kAt[lit][1], bx = kAt[o][0], by = kAt[o][1];
        const float whole = std::hypot(bx - ax, by - ay), deg = std::atan2(by - ay, bx - ax) * 180.0f / 3.14159265f;
        constexpr float kEdge = 26; // (from edge to edge of the seats' circles: the dot never over a seat's name)
        const float sx = ax + (bx - ax) / whole * kEdge, sy = ay + (by - ay) / whole * kEdge, len = whole - 2 * kEdge;
        rml += "<div class=\"rfx\" style=\"left: " + dp(sx) + "dp; top: " + dp(sy) + "dp; width: " + dp(len) + "dp; transform: rotate(" +
               dp(deg) + "deg);\"><div class=\"rping\"><div class=\"rglow2\"></div><div class=\"rglow1\"></div><div class=\"rcore\"></div></div></div>";
    }
    return rml;
}

// The effects' and the music's volumes (percent), under the overall one.
int effects_volume(const tools::Settings& s) { return s.sound_volume * s.volume / 100; }
int music_volume(const tools::Settings& s) { return s.music_volume * s.volume / 100; }

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // A Windows program (no console window of its own: WIN32_EXECUTABLE). Its messages go where they're sent (a
    // script's file), else to the console it was started from, if any; started from Explorer, nowhere.
    auto std_handle_set = [](DWORD which) {
        const HANDLE h = GetStdHandle(which);
        return h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
    };
    if (!std_handle_set(STD_OUTPUT_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        if (!std_handle_set(STD_ERROR_HANDLE)) freopen_s(&f, "CONOUT$", "w", stderr);
    }
#endif
    // The in-game update (src/net/install.hpp): --version prints the version and quits (the update runs a download
    // that way before using it: it starts here, and is the version offered); a start after an update gets a note of
    // it (--updated-from, --update-failed with --update-why, --went-back-from). The rest of the command line is kept,
    // to start another version with.
    std::string updated_from, update_failed, update_why, went_back_from;
    std::vector<std::string> pass_on;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--version") {
            std::printf("spikeout %s\n", net::kVersion);
            std::fflush(stdout);
            return 0;
        }
        std::string* note = a == "--updated-from" ? &updated_from : a == "--update-failed" ? &update_failed
                            : a == "--update-why" ? &update_why : a == "--went-back-from" ? &went_back_from : nullptr;
        if (note && i + 1 < argc) *note = argv[++i];
        else pass_on.push_back(a);
    }
    const char* dir = nullptr;
    std::string record_path, load_state;
    int scale = 0, cli_render_scale = 0, cli_sound = -1, cli_music = -1;
    bool real_netboard = true, old_link = false, fog_over_nothing = false;
    bool net_save_key = false; // --net-save-key
    Shared::OneBoard net_one_board = Shared::OneBoard::automatic; // --net-every-board, --net-one-board (Auto: the default)
    uint64_t net_rollback = 0; // --net-rollback N (tools::rollback; every board here: no one board then)
    bool net_rollback_forced = false; // (--net-rollback given: not chosen by itself)
    int cli_net_delay = -1;           // --net-delay N: the input delay forced (tests; -1: Auto)
    uint64_t max_frames = 0;
    bool mute = false, cli_quads = false, cli_smooth = false, cli_smooth_log = false, midi_burst = false, dma_instant = false, use_gpu = true, cli_soft_3d = false, fifo = false,
         sleep_pacing = false, list_audio = false;
    std::size_t boards = 1;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--scale" && i + 1 < argc) scale = std::max(1, std::atoi(argv[++i]));
        else if (arg == "--netboard" && i + 1 < argc) real_netboard = std::string(argv[++i]) == "real";
        else if (arg == "--net-old-link") old_link = true;
        else if (arg == "--net-save-key") net_save_key = true; // (F9 in network play: every cabinet in a file, for gamerun)
        else if (arg == "--net-one-board") net_one_board = Shared::OneBoard::always;
        else if (arg == "--net-every-board") net_one_board = Shared::OneBoard::never;
        else if (arg == "--net-auto-board") net_one_board = Shared::OneBoard::automatic;
        else if (arg == "--net-rollback" && i + 1 < argc) net_rollback = std::strtoull(argv[++i], nullptr, 0), net_rollback_forced = true;
        else if (arg == "--net-delay" && i + 1 < argc) cli_net_delay = std::clamp(std::atoi(argv[++i]), 0, 8);
        else if (arg == "--no-idle-skip") m3::games::set_idle_skip(false), m3::CommBoard::set_wait_skip(false); // (the vblank wait and the network board's waits spun, as before)
        else if (arg == "--no-net-idle-skip") m3::CommBoard::set_wait_skip(false); // (the network board's only)
        else if (arg == "--fog-over-nothing") fog_over_nothing = true;
        else if (arg == "--frames" && i + 1 < argc) max_frames = std::strtoull(argv[++i], nullptr, 0);
        else if (arg == "--boards" && i + 1 < argc)
            boards = std::clamp<std::size_t>(std::strtoull(argv[++i], nullptr, 0), 1, kMaxBoards);
        else if (arg == "--quads") cli_quads = true;
        else if (arg == "--smooth") cli_smooth = true;
        else if (arg == "--record" && i + 1 < argc) record_path = argv[++i];
        else if (arg == "--load-state" && i + 1 < argc) load_state = argv[++i];
        else if (arg == "--smooth-log") cli_smooth = cli_smooth_log = true;
        else if (arg == "--midi-burst") midi_burst = true;
        else if (arg == "--dma-instant") dma_instant = true;
        else if (arg == "--mute") mute = true;
        else if (arg == "--no-gpu") use_gpu = false;
        else if (arg == "--soft-3d") cli_soft_3d = true;
        else if (arg == "--fifo") fifo = true;
        else if (arg == "--sleep-pacing") sleep_pacing = true;
        else if (arg == "--list-audio") list_audio = true;
        else if (arg == "--render-scale" && i + 1 < argc) cli_render_scale = std::clamp(std::atoi(argv[++i]), 1, tools::kMaxRenderScale);
        else if (arg == "--sound-volume" && i + 1 < argc) cli_sound = std::clamp(std::atoi(argv[++i]), 0, 200);
        else if (arg == "--music-volume" && i + 1 < argc) cli_music = std::clamp(std::atoi(argv[++i]), 0, 200);
        else if ((arg == "--updated-from" || arg == "--update-failed" || arg == "--update-why" || arg == "--went-back-from") && i + 1 < argc)
            ++i; // (read above)
        else if (!dir) dir = argv[i];
    }
    if (list_audio) { // the sound outputs, with the channels each has (front and rear apart need 4)
        if (!SDL_Init(SDL_INIT_AUDIO)) return 1;
        int n = 0;
        SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
        for (int i = 0; i < n; ++i) {
            SDL_AudioSpec spec{};
            int frames = 0;
            const bool known = SDL_GetAudioDeviceFormat(ids[i], &spec, &frames);
            std::printf("%s: %d channels\n", SDL_GetAudioDeviceName(ids[i]), known ? spec.channels : 0);
        }
        SDL_free(ids);
        SDL_AudioSpec spec{};
        int frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &frames))
            std::printf("(the default output: %d channels)\n", spec.channels);
        SDL_Quit();
        return 0;
    }
    // (usage: spikeout [<rom zip or folder>] [--scale N] [--netboard sim|real] [--frames N] [--mute] [--quads]
    //   [--midi-burst] [--dma-instant] [--sound-volume N] [--music-volume N] [--boards N] [--no-gpu] [--soft-3d]
    //   [--render-scale N] [--fifo] [--sleep-pacing]; spikeout --list-audio. No ROM given: the one chosen before, in
    //   settings.ini, else chosen in the window)
    if (scale == 0) scale = boards == 1 ? 2 : 1;

    const int cols = grid_columns(boards), rows = grid_rows(boards);
    const int width = kWidth * cols, height = kHeight * rows;
    // Player reports (tools/player_report.hpp): what the window prints kept in spikeout.log in the data folder (the run
    // before in spikeout-prev.log), a crash report there if it crashes. SPIKEOUT_LOG=0: no log file (tests running
    // several windows from one folder).
    const std::string report_folder = tools::data_folder();
    const char* log_env = std::getenv("SPIKEOUT_LOG");
    if (!(log_env && log_env[0] == '0')) tools::report::start_log(report_folder);
    tools::report::catch_crashes(report_folder, net::kVersion);
    tools::report::name_thread("the window (its main thread)");
    const std::string last_crash = tools::report::last_crash(report_folder);
    // The in-game update: a new version that stopped twice before its first picture is gone back on here (the one
    // before started instead); leftovers of an update deleted.
    const std::optional<net::install::Place> install_place = net::install::here();
    if (install_place) {
        net::install::tidy(*install_place);
        if (net::install::on_start(*install_place, pass_on) == net::install::Start::quit) return 0;
    }
    auto start_went_well = [&] { // (this version reached its first picture, or closed normally)
        if (install_place) net::install::mark(*install_place, net::install::Mark::ok);
    };
#ifdef SPIKEOUT_IOS
    // (an iPad: landscape only, the home bar hidden until swiped, the screen kept on while playing)
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "2");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
    constexpr SDL_WindowFlags kWholeScreen = SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_BORDERLESS;
#else
    constexpr SDL_WindowFlags kWholeScreen = 0;
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "spikeout: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    tools::report::watch_controllers(); // (each controller as SDL finds it: the log says what it is, and if SDL can read it)
    // (more layouts, then a generic one for any joystick still without: arcade sticks SDL didn't know, issue #11)
#ifdef SPIKEOUT_GPU
    tools::pads::load_layouts(ui::assets::controller_db.data, ui::assets::controller_db.size, tools::data_folder());
#else
    tools::pads::load_layouts(nullptr, 0, tools::data_folder());
#endif
    tools::pads::make_generic_layouts();
    std::printf("spikeout: version %s\n%s%s", net::kVersion, tools::report::system_lines().c_str(),
                tools::report::controllers_now().c_str());
    if (!last_crash.empty()) std::printf("spikeout: the last run crashed: %s.txt in the data folder\n", last_crash.c_str());
    // Problems the game notices (tools/problem_report.hpp): each a locked bundle in saves/, Report a problem takes them in,
    // and sent if the player said yes. From here on, so that the start is watched too (issue 16: a first start standing
    // still at "PREPARING THE GAME", nothing kept): each step said in the log, and a stack of every thread if one stands
    // still too long (Watchdog::set_step; the start's steps take longer than a frame, so a longer limit).
    std::atomic<Shared*> report_shared{nullptr}; // (the game's counts: once it's made, below)
    tools::problems::Saver problems;
    problems.start(report_folder, "Spikeout " + std::string(net::kVersion) + "\n" + tools::report::system_lines(), [&report_shared] {
        // (atomics only: this runs on the saving thread; the rest is in the log's last lines)
        const Shared* s = report_shared.load();
        if (!s) return std::string("(the game not set up yet)\n");
        // (and what the boards waited for, if a wait went on a second or more lately: which player a room stood still for)
        const std::string waited = tools::InputTable::last_long_wait();
        // (the room: its session's id, random, the same on every PC in it: reports from one room matched up)
        const uint64_t room = s->room_id.load();
        return "input delay " + std::to_string(s->input_delay.load()) +
               (s->one_board_frame.load() != ~0ull ? ", one board here" : ", every board here") + ", the shown board at frame " +
               std::to_string(s->shown_frame.load()) + (room ? ", room " + tools::hex64(room) : std::string()) + "\n" +
               (waited.empty() ? "" : waited + "\n");
    });
    tools::problems::Watchdog watchdog;
    watchdog.start(problems, [&report_shared] {
        const Shared* s = report_shared.load();
        return s ? s->shown_frame.load() : uint64_t{0};
    });
    // (each step of the start: in the log, and the watchdog's; kStartSeconds without a beat is a "startup" problem)
    constexpr int kStartSeconds = 60;
    auto start_step = [&watchdog](const char* step) {
        std::printf("start: %s\n", step);
        watchdog.beat_here();
        watchdog.set_step(step, kStartSeconds);
    };
    // (tests: SPIKEOUT_TEST_BARS=PERCENT[,seat]: the progress bars shown at that share, their look checked: the
    // preparing screen 2 s at the start, then the joining screen's, or a joining seat's)
    const int test_bars = std::getenv("SPIKEOUT_TEST_BARS") ? std::atoi(std::getenv("SPIKEOUT_TEST_BARS")) : -1;
    const bool test_bars_seat = test_bars >= 0 && std::strstr(std::getenv("SPIKEOUT_TEST_BARS"), "seat") != nullptr;
    // (tests: SPIKEOUT_TEST_START_HANG=SECONDS stands the start still that long at its first step)
    const int test_start_hang = std::getenv("SPIKEOUT_TEST_START_HANG") ? std::atoi(std::getenv("SPIKEOUT_TEST_START_HANG")) : 0;
    watchdog.arm(true);
    // Tests: SPIKEOUT_TEST_VIRTUAL_PAD=1 connects a pad that isn't there (SDL's virtual joystick: no buttons
    // pressed), for the menu's pad pages on a computer with none.
    // =stick: an arcade stick SDL has no layout for (12 buttons, 2 axes, a hat; issue #11), its button 1 and its hat's
    // right held from the start: given the generic layout, Beat (A) and Right reach the game.
    if (const char* virtual_pad = std::getenv("SPIKEOUT_TEST_VIRTUAL_PAD")) {
        const bool stick = std::string(virtual_pad) == "stick";
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = stick ? SDL_JOYSTICK_TYPE_UNKNOWN : SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = stick ? 2 : SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = stick ? 12 : SDL_GAMEPAD_BUTTON_COUNT;
        desc.nhats = stick ? 1 : 0;
        desc.name = stick ? "Virtual arcade stick (test)" : "Virtual pad (test)";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        if (!id) std::fprintf(stderr, "spikeout: virtual pad: %s\n", SDL_GetError());
        else if (stick)
            if (SDL_Joystick* j = SDL_OpenJoystick(id)) { // (kept open: what it holds stays held)
                SDL_SetJoystickVirtualButton(j, 0, true);
                SDL_SetJoystickVirtualHat(j, 0, SDL_HAT_RIGHT);
            }
        tools::pads::make_generic_layouts(); // (it came after the first look)
    }

    // The settings, and the command line over them.
    const std::string settings_path = tools::data_folder() + "settings.ini";
    tools::Settings settings = tools::load_settings(settings_path);
    // Whether a newer version is out (GitHub's release list, on its own thread; the menu says so). Not for builds that
    // aren't releases ("-dev"); SPIKEOUT_UPDATE_AS=VERSION: as if this were that version (tests).
    std::string version = net::kVersion;
    if (const char* e = std::getenv("SPIKEOUT_UPDATE_AS"); e && *e) version = e;
    net::UpdateCheck update_check;
    std::optional<net::Release> newer_version;
    bool update_told = false;
    // Installing it from the menu (src/net/install.hpp; docs/updating.md): downloaded and checked on a thread, then
    // the game closed and started again as it (or, Game > Go back, as the version before). SPIKEOUT_UPDATE_INSTALL=0:
    // never offered (tests).
    net::install::Download update_download;
    enum class UpdateExit { none, restart, go_back } update_exit = UpdateExit::none;
    const bool update_install_off = [] {
        const char* e = std::getenv("SPIKEOUT_UPDATE_INSTALL");
        return e && e[0] == '0';
    }();
    bool update_noted = false; // (the note of an update at this start said)
    auto update_stage_seen = net::install::Download::Stage::idle;
    uint64_t update_percent_seen = 0; // (the page made again at each 1% of the download: its bar moves)
    auto update_percent = [&update_download] {
        const uint64_t total = update_download.total();
        return total ? update_download.done() * 100 / total : uint64_t{0};
    };
    // Detailed logging (the menu's, from the next start): the network and timing lines (SPIKEOUT_NET_DEBUG) in the log
    if (settings.detailed_log && !std::getenv("SPIKEOUT_NET_DEBUG")) {
#ifdef _WIN32
        _putenv_s("SPIKEOUT_NET_DEBUG", "1");
#else
        setenv("SPIKEOUT_NET_DEBUG", "1", 0);
#endif
        std::printf("spikeout: detailed logging on\n");
    }
    if (net::UpdateCheck::available() && settings.check_updates && !net::dev_build(version)) update_check.start(version);
    if (cli_render_scale) settings.render_scale = cli_render_scale;
    if (cli_quads) settings.quads = true;
    if (cli_smooth) settings.smooth_motion = true;
    if (cli_soft_3d) settings.gpu_3d = false;
    if (cli_sound >= 0) settings.sound_volume = cli_sound;
    if (cli_music >= 0) settings.music_volume = cli_music;
    const bool test_run = max_frames != 0; // (writes no settings)
    const bool report_test = std::getenv("SPIKEOUT_TEST_REPORTS") != nullptr; // (tests: reports sent in a --frames run too)

    start_step("making the window");
    if (test_start_hang > 0) std::this_thread::sleep_for(std::chrono::seconds(test_start_hang));
    // (hidden until the ROM set is read, as before it was made after; shown at once if one must be chosen)
    // (the size and place it was last left at, if any (a player's wish: not set again every start); test runs: the
    // usual size, so their pictures don't depend on a settings file)
    const bool remembered = !test_run && settings.window_w >= 160 && settings.window_h >= 120;
    SDL_Window* window = SDL_CreateWindow("Spikeout: Final Edition", remembered ? settings.window_w : width * scale,
                                          remembered ? settings.window_h : height * scale,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | kWholeScreen |
                                              (remembered && settings.window_maximized ? SDL_WINDOW_MAXIMIZED : 0));
    if (!window) {
        std::fprintf(stderr, "spikeout: %s\n", SDL_GetError());
        return 1;
    }
    // (the in-game update: a version just put in place has started; the one before stops waiting for it)
    if (install_place) net::install::mark(*install_place, net::install::Mark::alive);
    if (remembered && settings.window_x != tools::Settings::kNoPlace && settings.window_y != tools::Settings::kNoPlace) {
        // (only where its title bar is still on a display: one unplugged since leaves the system's place)
        // (SDL_GetDisplayForPoint gives the nearest display for a point on none: each display's bounds looked at here)
        const SDL_Point at{settings.window_x + 40, settings.window_y + 10};
        bool on_display = false;
        int count = 0;
        if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
            for (int i = 0; i < count && !on_display; ++i) {
                SDL_Rect r;
                on_display = SDL_GetDisplayBounds(displays[i], &r) && SDL_PointInRect(&at, &r);
            }
            SDL_free(displays);
        }
        if (on_display) SDL_SetWindowPosition(window, settings.window_x, settings.window_y);
    }
    // The app's icon (its title bar and taskbar; macOS's Dock too; the .exe's own is its resource on Windows).
    if (SDL_Surface* icon = SDL_LoadPNG_IO(SDL_IOFromConstMem(ui::assets::app_icon_png.data, ui::assets::app_icon_png.size), true)) {
        SDL_SetWindowIcon(window, icon);
        SDL_DestroySurface(icon);
    }
    if (settings.fullscreen && !test_run) SDL_SetWindowFullscreen(window, true);

    // Shown through the GPU (Vulkan, Direct3D 12, Metal) when there is one SDL can use, otherwise through SDL's 2D
    // renderer. Opened now, before the start's first screen, and the window's for its whole life: the start's screens
    // (the ROM set's, the JIT's) are the menu's (issue 16: a window drawn into with the 2D renderer and then given to
    // the GPU was refused by Vulkan on some PCs, the start frozen). Without one, the 2D renderer from the start, kept.
#ifdef SPIKEOUT_GPU
    auto gpu_device = std::make_unique<gpu::Device>();
    auto presenter = std::make_unique<gpu::Presenter>();
    bool on_gpu = false;
    ui::Menu menu;
    bool menu_ready = false;
    if (use_gpu) {
        SDL_ShowWindow(window); // (shown before it's claimed, as it always was)
        start_step("opening the GPU");
        on_gpu = gpu_device->open(window, fifo) && presenter->open(*gpu_device);
        start_step(on_gpu ? "the GPU is ready" : "no GPU");
        if (on_gpu) {
            presenter->set_look(settings.crt_colours, settings.screen_filter);
            presenter->set_layers(settings.layers_2d, settings.layers_softness[settings.layers_2d]);
            tools::report::set_gpu(gpu_device->description()); // (reports and Report a problem say which card)
            std::printf("spikeout: drawing with the GPU (%s, %s): %s\n", gpu_device->driver(),
                        gpu_device->mailbox() ? "mailbox" : "vsync", gpu_device->description().c_str());
            // The menu, over the picture (and the start's screens).
            menu_ready = menu.init(gpu_device->get(), window);
            if (menu_ready) {
                menu.set_footer(std::string("Spikeout: Final Edition recomp ") + net::kVersion);
                // (a Back button on every page: some had no other way out for a finger; SPIKEOUT_TEST_TOUCH_BACK=1: the
                // same on a computer, to see it)
                menu.set_touch_back(kTouchDevice || std::getenv("SPIKEOUT_TEST_TOUCH_BACK") != nullptr);
                presenter->overlay = [&](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* swapchain, uint32_t w, uint32_t h) {
                    menu.render(cmd, swapchain, w, h);
                };
            } else {
                std::printf("spikeout: no menu (%s)\n", menu.error().c_str());
            }
        } else { // (the owner's choice, 2026-11-02: a device without one doesn't run the game; --no-gpu still draws without)
            const std::string why = gpu_device->error();
            std::printf("spikeout: no GPU (%s)\n", why.c_str());
            tools::report::set_gpu("none (" + why + ")");
            presenter.reset(); // (nothing drawn into the window yet: SDL's 2D renderer says so)
            gpu_device.reset();
            watchdog.arm(false); // (the player reading it: no time limit)
            show_no_gpu(window);
            SDL_DestroyWindow(window);
            SDL_Quit();
            return 1;
        }
    }
    // (the start's way out before the game: the menu and the GPU let go before the window)
    auto close_gpu = [&] {
        if (presenter) presenter->overlay = nullptr;
        menu.shutdown();
        presenter.reset();
        gpu_device.reset();
    };
#else
    const bool on_gpu = false;
    const bool menu_ready = false;
    (void)use_gpu;
    auto close_gpu = [] {};
#endif
    SDL_Renderer* start_renderer = nullptr; // (without the GPU: the start's 2D renderer, if it made one, the game's)

    // The ROM set: the command line's, else the one chosen before (settings.ini), else chosen here (the release
    // checklist's picker: a zip or a folder, remembered). One that can't be used: chosen again, said why.
    m3::RomSet roms;
    std::string rom_in_use; // (its location, UTF-8: the menu shows it)
    std::filesystem::path jit_cache_in_use; // (the JIT build: the translation's folder; empty: not kept, or the C++ build)
    {
        const bool given = dir != nullptr;
        std::filesystem::path rom_path = given ? std::filesystem::path(dir) : utf8_path(settings.rom_path);
        RomScreen screen(window);
#ifdef SPIKEOUT_GPU
        if (on_gpu) screen.use_gpu(presenter.get(), menu_ready ? &menu : nullptr);
#endif
        if (test_bars >= 0) // (tests: the preparing screen's bar, 2 s)
            for (auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2); std::chrono::steady_clock::now() < until;) {
                for (SDL_Event e; SDL_PollEvent(&e);) {
                }
                screen.preparing(static_cast<float>(test_bars) / 100.0f, "Part 19 of 48");
                SDL_Delay(16);
            }
        std::string why;
        for (bool chosen = false;; chosen = true) {
            if (!rom_path.empty()) {
                why = rom_problem(rom_path);
                if (why.empty()) {
                    start_step("reading the ROM set");
                    screen.loading();
                    try {
                        roms = m3::load_rom_set(m3::games::kSpikeoutFinalEdition, rom_path);
                        // (refused unless every file is the known set's, by CRC: the game's code is compiled from
                        // that program ROM, and a different one would run the wrong code, unnoticed; the owner's
                        // choice, 2026-11-04. gamerun and romcheck still load such sets, as before)
                        std::size_t differ = 0;
                        for (const m3::RomFileReport& r : roms.report) {
                            differ += r.status == m3::RomFileStatus::WrongChecksum;
                            if (r.status == m3::RomFileStatus::WrongChecksum)
                                std::printf("spikeout: %s's CRC is %08x, not %08x\n", r.name.c_str(), r.actual_crc, r.expected_crc);
                        }
                        if (roms.complete() && differ == 0) break;
                        why = differ != 0 ? std::to_string(differ) + (differ == 1 ? " file differs" : " files differ") +
                                                " from the real set (a bad dump?)."
                                          : "Some of its files can't be read.";
                    } catch (const std::exception& e) {
                        std::printf("spikeout: %s\n", e.what());
                        why = "It can't be read (a damaged zip?).";
                    }
                }
                std::printf("spikeout: the ROM set at %s: %s\n", path_utf8(rom_path).c_str(), why.c_str());
            }
            if (given && !chosen) { // (a script's or a shortcut's: said, not asked)
                std::fprintf(stderr, "spikeout: ROM set incomplete; run romcheck for details\n");
                close_gpu();
                return 1;
            }
            watchdog.arm(false); // (the player choosing: no time limit)
            const auto picked = screen.choose(why);
            watchdog.arm(true);
            if (!picked) {
                start_went_well();
                screen.close();
                close_gpu();
                SDL_DestroyWindow(window);
                SDL_Quit();
                return 0;
            }
            rom_path = *picked;
        }
        const std::string chosen = path_utf8(rom_path);
        if (!given && chosen != settings.rom_path) { // (one chosen here kept; the command line's never written)
            settings.rom_path = chosen;
            if (!test_run) tools::save_settings(settings_path, settings);
        }
        std::printf("spikeout: ROM set %s\n", chosen.c_str());
        rom_in_use = chosen;
#ifdef SPIKEOUT_JIT
        // The game's code, translated from this ROM set by the JIT on another thread: the first start (or a new
        // set or version) ~15 s on every core, behind a screen with how far it is; later starts load it from the
        // cache folder in a fraction of a second (no screen: shown only after 0.3 s). Kept in the data folder's
        // jit-cache unless the settings or SPIKEOUT_JIT_CACHE say elsewhere; translations of other sets deleted.
        std::atomic<int> step{0};
        std::atomic<unsigned> done{0}, total{0};
        std::atomic<bool> cancel{false}, finished{false};
        std::string error;
        jit::Options jo;
        jo.cancel = &cancel;
        jo.prune = true;
        if (!settings.jit_cache.empty()) jo.cache_dir = utf8_path(settings.jit_cache);
        else if (const char* e = std::getenv("SPIKEOUT_JIT_CACHE"); !e || !*e) jo.cache_dir = utf8_path(tools::data_folder() + "jit-cache");
        start_step("translating the game from the ROM set (the JIT)");
        watchdog.set_step("translating the game from the ROM set (the JIT)", 2 * kStartSeconds); // (a part can take a while on a slow PC)
        jo.progress = [&](const jit::Progress& p) {
            watchdog.beat(); // (each step and part done: not standing still)
            step = static_cast<int>(p.step);
            if (p.step == jit::Step::Compile) total = p.total, done = p.done;
        };
        std::thread worker([&] {
            tools::report::name_thread("the game's translation (the JIT)");
            try {
                const jit::Report report = jit::prepare(m3::games::kSpikeoutFinalEdition, roms, jo);
                jit_cache_in_use = report.cache_path;
            } catch (const jit::Cancelled&) {
            } catch (const std::exception& e) {
                error = e.what();
            }
            finished = true;
        });
        const auto began = std::chrono::steady_clock::now();
        bool quit = false;
        while (!finished) {
            for (SDL_Event e; SDL_PollEvent(&e);)
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) quit = true, cancel = true;
            if (!quit && std::chrono::steady_clock::now() - began > std::chrono::milliseconds(300)) {
                // (the compile is nearly all of the time: the analysis and IR take the first 10%, linking the last 2%)
                const unsigned n = total, d = done;
                const auto s = static_cast<jit::Step>(step.load());
                const float share = s == jit::Step::Compile && n ? 0.10f + 0.88f * static_cast<float>(d) / static_cast<float>(n)
                                    : s == jit::Step::Load   ? 0.98f
                                    : s == jit::Step::Ir     ? 0.05f
                                                             : 0.0f;
                const std::string doing = s == jit::Step::Compile ? "Part " + std::to_string(d) + " of " + std::to_string(n)
                                          : s == jit::Step::Load  ? "Starting..."
                                                                  : "Reading the game's code...";
                screen.preparing(share, doing);
            }
            SDL_Delay(16);
        }
        worker.join();
        if (quit) {
            start_went_well();
            screen.close();
            close_gpu();
            SDL_DestroyWindow(window);
            SDL_Quit();
            return 0;
        }
        if (!error.empty()) {
            std::fprintf(stderr, "spikeout: the game couldn't be translated: %s\n", error.c_str());
            const std::string text = "The game couldn't be translated from the ROM set:\n" + error;
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Spikeout", text.c_str(), window);
            screen.close();
            close_gpu();
            SDL_DestroyWindow(window);
            SDL_Quit();
            return 1;
        }
#elif defined(SPIKEOUT_INTERP)
        // The game's code read from this ROM set and decoded for the interpreter: a second or two, nothing kept.
        start_step("reading the game's code from the ROM set (the interpreter)");
        screen.preparing(0.5f, "Reading the game's code...");
        try {
            const interp::Report report = interp::prepare(m3::games::kSpikeoutFinalEdition, roms, false);
            std::printf("spikeout: the game's code read in %.2f s (%zu functions, %zu blocks)\n", report.total_s, report.functions,
                        report.blocks);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "spikeout: the game's code couldn't be read: %s\n", e.what());
            const std::string text = std::string("The game's code couldn't be read from the ROM set:\n") + e.what();
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Spikeout", text.c_str(), window);
            screen.close();
            close_gpu();
            SDL_DestroyWindow(window);
            SDL_Quit();
            return 1;
        }
#endif
        start_step("closing the start screen");
        screen.done(); // (the GPU's: the menu's loading screen taken off)
        start_renderer = screen.take_renderer(); // (without it: the start's 2D renderer kept for the game)
    }
    SDL_ShowWindow(window);
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;
    if (!on_gpu) {
        renderer = start_renderer ? start_renderer : SDL_CreateRenderer(window, nullptr);
        if (!renderer) {
            std::fprintf(stderr, "spikeout: %s\n", SDL_GetError());
            return 1;
        }
        SDL_SetRenderVSync(renderer, 1);
        SDL_SetRenderLogicalPresentation(renderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
    }

    Shared shared;
    if (!last_crash.empty()) shared.say("THE LAST RUN CRASHED: ESC > GAME > REPORT A PROBLEM", 12);
    // (the problem saver and the watchdog, from the start on: their counts from here; none once `shared` is gone)
    report_shared = &shared;
    struct Unshare {
        std::atomic<Shared*>& p;
        ~Unshare() { p = nullptr; }
    } unshare{report_shared};
    shared.problems = &problems, shared.watchdog = &watchdog;
    tools::history::History::get().start(tools::report::detail::utf8(report_folder + "last-game.txt"), [] {
        return [w = std::make_shared<tools::PcWatch>()] { return w->sample(); };
    });
    struct EndHistory { // (its thread ended before anything it might say things to)
        ~EndHistory() { tools::history::History::get().stop(); }
    } end_history;
    tools::solo::Solo solo_report; // (a game played alone: its speed, a line a minute; started at the first picture)
    // A crash of the run before: a bundle too, with its report and dump.
    if (!last_crash.empty()) {
        tools::problems::Note n{"crash", "the run before crashed: " + last_crash, 0, {}, {}, {}};
        for (const char* ext : {".txt", ".dmp"}) {
            const std::filesystem::path p = tools::report::detail::utf8(report_folder + last_crash + ext);
            std::error_code ec;
            if (std::filesystem::exists(p, ec)) n.files.push_back({last_crash + ext, tools::report::detail::read_all(p)});
        }
        problems.note(std::move(n));
    }
    // (part 2: what waits sent to the project, if the player said yes: now, before any game, and after each network game)
    tools::problems::Sender report_sender;
    std::atomic<bool> net_game_on{false}; // (a network game running: the sender stops between files, the rest after it)
    auto send_reports = [&] {
        if (settings.send_reports < 1 || !net::report::available() || (test_run && !report_test)) return;
        report_sender.send(
            report_folder,
            [](const std::string& what, const std::string& body, const std::string& type) {
                const net::report::Sent s = net::report::upload(what, body, type, net::kVersion);
                if (!s.ok) std::printf("reports: not sent: %s\n", s.error.c_str());
                return s.ok;
            },
            [&net_game_on] { return !net_game_on.load(); }, settings.send_reports >= 2);
    };
    send_reports();
    shared.boards = boards;
    shared.roms = &roms;
    shared.max_frames = max_frames;
    shared.record_path = record_path;
    shared.load_path = shared.last_state = load_state;
    shared.real_netboard = real_netboard;
    shared.old_link = old_link;
    shared.net_save_key = net_save_key;
    shared.one_board = net_one_board;
    shared.rollback_frames = shared.rollback_wanted = net_rollback;
    shared.fog_over_nothing = fog_over_nothing;
    shared.quads = settings.quads;
    shared.midi_burst = midi_burst;
    shared.dma_instant = dma_instant;
    shared.sleep_pacing = sleep_pacing;
    tools::VoiceTap voice_tap(m3::Scsp::kSampleRate); // (team voice, before the sound: its audio thread mixes from it until it goes)
    std::unique_ptr<Sound> sound;
    auto speaker_setup = [&] { return SpeakerSetup{settings.speakers, settings.front_output, settings.rear_output}; };
    start_step("setting up the sound");
    if (!mute) sound = std::make_unique<Sound>(roms, effects_volume(settings), music_volume(settings), speaker_setup());
    shared.sound = sound.get();
    // Team voice (tools/voice_chat.hpp): the voices mixed into the game's own output, what it played given back to the
    // echo canceller; with no sound, an output of their own
    tools::VoiceChat voice_chat;
    tools::MicTest mic_test; // (Sound > Microphone test: the microphone only while its page is shown)
    bool mic_hear = false; // (its Hear yourself: off again whenever its page is left)
    bool voice_toggled = false; // (Voice mode Toggle: the microphone switched on by Push-to-talk)
    if (sound) sound->set_voice_tap(&voice_tap), voice_chat.set_tap(&voice_tap);

#ifdef SPIKEOUT_GPU
    // The game on a monitor connected to the iPad, the iPad's own window its controls (tools/external_screen.hpp): the
    // window the game is drawn in, and the picture shape there.
    tools::ExternalScreen external;
    auto game_window = [&] { return external.window() ? external.window() : window; };
    auto picture_shape = [&]() -> int& { return external.window() ? settings.external_shape : settings.picture_shape; };
    if (presenter && menu_ready) // (the iPad's own screen after each picture of the game's, only when it changed)
        presenter->presented = [&] {
            if (external.window() && menu.pad_due())
                presenter->draw_own([&](SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* own, uint32_t w, uint32_t h) {
                    menu.render_pad(cmd, own, w, h);
                });
        };
    // The 3D on the GPU too (one board; linked test runs draw it in software),
    // drawn at the render scale times the antialiasing.
    std::unique_ptr<gpu::Real3dGpu> real3d_gpu;
    int draw_scale = 0;
    auto wanted_scale = [&] {
        int base = settings.render_scale;
        if (base == 0) { // Auto: as large as the window shows it
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(game_window(), &pw, &ph);
            const double fit = std::min(static_cast<double>(pw) / kWidth, static_cast<double>(ph) / kHeight);
            base = std::clamp(static_cast<int>(std::ceil(fit - 0.05)), 1, tools::kMaxRenderScale);
        }
        return std::clamp(base * settings.antialiasing, 1, 8);
    };
    // Widescreen: the screen pixels the gameplay's 3D is opened out each side
    // for the picture shape (Settings::picture_shape; the window's: its shape,
    // from the arcade's up to 21:9). 0 for the arcade's, and without the GPU.
    auto wanted_extend = [&] {
        static constexpr double kShapes[] = {0, 0, 16.0 / 10.0, 16.0 / 9.0, 64.0 / 27.0};
        double shape = kShapes[std::clamp(picture_shape(), 0, 4)];
        if (picture_shape() == 1) {
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(game_window(), &pw, &ph);
            shape = ph > 0 ? std::min(static_cast<double>(pw) / ph, 64.0 / 27.0) : 0;
        }
        const double extra = (shape * kHeight - kWidth) / 2;
        return shape > 0 && extra >= 1 ? static_cast<int>(std::lround(extra)) : 0;
    };
    // The game frame whose 3D the GPU last drew (0: none; draw it again). The
    // window shows each frame for one or more of the display's refreshes and
    // draws its 3D only once, for the first.
    uint64_t drawn_number = 0;
    auto set_up_3d = [&] {
        const bool want = on_gpu && (boards == 1 || shared.netplay) && settings.gpu_3d; // (network play: the local board)
        const int s = wanted_scale(), e = want ? wanted_extend() : 0;
        drawn_number = 0;
        if (e != shared.extend || s != draw_scale) { // (a log of what the player changed, for reports)
            std::size_t board = shared.netplay ? shared.local : 0;
            std::printf("spikeout: picture shape %d, %d pixels each side, render scale %d (board %zu at frame %llu)\n",
                        picture_shape(), e, s, board + 1,
                        static_cast<unsigned long long>(shared.screens[board].frame_number));
            std::fflush(stdout);
        }
        shared.extend = e;
        // Widescreen HUD: as far as the picture goes (21:9 too: the owner's choice). (Set before the return below:
        // the option switched alone changes nothing else here.)
        shared.hud_by = settings.hud_corners ? e : 0;
        if (want && real3d_gpu && s == draw_scale && e == real3d_gpu->extend()) {
            real3d_gpu->set_quads(settings.quads);
            return;
        }
        real3d_gpu.reset();
        draw_scale = 0;
        if (want) {
            real3d_gpu = std::make_unique<gpu::Real3dGpu>();
            real3d_gpu->set_quads(settings.quads);
            if (real3d_gpu->open(*gpu_device, s, e)) {
                draw_scale = s;
            } else {
                std::printf("spikeout: 3D in software (%s)\n", real3d_gpu->error().c_str());
                real3d_gpu.reset();
            }
        }
        shared.gpu_3d = real3d_gpu != nullptr;
        if (!real3d_gpu) shared.extend = 0, shared.hud_by = 0;
    };
    set_up_3d();
    Shared::GpuFrame gpu_frame; // the frame the window shows
    // Smooth motion: the frame before it (its scene and number), when the
    // newest came, the display clock (in frames), the last picture's time,
    // and the scene between the two.
    struct Smooth {
        m3::Real3dScene before, between;
        uint64_t before_number = 0;
        // The sky (the layers below the 3D) as it moved from the frame before
        // (m3::TilegenRenderer::find_move): drawn moved back part of the way.
        std::vector<uint32_t> before_bottom;
        int move_x = 0, move_y = 0;
        std::chrono::steady_clock::time_point arrived{}, last_picture{}, due{};
        double clock = 0;
        double picture_seconds = 1.0 / 60; // the display's refresh
        double picture_average = 1.0 / 60; // the pictures' time apart, averaged: the clock's step
        // The two frames matched once, on the matching's own thread (SmoothMatcher, made when first needed), and
        // the pair the pictures blend from (its own copies of the two frames and their match).
        std::unique_ptr<SmoothMatcher> matcher;
        std::unique_ptr<SmoothMatcher::Pair> pair;
        // Half the display's rate when it can't keep up (each picture then two refreshes: even): refreshes missed
        // (a picture more than 1.5 refreshes after the last) over 5% of them for 2 seconds in a row, on a display
        // of 119 Hz or more (half still 60 or so). Full rate tried again after `back_off` seconds, doubled (up to
        // 160) each time it has to halve again within a minute of trying.
        bool halved = false;
        int missed = 0, missing_seconds = 0;
        double back_off = 10;
        std::chrono::steady_clock::time_point full_again{}, full_since{};
        double period() const { return picture_seconds * (halved ? 2 : 1); }
    } smooth;
    // Texture RAM as the game thread's rows have brought it (`textures`: some
    // came); a renderer made afresh takes it whole (its version differs), then
    // only the rows that change.
    std::vector<uint16_t> texture_copy(size_t{m3::Real3d::kTextureWidth} * m3::Real3d::kTextureHeight);
    bool textures = false;
    const uint64_t textures_version = 1;
    // Reads the GPU's 3D back and composes the screen (F12, the end of a test
    // run), at 496x384: drawn larger, every draw_scale-th pixel.
    auto capture = [&](int& shot_width) {
        std::vector<uint32_t> drawn, three_d(static_cast<std::size_t>(kWidth) * kHeight);
        if (textures && real3d_gpu) real3d_gpu->render(gpu_frame.scene, texture_copy, textures_version, &drawn);
        const auto s = static_cast<std::size_t>(std::max(draw_scale, 1));
        // (widescreen: the arcade's screen from the middle)
        const auto e = static_cast<std::size_t>(real3d_gpu ? real3d_gpu->extend() : 0);
        const auto stride = (static_cast<std::size_t>(kWidth) + 2 * e) * s;
        // (Widescreen HUD: the whole wide picture, as the window shows it, the HUD moved)
        if (shared.hud_by > 0 && e > 0 && static_cast<std::size_t>(gpu_frame.extend) == e &&
            gpu_frame.top_wide.size() == stride / s * kHeight && !drawn.empty()) {
            std::vector<uint32_t> wide_3d(stride / s * kHeight), wide(stride / s * kHeight);
            for (std::size_t y = 0; y < static_cast<std::size_t>(kHeight); ++y)
                for (std::size_t x = 0; x < stride / s; ++x) wide_3d[y * (stride / s) + x] = drawn[y * s * stride + x * s];
            m3::WideLayer::composite(wide, gpu_frame.bottom_wide, gpu_frame.top_wide, wide_3d, static_cast<int>(e));
            shot_width = static_cast<int>(stride / s);
            return wide;
        }
        for (std::size_t y = 0; y < static_cast<std::size_t>(kHeight) && !drawn.empty(); ++y)
            for (std::size_t x = 0; x < static_cast<std::size_t>(kWidth); ++x)
                three_d[y * kWidth + x] = drawn[y * s * stride + (x + e) * s];
        std::vector<uint32_t> screen(static_cast<std::size_t>(kWidth) * kHeight);
        m3::TilegenRenderer::composite(screen, gpu_frame.bottom, gpu_frame.top, three_d);
        return screen;
    };
#endif

    std::unique_ptr<m3::LinkRing> ring;
    std::unique_ptr<tools::Turns> turns;
    std::vector<tools::GameThread> games;
    auto start_games = [&] {
        // (rollback: the last game's let go first, before the ring and the inputs it points at go: a network game
        // left, the local game started again with it kept, ran it on a ring and an input table already gone: a frozen
        // window here, "mutex lock failed: Invalid argument" on macOS (issues #8, #9's crash). A network game makes
        // its own below.)
        shared.rollback.reset();
        shared.rollback_depth = 0, shared.rollback_frames = 0;
        ring.reset();
        if (boards > 1) ring = std::make_unique<m3::LinkRing>(boards);
        shared.ring = ring.get();
        if (shared.netplay) { // network play: the boards at once, the link's packets a slice late (as gamerun --parallel)
            ring->set_deferred(true);
            ring->set_latency((recomp::FrameTiming().frame_cycles() * kTurnLines + recomp::FrameTiming::kLines - 1) /
                              recomp::FrameTiming::kLines);
            // (the made packets' check (tools::NodeCheck): our own board's to the others, the others' compared as they
            // run here; one board's set-up adds the backups' keeper to the same hook; a spectator sends none)
            shared.netplay->node_check().set(boards, shared.spectating ? ~std::size_t{0} : shared.local);
            shared.netplay->node_check().set_making(true);
            // (with rollback, our own nodes sent once their frames are settled: none from a run on guesses)
            shared.netplay->node_check().set_settled(
                [&shared, boards](uint64_t frame) {
                    return !shared.rollback || !shared.inputs ||
                           (shared.inputs->all_set(frame, boards) && shared.inputs->wrong_from() > frame &&
                            !shared.rollback->redoing(frame));
                },
                recomp::FrameTiming().frame_cycles());
            ring->on_departure([net = shared.netplay](std::size_t to, uint64_t seq, uint64_t at, const std::vector<uint8_t>& data) {
                net->node_check().departed(to, seq, at, data);
            });
            // Every board's state: saved when asked for, sent once the last has
            // saved (all stopped: where the slices meet); or the host's, run on from.
            tools::LinkedState& linked = shared.linked;
            linked.ring = ring.get();
            linked.boards.assign(boards, {});
            linked.loaded.clear();
            linked.capture_frame = 0, linked.saved = 0, linked.written = false;
            linked.cut.clear();
            linked.sink = [&](uint64_t frame, std::vector<uint8_t> state) {
                shared.netplay->send_state_later(frame, [s = std::move(state)]() mutable { return std::move(s); });
            };
            // (put together, packed and sent on NetPlay's own thread: the game goes on meanwhile; on this one each
            // join held it 0.2-0.6 s)
            linked.parts_sink = [&](uint64_t frame, std::vector<uint8_t> cut, std::vector<std::vector<uint8_t>> parts) {
                shared.netplay->send_state_later(frame, [c = std::move(cut), p = std::move(parts)]() mutable {
                    return tools::LinkedState::assemble(c, p);
                });
            };
            // (rollback: sent (or written: F9, the recording) once the capture's frame is final; tools/net_frame.hpp capture_now)
            linked.final_frame = [&shared](uint64_t frame) { return !shared.rollback || shared.rollback->settled(frame); };
            if (!shared.net_state.empty()) {
                try {
                    m3::State s(std::move(shared.net_state));
                    linked.io(s);
                    linked.loaded = std::move(linked.boards);
                } catch (const std::exception& e) {
                    std::printf("spikeout: the host's state: %s\n", e.what());
                }
                linked.boards.assign(boards, {});
                shared.net_state.clear();
            }
            // (rollback: every board's snapshots and the ring's cuts; each board keeps its state where it starts first;
            // the window this machine's memory can keep, tools::rollback::fit_window)
            // Its history (how far back it can go) the long window, tools::rollback::kWindow, as memory allows: a
            // quiet player's inputs are guessed that far (standing still, as the drop will have them), so the game
            // runs on through the 3 s before a gone player is dropped instead of holding (2026-11-05); a guess for a
            // player heard from runs only rollback_frames ahead, as before.
            shared.rollback_depth = shared.rollback_wanted
                                        ? tools::rollback::fit_window(std::max(shared.rollback_wanted, tools::rollback::kWindow), boards,
                                                                      tools::rollback::free_for_window())
                                        : 0;
            shared.rollback_frames = std::min(shared.rollback_wanted, shared.rollback_depth);
            if (shared.netplay && shared.rollback_depth && shared.rollback_depth < tools::rollback::kWindow)
                std::printf("spikeout: rollback's history %llu frames, not %llu: what this machine's memory can keep\n",
                            (unsigned long long)shared.rollback_depth, (unsigned long long)tools::rollback::kWindow);
            shared.rollback = shared.netplay && shared.rollback_frames && !shared.spectating // (a spectator: inputs all in)
                                  ? std::make_unique<tools::rollback::Linked>(boards, shared.rollback_depth, ring.get(), *shared.inputs)
                                  : nullptr;
            turns = std::make_unique<tools::Turns>(boards, true, [&] {
                ring->exchange();
                uint64_t back = 0;
                if (shared.rollback) { // (the ring's part of the frame every board saved; back, if a guess was wrong)
                    const bool capturing = shared.linked.cut_wanted();
                    back = shared.rollback->between(capturing ? &shared.linked.cut : nullptr);
                }
                shared.linked.finish();
                // (one board, wanted: set up here, every board stopped; not while their states are being saved; rollback:
                // not where going back, and only on a frame that won't be run again, every input of it in)
                // (wanted: no guesses meanwhile, so that a frame settles soon: running ahead on guesses, none would; gamerun's
                // rule, shared: tools::net_frame::one_board_due)
                if (shared.one_board_game && shared.one_board_wanted && shared.inputs) { // (network play: its input table)
                    const uint64_t frame = shared.one_board_parts[shared.local] ? shared.one_board_parts[shared.local]->timing.frames() : 0;
                    if (tools::net_frame::one_board_due(*shared.one_board_game, shared.rollback != nullptr, shared.linked.capture_frame,
                                                        back, frame, shared.rollback_from, *shared.inputs, shared.boards))
                        set_up_one_board(shared);
                }
                // (every board again: once the other's shadow runs, the module gone)
                // (tests: SPIKEOUT_TEST_SWITCH_MS=N, a spectator's switch held that long, as a slow device's: its cover seen)
                static const long test_switch_ms = std::getenv("SPIKEOUT_TEST_SWITCH_MS") ? std::atol(std::getenv("SPIKEOUT_TEST_SWITCH_MS")) : 0;
                const bool switch_held = test_switch_ms > 0 && shared.switch_started &&
                                         std::chrono::steady_clock::now() - shared.switch_started_at < std::chrono::milliseconds(test_switch_ms);
                if (shared.one_board_game && shared.one_board_back && !switch_held && shared.one_board_game->tear_down()) {
                    shared.one_board_back = false;
                    shared.one_board_frame = ~0ull; // (every board here: the status list's, a spectator's switching)
                    if (const std::size_t to = shared.switch_to; to != ~std::size_t{0}) {
                        // (a spectator's switch: the new player's board whole now: shown, and staying from the next
                        // meeting, the one shown before going (Game::again: the module's last set-up let go))
                        shared.one_board_game->again();
                        shared.local = to, shared.watched = to;
                        shared.one_board_wanted = true;
                        shared.switch_to = ~std::size_t{0}, shared.switch_started = false;
                        std::printf("spikeout: watching seat %zu, every cabinet whole: one board again around it\n", to + 1);
                    } else {
                        std::printf("spikeout: every board here again (the other cabinet run whole), as plain network play\n");
                        if (shared.spectating) shared.netplay->session().set_watch_one_board(false); // (no backups wanted now)
                    }
                }
            });
        } else {
            turns = std::make_unique<tools::Turns>(boards);
        }
        // One board a PC: a run's own (any number of players: the rules follow each other cabinet, its shadows from its
        // machine's real board); --net-one-board's wanted at once
        if (shared.netplay) shared.netplay->node_check().one_board_gone(); // (the last run's set-up, pointing at its boards)
        if (shared.netplay) shared.netplay->set_late_rerun(nullptr); // (the last run's game, about to go)
        shared.one_board_game.reset();
        shared.auto_board = std::make_unique<tools::net_frame::AutoBoard>(); // (Auto: measured anew, this start)
        shared.one_board_parts = {}, shared.one_board_wanted = false, shared.one_board_back = false, shared.one_board_frame = ~0ull;
        shared.backup_bases.clear(); // (every machine sent its whole first again)
        if (shared.netplay && shared.one_board != Shared::OneBoard::never && boards >= 2) { // (a spectator's too: by its power)
            shared.one_board_game = std::make_unique<tools::one_board::Game>();
            shared.one_board_game->set_turns(turns.get()); // (a shadow's hand-back waited for at the meetings)
            shared.one_board_wanted = shared.one_board == Shared::OneBoard::always;
        }
        for (std::size_t i = 0; i < boards; ++i)
            games.emplace_back([&, i] {
                name_this_thread(i == 0 ? L"game" : L"game (another board)");
                // (the game stopped (another board failed) or this one failing between its runs (a shadow's wait):
                // every board told, this one's part of the meetings let go, the reason kept for the window to show)
                try {
                    run_game(roms, i, ring.get(), *turns, shared);
                } catch (const tools::Turns::Aborted& a) {
                    std::lock_guard<std::mutex> guard(shared.lock);
                    shared.screens[i].stopped = "the game stopped: " + a.reason;
                    turns->finish(i);
                } catch (const std::exception& e) {
                    std::printf("spikeout: board %zu failed: %s: the game stops\n", i, e.what());
                    turns->abort("board " + std::to_string(i) + " failed: error: " + e.what());
                    std::lock_guard<std::mutex> guard(shared.lock);
                    shared.screens[i].stopped = std::string("error: ") + e.what();
                    turns->finish(i);
                }
            });
    };
    auto stop_games = [&] {
        shared.quit = true;
        if (shared.inputs) shared.inputs->close(); // (a board waiting for another player's inputs)
        if (shared.direct) shared.direct->stop(); // (direct connect: a board waiting for the others' link data)
        for (tools::GameThread& g : games) g.join();
        games.clear();
    };
    // The boards' EEPROM and backup RAM from the last run (not for test runs).
    const std::string data_folder = tools::data_folder();
    shared.saves_dir = data_folder + "saves/", shared.shots_dir = data_folder + "screenshots/"; // (issue #12)
    SDL_CreateDirectory(shared.saves_dir.c_str());
    SDL_CreateDirectory(shared.shots_dir.c_str());
    // F10's last save: the newest spikeout-<frame>.state saved before (issue 27: after a restart it said none yet, the
    // files still there), unless --load-state named one; not the undo file nor a network game's (F10 doesn't load
    // those). Checked as ever when F10 is pressed (version, checksum, twice to load).
    if (shared.last_state.empty()) {
        std::error_code ec;
        std::filesystem::file_time_type newest{};
        for (const auto& e : std::filesystem::directory_iterator(tools::net_record::u8path(shared.saves_dir), ec)) {
            const auto u8 = e.path().filename().u8string();
            const std::string name(u8.begin(), u8.end());
            if (name.size() <= 15 || name.rfind("spikeout-", 0) != 0 || name.substr(name.size() - 6) != ".state") continue;
            const std::string number = name.substr(9, name.size() - 15);
            if (number.empty() || number.find_first_not_of("0123456789") != std::string::npos) continue;
            const auto when = e.last_write_time(ec);
            if (ec || !e.is_regular_file(ec)) continue;
            if (shared.last_state.empty() || when > newest) newest = when, shared.last_state = shared.saves_dir + name;
        }
        if (!shared.last_state.empty()) std::printf("spikeout: F10's last save: %s\n", shared.last_state.c_str());
    }
    if (!test_run) load_nvram(data_folder, shared, boards);
    start_games();

    // Pads: players 1 and 2 each the one chosen in Controls (settings.pads, by GUID) when it's connected, else the
    // first connected that no player has.
    std::vector<SDL_Gamepad*> gamepads;
    tools::TouchControls touch;                 // (a touch screen's buttons: the iPad's)
    touch.set_arrangement(settings.touch_layout, settings.touch_button_size, settings.touch_stick_size);
    std::array<bool, tools::kActions> touch_held{}; // (theirs held now, player 1's)
    auto add_pad = [&](SDL_JoystickID id) { // (once each: a pad already in the list announced again is left alone)
        for (SDL_Gamepad* pad : gamepads)
            if (SDL_GetGamepadID(pad) == id) return;
        if (SDL_Gamepad* pad = SDL_OpenGamepad(id)) {
            gamepads.push_back(pad);
            std::printf("controller %u: in the game's list of pads (%zu now)\n", static_cast<unsigned>(id), gamepads.size());
        }
    };
    { // Pads already connected: their SDL_EVENT_GAMEPAD_ADDED came at SDL_Init and the start-up screens' event loops
      // (the ROM set's, PREPARING THE GAME) took it, so they're added here (a pad plugged in before the game started
      // was never in the list: issue #1). Later ones come with their event in the main loop.
        tools::pads::make_generic_layouts(); // (a stick plugged in during the start-up screens: its layout first)
        int n = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&n);
        std::printf("spikeout: the game starts: %d gamepad(s) connected to SDL\n", n);
        start_step("starting the game (waiting for its first picture)");
        for (int i = 0; i < n; ++i) add_pad(ids[i]);
        SDL_free(ids);
    }
    auto pad_guid = [](SDL_Gamepad* pad) {
        char text[64] = {};
        SDL_GUIDToString(SDL_GetJoystickGUID(SDL_GetGamepadJoystick(pad)), text, sizeof text);
        return std::string(text);
    };
    auto player_pads = [&] {
        std::array<SDL_Gamepad*, 2> p{};
        std::vector<bool> taken(gamepads.size());
        for (std::size_t i = 0; i < 2; ++i)
            for (std::size_t g = 0; g < gamepads.size() && !settings.pads[i].empty(); ++g)
                if (!taken[g] && pad_guid(gamepads[g]) == settings.pads[i]) {
                    p[i] = gamepads[g];
                    taken[g] = true;
                    break;
                }
        for (std::size_t i = 0; i < 2; ++i)
            for (std::size_t g = 0; g < gamepads.size() && !p[i]; ++g)
                if (!taken[g]) {
                    p[i] = gamepads[g];
                    taken[g] = true;
                }
        return p;
    };
    // The hotkeys (tools::Hotkey, Controls): whether an event is hotkey `h` pressed, its key or its pad button on any
    // player's pad; and its name for messages (its key's, else its pad button's; empty: none)
    auto hotkey = [&](const SDL_Event& e, tools::Hotkey h) {
        const auto i = static_cast<std::size_t>(h);
        if (e.type == SDL_EVENT_KEY_DOWN)
            return !e.key.repeat && settings.hotkey_keys[i] > 0 && static_cast<int>(e.key.scancode) == settings.hotkey_keys[i];
        if (e.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN || settings.hotkey_pads[i] <= 0 ||
            tools::pad_button(static_cast<SDL_GamepadButton>(e.gbutton.button)) != settings.hotkey_pads[i])
            return false;
        for (SDL_Gamepad* pad : player_pads())
            if (pad && SDL_GetGamepadID(pad) == e.gbutton.which) return true;
        return false;
    };
    auto hotkey_name = [&](tools::Hotkey h) {
        const auto i = static_cast<std::size_t>(h);
        if (settings.hotkey_keys[i] > 0) return std::string(SDL_GetScancodeName(static_cast<SDL_Scancode>(settings.hotkey_keys[i])));
        if (settings.hotkey_pads[i] > 0) return pad_input_name(settings.hotkey_pads[i], player_pads()[0]);
        return std::string();
    };
    // (for the menu's help: none set, its name in Controls)
    auto hotkey_text = [&](tools::Hotkey h) {
        const std::string n = hotkey_name(h);
        return n.empty() ? std::string(tools::kHotkeyNames[static_cast<std::size_t>(h)]) + "'s hotkey (none set: Controls)" : n;
    };
    // (for the on-screen notices, in capitals)
    auto hotkey_caps = [&](tools::Hotkey h) {
        std::string s = hotkey_name(h);
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    };

    // What the window shows: every board's last frame in the grid.
    std::vector<uint32_t> shown(static_cast<std::size_t>(width) * height, 0xFF000000u);
    auto place = [&](std::size_t board, const std::vector<uint32_t>& frame) {
        const int x0 = static_cast<int>(board) % cols * kWidth, y0 = static_cast<int>(board) / cols * kHeight;
        for (int y = 0; y < kHeight; ++y)
            std::copy_n(frame.begin() + y * kWidth, kWidth, shown.begin() + (y0 + y) * width + x0);
    };
    std::array<uint64_t, kMaxBoards> shown_number{};
    std::size_t focus = 0; // the board the first player's keys drive
    bool running = true;
    std::size_t reported = 0;
    std::string pending_shot; // (F12: the picture asked of the presenter, to write once it comes)
    // (F9: the save's small picture, asked of the presenter; kept until the save's file is written)
    bool thumb_wanted = false;
    std::vector<uint32_t> thumb_pixels;
    int thumb_w = 0, thumb_h = 0;
    uint64_t thumb_saves_before = 0;
    auto fps_start = std::chrono::steady_clock::now();
    bool first_picture = false, solo_armed = false, reports_asked = false; // (the start over; the watchdog on for a game alone)
    (void)reports_asked; // (the menu's: not in a build without the GPU)
    uint64_t shown_in_all = 0, pictures_in_all = 0; // (the frames shown since the start, and smooth motion's pictures: tools/solo_report.hpp)
    uint64_t fps_frames = 0, frames_shown = 0, pictures_shown = 0; // in the last second: frames run, shown, and (smooth motion) pictures
    // Tests: SPIKEOUT_SMOOTH_LOG=1 (or --smooth-log, into smooth_log.txt by
    // the program) prints smooth motion's pictures a second, how evenly its
    // clock went from one to the next, and what the pictures cost.
    std::FILE* smooth_log_file = stdout;
    if (cli_smooth_log)
        if (const char* base = SDL_GetBasePath())
            if (std::FILE* f = std::fopen((std::string(base) + "smooth_log.txt").c_str(), "w")) smooth_log_file = f;
    const bool smooth_log = cli_smooth_log || std::getenv("SPIKEOUT_SMOOTH_LOG") != nullptr;
    double smooth_log_clock = 0, smooth_log_sum = 0, smooth_log_sq = 0, smooth_log_draw = 0, smooth_log_present = 0,
           smooth_log_longest = 0;
    double smooth_log_blend = 0;       // (of the 3D's time: blending)
    uint64_t smooth_log_unmatched = 0; // (pictures drawn as the frame before: their pair not matched yet)
    uint64_t smooth_log_n = 0, smooth_log_between = 0;
    // The arcade's test and service buttons, held for a moment from the menu.
    auto test_until = std::chrono::steady_clock::time_point{}, service_until = test_until;

    // A restart: the boards from power on, the settings kept.
    // (`while_off`: done with the boards switched off, before they start again.)
    auto reset_game = [&](const std::function<void()>& while_off = {}) {
        stop_games();
        if (sound) { // (the sound and music boards as at power-on: Sound::power_on; a state loaded sets them after)
            const auto music = sound->music_now();
            sound->power_on();
            std::printf("spikeout: the sound board as at power-on%s\n", music && music->playing ? " (the last game's music stopped)" : "");
            std::fflush(stdout);
        }        if (while_off) while_off();
        shared.quit = false;
        {
            std::lock_guard<std::mutex> guard(shared.lock);
            for (Screen& s : shared.screens) {
                s.stopped.clear();
                s.frame_number = 0;
            }
            shared.gpu_frame.number = 0;
        }
        shown_number = {};
#ifdef SPIKEOUT_GPU
        gpu_frame.number = 0;
        drawn_number = 0;
#endif
        reported = 0;
        start_games();
    };

    // ---- Network play (Mode B, docs/netplay.md) ----
    const std::size_t own_boards = boards; // (--boards: what runs when not in a network game)
    m3::CommBoardOptions link; // (as run_game makes the boards')
    if (shared.old_link) link.use_old_link();
    uint64_t build = tools::build_id(roms, tools::game_functions().size(), shared.real_netboard ? &link : nullptr);
    // Tests (the owner, 2026-11-14: start near a report's moment, not half an hour of play before it):
    // SPIKEOUT_TEST_NET_STATE=FILE, a linked state (gamerun --save-state's) this window's network game starts from when
    // it hosts, as gamerun --net-host --load-state; in the build id the same way (tools/net_record.hpp), so gamerun
    // players with the same --load-state join it. SPIKEOUT_TEST_NET_HISTORY=FILE.inputs@FRAME: the room's input history
    // preloaded, as gamerun --net-history.
    static const char* test_net_state = std::getenv("SPIKEOUT_TEST_NET_STATE");
    std::vector<uint8_t> test_state_file;
    if (test_net_state && *test_net_state) {
        test_state_file = tools::read_file(test_net_state);
        build = tools::net_record::build_with_state(build, test_state_file);
        std::printf("spikeout: SPIKEOUT_TEST_NET_STATE: a hosted game starts from %s (%zu KB)\n", test_net_state,
                    test_state_file.size() / 1024);
    }
    std::unique_ptr<NetGame> netgame;
    // ---- Direct connect (docs/direct-connect.md): a room of friends, each computer its own cabinet only ----
    std::unique_ptr<net::DirectRoom> direct_room;
    std::unique_ptr<net::DirectDiscovery> direct_discovery; // (rooms on this network, from the Arcade link page's first opening)
    int direct_seats = 2;
    bool direct_running = false;
    bool direct_close_asked = false; // (the window's close asked for, the game going: Leave closes it)
    // (internet rooms: the lobby's connection (the host's for the room's life), going to it on a thread of its own
    // (some seconds: the lobby, our address); what went wrong there, taken by the window; the listed rooms)
    std::unique_ptr<tools::DirectLobby> direct_lobby;
    std::thread direct_worker;
    std::atomic<bool> direct_busy{false};
    std::mutex direct_failed_lock;
    std::string direct_failed;
    // (hosting: 0 this network, 1 the internet listed, 2 the internet by its code only. On an iPad the internet
    // first: its own rooms are heard on the network (measured 2026-12-13), but whether an iPad hears another's isn't
    // known (Apple's rules say no without the multicast permission, refused). Two on the same network still play
    // straight over it: the lobby gives the joiner the host's address there too)
    int direct_where = arcade_link_only() ? 1 : 0;
    std::unique_ptr<net::LobbyClient> direct_browser;
    std::vector<net::Json> direct_listed;
    std::string direct_closed_code; // (our last room's, closed: a list asked for before it closed still has it)
    bool direct_list_asked = false;
    std::chrono::steady_clock::time_point direct_list_at{};
    const uint64_t direct_build = tools::direct_build_id(tools::build_id(roms, tools::game_functions().size(), nullptr));
    // (the network game's start, for its numbers when it ends: tools/problem_report.hpp, part 2)
    std::chrono::steady_clock::time_point net_game_began{};
    // (the game as it goes, once a second, for a report's history: tools/game_history.hpp; this window's thread)
    auto history_sample = [&] {
        tools::history::Sample s;
        s.frame = shared.shown_frame.load();
        s.rerun = shared.rollback ? shared.rollback->frames_again() : 0;
        s.sent = net::traffic::sent.load(), s.got = net::traffic::received.load();
        s.one_board = shared.one_board_frame.load() != ~0ull, s.catching_up = shared.catching_up || shared.to_seat;
        s.watching = shared.watching && !shared.spectating, s.frame_skip = shared.frame_skip, s.spectating = shared.spectating;
        s.delay = static_cast<int>(shared.input_delay.load());
        if (netgame) {
            // (the player furthest behind this PC, as NetPlay::room_frame places each: over kBehind frames, the one the
            // time sync slows this PC for)
            constexpr double kBehind = 3, kMs = 1000.0 / recomp::FrameTiming::kRefreshHz;
            double least = static_cast<double>(s.frame) - kBehind;
            const auto t = netgame->session().timing();
            for (std::size_t i = 0; i < t.size() && i < s.ping.size(); ++i) {
                s.ping[i] = t[i].rtt;
                if (i == shared.local || !t[i].playing || t[i].own == 0 || t[i].own_age_ms < 0) continue;
                const double game = static_cast<double>(t[i].own) + ((t[i].rtt > 0 ? t[i].rtt / 2.0 : 0.0) + t[i].own_age_ms) / kMs -
                                    (t[i].delay > 0 ? t[i].delay : 0);
                if (game < least) least = game, s.behind_seat = static_cast<int>(i);
            }
        }
        int percent = -1;
        if (SDL_GetPowerInfo(nullptr, &percent) == SDL_POWERSTATE_ON_BATTERY) s.battery = percent;
        return s;
    };
    uint64_t net_game_first_frame = 0;
    uint64_t net_sync_from[3] = {}; // (time sync's counts at the game's start: slowed, sooner, unpaced)
    std::string net_notice; // (a line where the room's was, for a while: the host closed it)
    std::chrono::steady_clock::time_point net_notice_until{};
    std::chrono::steady_clock::time_point watch_banner_until{}; // (a spectator's banner: whom it watches, the keys)
    // (every other player lost at once: the search for the room, what it made, whom we lost; the hold-to-go-on button's
    // press: from when, by what (0: none held))
    struct GoingBack {
        tools::RoomAsker asker;
        std::unique_ptr<NetGame> room;
    };
    std::shared_ptr<GoingBack> way_back;
    std::unique_ptr<tools::RoomReturn> going_back, stopped_search; // (the last one ended: its thread joined at the next, or at the end)
    net::Session::Lost lost_by;
    constexpr auto kHoldToGoOn = std::chrono::seconds(2);
    bool lost_stood = false; // (the game held for it: at once, but for a room's own host, which plays on while it asks)
    std::chrono::steady_clock::time_point lost_asked{};
    std::optional<std::chrono::steady_clock::time_point> listing_asked; // (our own room, someone back in it: whether the lobby still hears us)
    uint64_t hold_source = 0;
    std::chrono::steady_clock::time_point hold_from{};
    std::string hold_key = "ENTER"; // (the lost screen's button as the keys or the pad pressed last have it)
    bool say_back = false; // (back in the room: said once caught up)
    bool join_shown = false; // (a game joined in progress: the room page closed once for the joining screen)
    // Save states' safeguards (F9 / F10 below): F10's first press arms it a few seconds; after a load, F9 goes back to
    // the game kept just before it (undo_state) a few seconds. A state checked before anything is reset: read, then
    // loaded into a spare board, all of it (CPU, frame timing, the bus and its devices, the sound board and its music);
    // "" if it will load, else why not, in a few words; `other`: from another version of the game (a format or code
    // that differs, or none said: tools::StateFile::matches), offered with a warning (the owner's choice).
    const std::string undo_state = shared.saves_dir + "spikeout-undo.state";
    std::chrono::steady_clock::time_point load_armed_until{}, undo_until{};
    auto check_state = [&](const std::string& path, std::optional<uint64_t>& frame, bool& other) -> std::string {
        tools::StateFile f;
        try {
            f = tools::read_state_file(tools::read_file(path));
        } catch (const std::exception& e) {
            const std::string what = e.what();
            return what.find("damaged") != std::string::npos   ? "THE FILE IS DAMAGED"
                   : what.find("version") != std::string::npos ? "A SAVE FROM A NEWER VERSION"
                                                                : "THE FILE CAN'T BE READ";
        }
        if (f.state.empty()) return "THE FILE CAN'T BE READ";
        other = !f.matches();
        if (f.format) frame = f.frame;
        try {
            const std::vector<recomp::FunctionEntry> functions = tools::game_functions();
            m3::Bus spare(roms);
            if (shared.real_netboard) { // (its network board as run_game gives the boards: the state has its part)
                m3::CommBoardOptions options;
                if (shared.old_link) options.use_old_link();
                spare.use_netboard(std::make_unique<m3::CommBoard>(nullptr, options));
            }
            recomp::Context c(spare, functions);
            recomp::FrameTiming timing;
            c.set_scheduler(&timing);
            // (a spare sound board as the window's (Sound), its music board with it; Sound::state's own part after)
            m3::SoundBoard spare_sound(roms.region(m3::RomRegionId::SoundProgram), roms.region(m3::RomRegionId::SoundSamples));
            tools::attach_music(spare_sound, roms);
            const auto sound_part = [&spare_sound](m3::State& st) {
                spare_sound.state(st);
                double due = 0;
                std::vector<uint8_t> waiting;
                st.io(due), st.io(waiting);
            };
            m3::State s(std::move(f.state));
            tools::board_state(s, c, timing, sound_part);
            if (!f.format) frame = timing.frames();
        } catch (const std::exception& e) {
            std::printf("spikeout: %s doesn't load: %s\n", path.c_str(), e.what());
            return "IT'S DAMAGED, OR MADE BY A VERSION THIS ONE CAN'T READ";
        }
        return {};
    };
    // A save loaded (checked already): the game as it is kept first (F9 goes back to it 5 s), then the reset into it.
    // F10's second press, and the Saves page (once the menu has closed: the game paused under it can't save).
    auto load_save = [&](const std::string& path, const std::string& which) {
        const uint64_t before = shared.saves_done;
        {
            std::lock_guard<std::mutex> guard(shared.lock);
            shared.save_to = undo_state;
        }
        shared.save_request = true;
        for (int k = 0; k < 200 && shared.saves_done == before; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const bool kept = shared.saves_done != before;
        reset_game([&] { shared.load_path = path; });
        {
            std::lock_guard<std::mutex> guard(shared.lock);
            shared.last_state = path; // (F10 pressed twice: this one again)
        }
        undo_until = kept ? std::chrono::steady_clock::now() + std::chrono::seconds(5) : std::chrono::steady_clock::time_point{};
        const bool no_keys = kTouchDevice && !SDL_HasKeyboard() && gamepads.empty(); // (nothing to press: not said)
        shared.say(kept && !no_keys && !hotkey_name(tools::Hotkey::Save).empty()
                       ? "LOADED " + which + "  \xC2\xB7  " + hotkey_caps(tools::Hotkey::Save) + " GOES BACK"
                       : "LOADED " + which,
                   5);
        std::printf("spikeout: loading %s%s%s%s\n", path.c_str(), kept ? " (the game before it in " : "", kept ? undo_state.c_str() : "",
                    kept ? ")" : "");
    };
    std::string pending_load, pending_load_which; // (the Saves page's choice: loaded once the menu has closed)
    bool pending_save = false; // (a touch device's Save button there: saved once the menu has closed)
    // (a touch device: the game saved by a finger too, from the menu or a button on the screen;
    // SPIKEOUT_TEST_TOUCH_BACK=1: the same on a computer, to see it)
    const bool touch_menu = kTouchDevice || std::getenv("SPIKEOUT_TEST_TOUCH_BACK") != nullptr;
    auto can_save = [&] { return boards == 1 && !shared.netplay && !shared.direct; };
    // One cabinet saved at the end of its next frame: F9, the menu's Save game and the touch controls' Save.
    auto save_now = [&] {
#ifdef SPIKEOUT_GPU
        // (its small picture for the Saves page, the picture's shape, 160 wide: as the save is made; not while
        // an F12 screenshot is on its way, the presenter drawing one at a time)
        if (on_gpu && presenter && pending_shot.empty() && !thumb_wanted) {
            const int sides = shared.gpu_3d && real3d_gpu ? real3d_gpu->extend() : 0;
            const int pw = shared.gpu_3d ? kWidth + 2 * sides : width, ph = shared.gpu_3d ? kHeight : height;
            presenter->request_capture(160, std::max(1, 160 * ph / std::max(1, pw)));
            thumb_wanted = true, thumb_pixels.clear(), thumb_saves_before = shared.saves_done;
            std::lock_guard<std::mutex> guard(shared.lock);
            shared.just_saved.clear();
        }
#endif
        shared.save_request = true;
        std::printf("spikeout: saving at the end of the frame\n");
    };
    // The Saves page's rows (release 6, docs/ROADMAP.md): F9's saves in the saves folder (spikeout-<frame>.state, not the
    // undo's nor a network game's), newest first, each header read once (kept by its time and size).
    struct SaveInfo {
        std::filesystem::file_time_type when{};
        uintmax_t size = 0;
        bool damaged = false, other = false;
        uint64_t frame = 0;
        bool frame_known = false, placed = false; // (a header with its frame; a version 3 one, where in the game)
        uint8_t stage = 0, area = 0, difficulty = 0; // (difficulty + 1; 0 not known)
    };
    std::map<std::string, SaveInfo> save_infos;
    // (the saves folder's F9 saves, newest first, at most `most`: path, time, size)
    struct SaveFile {
        std::string path;
        std::filesystem::file_time_type when{};
        uintmax_t size = 0;
    };
    auto save_files = [&shared](std::size_t most) {
        namespace fs = std::filesystem;
        std::vector<SaveFile> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(tools::utf8_path(shared.saves_dir), ec)) {
            const std::u8string u = e.path().filename().u8string();
            const std::string name(u.begin(), u.end());
            if (name.rfind("spikeout-", 0) != 0 || e.path().extension() != ".state" || name == "spikeout-undo.state" ||
                name.rfind("spikeout-net-", 0) == 0)
                continue;
            out.push_back({shared.saves_dir + name, e.last_write_time(ec), e.file_size(ec)});
        }
        std::sort(out.begin(), out.end(), [](const SaveFile& a, const SaveFile& b) { return a.when > b.when; });
        if (out.size() > most) out.resize(most);
        return out;
    };
    // Saves found damaged when one was chosen (the whole file is checked then, check_state): kept in the saves folder's
    // damaged.txt (its size and name a line), so the page greys them out from then on. The page reads only each save's
    // header (it read every save whole, up to 30 of 28 MB, before it showed); F9's own are written whole and checked
    // as they're chosen like any other.
    auto damaged_saves = [&shared] {
        std::set<std::string> out;
        std::ifstream in(tools::utf8_path(shared.saves_dir + "damaged.txt"));
        for (std::string line; std::getline(in, line);)
            if (!line.empty()) out.insert(line);
        return out;
    };
    auto damaged_key = [](const std::string& path, uintmax_t size) {
        return std::to_string(size) + " " + path.substr(path.find_last_of("/\\") + 1);
    };
    auto mark_damaged = [&shared, damaged_saves, damaged_key](const std::string& path) {
        std::error_code ec;
        const uintmax_t size = std::filesystem::file_size(tools::utf8_path(path), ec);
        if (ec || damaged_saves().count(damaged_key(path, size))) return;
        std::ofstream(tools::utf8_path(shared.saves_dir + "damaged.txt"), std::ios::app) << damaged_key(path, size) << "\n";
    };
    auto list_saves = [&] {
        std::vector<std::pair<std::string, SaveInfo>> out;
        const std::set<std::string> bad = damaged_saves();
        for (const SaveFile& file : save_files(30)) {
            SaveInfo i;
            i.when = file.when, i.size = file.size;
            auto& kept = save_infos[file.path];
            if (kept.when != i.when || kept.size != i.size) {
                try { // (its header only: where, when, which version)
                    std::vector<uint8_t> head(64);
                    std::ifstream in(tools::utf8_path(file.path), std::ios::binary);
                    in.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
                    head.resize(static_cast<std::size_t>(in.gcount()));
                    const tools::StateFile f = tools::read_state_file(std::move(head), false);
                    i.other = !f.matches(), i.frame = f.frame, i.stage = f.stage, i.area = f.area;
                    i.frame_known = f.format.has_value(), i.placed = f.placed, i.difficulty = f.difficulty;
                    i.damaged = i.size < 64;
                } catch (const std::exception&) {
                    i.damaged = true; // (a newer version's, or no header to read)
                }
                kept = i;
            }
            SaveInfo row = kept;
            if (bad.count(damaged_key(file.path, file.size))) row.damaged = true;
            out.push_back({file.path, row});
        }
        return out;
    };
    int net_seats = 2;      // a game offered: its players
    bool net_listed = true; // on the internet: in the lobby's list, or by its code only
    int net_where = 0;      // a game offered: 0 this network, 1 the internet (listed), 2 the internet (private)
    int net_delay = cli_net_delay; // input delay in frames (-1: Auto, the default: from the furthest player, kept up in play)
    // The network settings' Auto (net_begin, and the delay in play): no rollback within a LAN's reach (each way, ms),
    // its window otherwise (frames, what memory allows); the delay the frames the furthest player is away past a
    // frame's slack, half of them (two at most) with rollback, which covers the rest.
    static constexpr int kLanOneWayMs = 10;
    static constexpr uint64_t kAutoRollback = 12;
    auto furthest_one_way = [&](std::size_t me, std::size_t seats) {
        int one_way = -1;
        const auto trips = netgame->session().round_trips();
        for (std::size_t s = 0; s < seats && s < trips.size(); ++s)
            if (s != me && trips[s] >= 0) one_way = std::max(one_way, trips[s] / 2);
        return one_way;
    };
    auto auto_delay = [](int one_way, bool rollback) -> uint64_t { return tools::DelayTuner::base(one_way, rollback); };
    tools::net_frame::RoomPlanner room_planner; // (the room timing plan: docs/room-timing.md; the starting delay until a plan comes)
    std::unique_ptr<net::Discovery> discovery; // games on this network, while looked for
    std::unique_ptr<net::LobbyClient> browser; // the lobby's list, while looked at
    std::vector<net::Json> internet_games;
    // (the Join list open: made again every few seconds, the games' players, stage and area as they are now; the lobby
    // asked again every 10 s without waiting for it, its answer taken when it comes)
    bool join_refreshing = false, join_list_asked = false;
    auto join_refreshed = std::chrono::steady_clock::now(), join_asked_at = join_refreshed;
    int internet_from = 0, internet_total = 0; // the lobby's list: the page shown (from this game), and how many there are
    int internet_others = 0;                   // and how many public games are on other versions
    std::vector<net::GameInfo> nearby_games;
    // This computer's cabinet (its first: board 0's settings and backup RAM,
    // as the board has them now), what it brings to a network game; its
    // country, put back when the game's version of it is kept.
    int own_country = 0;
    auto new_netgame = [&] {
        netgame = std::make_unique<NetGame>(build);
        net_game_on = true; // (in a room: a join's state may be coming; reports wait until it's left)
        std::vector<uint8_t> eeprom, backup;
        {
            std::lock_guard<std::mutex> guard(shared.lock);
            const Screen& s = shared.screens[0];
            std::vector<uint16_t> words = s.bus ? std::vector<uint16_t>(s.bus->eeprom().words().begin(), s.bus->eeprom().words().end()) : s.eeprom;
            for (uint16_t w : words) eeprom.push_back(static_cast<uint8_t>(w >> 8)), eeprom.push_back(static_cast<uint8_t>(w));
            backup = s.bus ? std::vector<uint8_t>(s.bus->backup_ram().begin(), s.bus->backup_ram().end()) : s.backup;
        }
        auto words = tools::eeprom_words(eeprom);
        const tools::ArcadeSettings own{words};
        own_country = eeprom.size() == 128 && own.valid() ? own.country() : 0;
        // (a host's room before its game starts: its own cabinet's difficulty, board 0's once it runs)
        if (netgame->host && !netgame->running)
            shared.room_difficulty = static_cast<uint8_t>(eeprom.size() == 128 && own.valid() && own.difficulty() >= 0 && own.difficulty() < 5
                                                              ? own.difficulty() + 1
                                                              : 0);
        netgame->session().set_cabinet(std::move(eeprom), std::move(backup));
    };
    // After a network game: this player's board (its settings, its country
    // back as its own, and its backup RAM: the rankings) kept as this
    // computer's first cabinet, as a cabinet keeps what it played.
    auto keep_seat = [&] {
        if (test_run || !shared.netplay) return;
        if (shared.net_start.state_frame) return; // (a cabinet joined in progress: set up as it was, not from ours: not kept)
        const Screen& s = shared.screens[shared.local];
        Screen& own = shared.screens[0];
        std::vector<uint8_t> bytes;
        for (uint16_t w : s.eeprom) bytes.push_back(static_cast<uint8_t>(w >> 8)), bytes.push_back(static_cast<uint8_t>(w));
        if (own_country) bytes = tools::with_country(bytes, own_country);
        const auto words = tools::eeprom_words(bytes);
        std::vector<uint16_t> eeprom = bytes.size() == 128 ? std::vector<uint16_t>(words.begin(), words.end()) : std::vector<uint16_t>();
        std::vector<uint8_t> backup = s.backup;
        own.eeprom = std::move(eeprom);
        own.backup = std::move(backup);
        save_nvram(data_folder, shared, 1);
        std::printf("spikeout: seat %zu's board kept as this computer's cabinet\n", shared.local + 1);
    };
    auto net_host = [&](bool internet) {
        new_netgame();
        netgame->host = true;
        netgame->internet = internet;
        const std::string name = player_name(settings);
        if (!internet) {
            if (netgame->session().host(name, static_cast<uint8_t>(net_seats))) {
                netgame->set_status("Offered on this network: waiting for players");
                netgame->ready = true;
            } else {
                netgame->fail("Can't offer a game: " + netgame->session().error());
            }
            return;
        }
        netgame->set_status("Connecting to the lobby...");
        NetGame* g = netgame.get();
        g->listed = net_listed;
        g->worker = std::thread([g, name, seats = net_seats, listed = net_listed, build] {
            const auto welcome = tools::lobby_hello(*g->lobby, build, name, net::kLobbyUrl);
            if (!welcome) return g->fail("No lobby: " + g->lobby->error());
            g->session().set_country((*welcome)["country"].as_string()); // (each player's flag in the seat list)
            if (!g->session().host(name, static_cast<uint8_t>(seats))) return g->fail("Can't offer a game: " + g->session().error());
            g->set_status("Finding our address on the internet...");
            tools::find_addresses(*g->lobby, g->session(), (*welcome)["turn"].as_bool(), {});
            const auto code = tools::lobby_offer(*g->lobby, g->session(), name, static_cast<uint8_t>(seats), listed);
            if (!code) return g->fail("The lobby didn't take the game");
            {
                std::lock_guard guard(g->lock);
                g->code = *code;
            }
            g->set_status(std::string(listed ? "Listed on the internet" : "Private") + ": waiting for players");
            g->ready = true;
        });
    };
    auto net_join_nearby = [&](const net::GameInfo& game) {
        new_netgame();
        if (netgame->session().join(game, player_name(settings))) netgame->set_status("Joining " + game.name + "...");
        else netgame->fail("Can't join: " + netgame->session().error());
        netgame->ready = true;
    };
    // Watching (a spectator: docs/netplay.md, "Spectators"): as joining, but no seat.
    auto net_watch_nearby = [&](const net::GameInfo& game) {
        new_netgame();
        netgame->spectator = true;
        if (netgame->session().watch(game, player_name(settings))) netgame->set_status("Watching " + game.name + "...");
        else netgame->fail("Can't watch: " + netgame->session().error());
        netgame->ready = true;
    };
    auto net_by_code = [&](const std::string& code, bool watch) {
        new_netgame();
        netgame->internet = true;
        netgame->spectator = watch;
        netgame->code = code;
        netgame->set_status("Connecting to the lobby...");
        NetGame* g = netgame.get();
        g->worker = std::thread([g, code, watch, name = player_name(settings), build] {
            const auto welcome = tools::lobby_hello(*g->lobby, build, name, net::kLobbyUrl);
            if (!welcome) return g->fail("No lobby: " + g->lobby->error());
            g->session().set_country((*welcome)["country"].as_string());
            if (!g->session().listen()) return g->fail(g->session().error());
            g->set_status("Finding our address on the internet...");
            tools::find_addresses(*g->lobby, g->session(), (*welcome)["turn"].as_bool(), {});
            std::string error;
            if (!tools::lobby_join(*g->lobby, g->session(), build, code, name, error, watch))
                return g->fail(std::string(watch ? "Can't watch " : "Can't join ") + code + ": " + error);
            g->set_status(std::string(watch ? "Watching " : "Joining ") + code + "...");
            g->ready = true;
        });
    };
    auto net_join_code = [&](const std::string& code) { net_by_code(code, false); };
    auto net_watch_code = [&](const std::string& code) { net_by_code(code, true); };
    // The host's start: every board from power-on, each from its player's cabinet.
    auto net_start = [&] {
        if (!netgame || !netgame->host || !netgame->ready) return;
        net::StartInfo info;
        {
            m3::Bus probe(roms);
            info.clock = tools::set_rtc_to_host(probe);
        }
        info.internet = netgame->internet; // (the room's kind, to every player: rollback on each, net_begin)
        netgame->session().start(info);
        if (netgame->internet) { // (the seats with players: a game started alone has free ones to join)
            std::size_t taken = 0;
            for (const std::string& name : netgame->session().players()) taken += name.empty() ? 0 : 1;
            netgame->listed_taken = taken;
            net::Json m = net::Json::object();
            m.set("t", "update"), m.set("taken", static_cast<int>(taken)), m.set("started", true);
            netgame->lobby->send(m);
        }
    };
    std::function<void()> set_up_display; // (the 3D renderer for what the window shows: below, with the GPU)
    // The game started (ours or the host's): this window runs all its boards.
    auto net_begin = [&](const net::StartInfo& start) {
        // (the network settings chosen by themselves, nothing to set (the owner's choice, 2026-11-04): rollback for a
        // game through the internet or with a player further than a LAN's; the input delay from the furthest player,
        // kept up to date in play (below); the board mode by this PC's speed, as before. --net-delay N and
        // --net-rollback N force them, for tests.)
        const bool spectator = start.my_seat >= start.seats;
        const int one_way = furthest_one_way(start.my_seat, start.seats);
        // (the room's kind as its host made it, not how this machine came in: a joiner from the nearby list of an internet
        // room took none, its host 1 ms away, while the host had rollback (and a far player joining later would have been
        // waited for every frame by it), the owner's two windows, 2026-11-29)
        if (!net_rollback_forced)
            shared.rollback_wanted = !spectator && (start.internet || netgame->internet || one_way > kLanOneWayMs) ? kAutoRollback : 0;
        const uint64_t delay = net_delay >= 0 ? static_cast<uint64_t>(net_delay) : auto_delay(one_way, shared.rollback_wanted > 0);
        std::printf("spikeout: network settings: %s, input delay %llu (the furthest player %d ms away one way)\n",
                    shared.rollback_wanted ? ("rollback over " + std::to_string(shared.rollback_wanted) + " frames").c_str()
                                           : "waiting for inputs",
                    static_cast<unsigned long long>(delay), one_way);
        std::vector<uint8_t> state; // (a game joined in progress: every board as the host had them)
        if (start.state_frame) {
            if (start.state_raw) { // (put together from chunks several players sent: as it is; packed for a problem's bundle)
                tools::problems::keep_join_state(*start.state_frame, net::compress(start.state));
                state = std::move(start.state);
            } else {
                tools::problems::keep_join_state(*start.state_frame, start.state); // (as it came, packed: for a problem's bundle)
                if (auto unpacked = net::decompress(start.state)) state = std::move(*unpacked);
                else std::printf("spikeout: the host's state doesn't unpack\n");
            }
        } else if (!test_state_file.empty() && netgame->host) { // (tests: SPIKEOUT_TEST_NET_STATE, above, as gamerun's)
            std::vector<uint8_t> bytes = test_state_file;
            if (bytes.size() >= 4 && bytes[0] == 0x28 && bytes[1] == 0xB5 && bytes[2] == 0x2F && bytes[3] == 0xFD)
                if (auto unpacked = net::decompress(bytes)) bytes = std::move(*unpacked);
            state = tools::read_state_file(std::move(bytes)).state;
        }
        // (tests: SPIKEOUT_TEST_NET_HISTORY=FILE.inputs@FRAME, the room's history, as gamerun --net-history)
        if (const char* h = std::getenv("SPIKEOUT_TEST_NET_HISTORY"); h && *h) {
            const std::string spec = h;
            const std::size_t at = spec.rfind('@');
            tools::net_record::Reader rec;
            if (at != std::string::npos && rec.load(spec.substr(0, at)).empty()) {
                const uint64_t upto = std::strtoull(spec.c_str() + at + 1, nullptr, 0);
                netgame->session().preload_history(rec.first, tools::net_record::history_frames(rec, upto, start.seats));
                std::printf("spikeout: the room's history preloaded: frames %llu-%llu (SPIKEOUT_TEST_NET_HISTORY)\n",
                            static_cast<unsigned long long>(rec.first), static_cast<unsigned long long>(std::min(upto, rec.end()) - 1));
            }
        }
        reset_game([&] {
            shared.netplay = netgame->play.get();
            // (tests: SPIKEOUT_TEST_HOLD_INPUTS=N, this machine's inputs sent N frames' time late, as gamerun
            // --net-hold-inputs: the others go on on guesses meanwhile, with rollback)
            if (const char* hold = std::getenv("SPIKEOUT_TEST_HOLD_INPUTS"))
                shared.netplay->session().hold_inputs(std::strtoull(hold, nullptr, 0));
            shared.inputs = &netgame->table;
            shared.spectating = start.my_seat >= start.seats; // (a spectator: no seat; the first board shown)
            shared.local = shared.spectating ? 0 : start.my_seat;
            shared.watched = shared.local;
            shared.net_start = start;
            shared.input_delay = delay;
            net::events::add(net::events::Kind::delay, 0xFF, 0xFF, delay, start.state_frame ? *start.state_frame : 0); // (the timeline)
            shared.net_state = std::move(state);
            shared.net_rec.close(), shared.net_record_wanted = true; // (this game recorded: tools/net_record.hpp)
            shared.comm_error_noted = false;
            shared.net_hashes.clear();
            if (!start.state_frame) tools::problems::keep_join_state(0, {}); // (a game from its start: the last game's forgotten)
            shared.catching_up = start.state_frame.has_value();
            shared.catch_up_behind = 0, shared.catch_up_start = 0;
            shared.rollback_end.clear(), shared.rollback_from = start.state_frame ? ~0ull : 0; // (joined in progress: none until caught up)
            boards = start.seats;
            shared.boards = boards;
            focus = shared.local;
        });
        netgame->running = true;
        { // (an internet room, joined by its code or hosted: losing everyone at once, the room is looked for (below))
            std::lock_guard guard(netgame->lock);
            netgame->session().hold_when_alone(netgame->internet && !spectator && !netgame->code.empty());
        }
        // (problems in this game: a bundle each, tools/problem_report.hpp; the hang watchdog on while it runs)
        netgame->play->on_problem([&problems](const std::string& kind, const std::string& what, uint64_t frame) { problems.note(kind, what, frame); });
        netgame->play->on_state_packed = [](uint64_t frame, const std::vector<uint8_t>& packed) { tools::problems::keep_join_state(frame, packed); };
        watchdog.arm(true);
        net_game_began = std::chrono::steady_clock::now(), net_game_first_frame = shared.shown_frame.load();
        shared.net_frames = 0, shared.net_stutters = 0, shared.net_worst_ms = 0;
        shared.room_id = netgame->session().session_id();
        tools::history::History::get().game_began(tools::hex64(shared.room_id.load()), history_sample());
        shared.areas_seen[0] = 0, shared.areas_seen[1] = 0, shared.stage_ids_seen = 0;
        net_sync_from[0] = shared.sync_slowed, net_sync_from[1] = shared.sync_sooner, net_sync_from[2] = shared.sync_free;
        if (shared.spectating)
            std::printf("spikeout: watching a network game of %u cabinets%s\n", start.seats,
                        start.state_frame ? " (in progress)" : "");
        else
            std::printf("spikeout: network game, seat %u of %u, input delay %llu%s\n", start.my_seat + 1, start.seats,
                        static_cast<unsigned long long>(delay), start.state_frame ? " (joined in progress)" : "");
        if (set_up_display) set_up_display();
    };
    // Ours out of step with the host's boards: every board again from its
    // state, the inputs since fed again, run unpaced until caught up.
    auto net_resync = [&](const net::StartInfo& again) {
        auto unpacked = net::decompress(again.state);
        if (!unpacked || !again.state_frame) return;
        watchdog.arm(false); // (the boards stopped and set up again: no frames meanwhile)
        reset_game([&] {
            shared.net_state = std::move(*unpacked);
            netgame->session().feed_inputs(*again.state_frame, [&] { netgame->table.reset(); }); // (cleared under the session's lock)
            shared.net_rec.close(), shared.net_record_wanted = true; // (put back from the host's state: recorded again from here)
            shared.rollback_end.clear(), shared.rollback_from = ~0ull; // (rollback: none until caught up)
            shared.catching_up = true;
        });
        watchdog.arm(true);
        std::printf("spikeout: put back in step with the host (frame %llu)\n", static_cast<unsigned long long>(*again.state_frame));
    };
    // Leaving: back to this computer's own cabinets, as they were.
    // (one board here: its state to the others first, so that each runs this cabinet on whole; a few seconds at most)
    auto parting = [&] {
        if (!netgame || !netgame->running || netgame->session().held() || !shared.one_board_game || shared.one_board_frame == ~0ull) return;
        shared.parting_wanted = true;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!shared.parted && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        // (its sending awaited 10 s at most, as gamerun: leaving sends nothing more since 0.1.0-preview5.1, and a state
        // not finished by then left the others without this board whole, a joiner of our seat waiting for good)
        const auto sent_by = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        // (its backup with the backup sender first, then the session's sending: its state goes as its backup since 2026-12-02)
        while (((shared.netplay && shared.netplay->backups_sending()) || netgame->session().sending()) && std::chrono::steady_clock::now() < sent_by)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::printf("spikeout: %s\n", shared.parted ? "this board's state sent, leaving" : "leaving without this board's state sent");
        shared.parting_wanted = false, shared.parted = false, shared.parting_frame = 0, shared.parting_ends_run = false;
    };
    // A network game's numbers as it ends (tools/problem_report.hpp, part 2): what it measured, no names or addresses.
    auto game_stats = [&] {
        using tools::problems::json_text;
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - net_game_began).count();
        std::string j = "{\"version\":" + json_text(net::kVersion) + ",\"os\":" + json_text(tools::report::os_name()) +
                        ",\"room\":" + json_text(tools::hex64(shared.room_id.load())) + // (the same on each PC of the room)
                        ",\"cpu\":" + json_text(tools::report::cpu_name()) +
                        ",\"threads\":" + std::to_string(std::thread::hardware_concurrency()) +
                        ",\"seats\":" + std::to_string(shared.boards) + ",\"spectator\":" + (shared.spectating ? "true" : "false") +
                        ",\"internet\":" + (netgame->internet ? "true" : "false") + ",\"host\":" + (netgame->host ? "true" : "false") +
                        ",\"one_board\":" + (shared.one_board_frame.load() != ~0ull ? "true" : "false") +
                        ",\"rollback\":" + (shared.rollback ? "true" : "false") +
                        ",\"input_delay\":" + std::to_string(shared.input_delay.load()) +
                        ",\"seconds\":" + std::to_string(static_cast<long long>(seconds)) +
                        // ("frames": the frames shown, paced: before preview5 the shown board's frame number since net_begin,
                        // wrong for a game joined in progress or started afresh; "smooth": a sign of the new count)
                        ",\"frames\":" + std::to_string(shared.net_frames.load()) + ",\"smooth\":{\"stutters\":" +
                        std::to_string(shared.net_stutters.load()) + ",\"longest_gap_ms\":" + std::to_string(shared.net_worst_ms.load()) +
                        ",\"sync_slowed\":" + std::to_string(shared.sync_slowed - net_sync_from[0]) +
                        ",\"sync_sooner\":" + std::to_string(shared.sync_sooner - net_sync_from[1]) +
                        ",\"sync_unpaced\":" + std::to_string(shared.sync_free - net_sync_from[2]) + "},\"round_trips\":[";
        const auto trips = netgame->session().round_trips();
        for (std::size_t s = 0; s < trips.size() && s < shared.boards; ++s) j += (s ? "," : "") + std::to_string(trips[s]);
        j += "],\"rollback_report\":" + json_text(shared.rollback ? shared.rollback->report() : std::string());
        j += ",\"room_plan\":" + (shared.netplay && !shared.spectating ? room_planner.report_json(*shared.netplay, shared.local, shared.boards) : std::string("null")); // (docs/room-timing.md)
        { // (the areas gone through, by the game's own numbers, and its raw stage ids: area_of, stage_of)
            j += ",\"areas\":[";
            bool first_area = true;
            for (int n = 0; n < 128; ++n)
                if (shared.areas_seen[n / 64].load() >> (n % 64) & 1) j += (first_area ? "" : ",") + std::to_string(n), first_area = false;
            j += "],\"stage_ids\":[";
            bool first_id = true;
            for (int n = 0; n < 32; ++n)
                if (shared.stage_ids_seen.load() >> n & 1) j += (first_id ? "" : ",") + std::to_string(n), first_id = false;
            j += "]";
        }
        // (each catch-up this game, as it ended: player or spectator, how, how long, from how far, how fast; restarts:
        // a spectator's Left/Right starting it again)
        // (the lobby takes 8192 bytes: a game of very many joins goes without them)
        const std::string joins = tools::net_frame::JoinLog::get().take_json();
        j += ",\"joins\":" + (joins.size() <= 3500 ? joins : std::string("[]"));
        j += ",\"node_check\":" + json_text(netgame->play->node_check().report()) + ",\"problems\":{";
        bool first = true;
        for (const auto& [kind, n] : problems.counts_by_kind()) j += (first ? "" : ",") + json_text(kind) + ":" + std::to_string(n), first = false;
        j += "},\"problems_not_kept\":{";
        first = true;
        for (const auto& [kind, n] : problems.dropped_by_kind()) j += (first ? "" : ",") + json_text(kind) + ":" + std::to_string(n), first = false;
        return j + "}" + tools::history::History::get().summary_json() + "}";
    };
    // (kept to send: the numbers, and the game's history, a line of its own with the same room: tools/game_history.hpp)
    auto keep_game_reports = [&] {
        tools::problems::keep_stats(report_folder, game_stats());
        tools::problems::keep_stats(report_folder,
                                    tools::history::History::get().json("\"version\":" + tools::problems::json_text(net::kVersion) + ",\"room\":" +
                                                                        tools::problems::json_text(tools::hex64(shared.room_id.load())) +
                                                                        ",\"seat\":" + std::to_string(shared.spectating ? 0 : shared.local + 1) +
                                                                        ",\"host\":" + (netgame->host ? "true" : "false")),
                                    "history");
    };
    auto net_leave = [&](const char* why = "left") {
        if (!netgame) return;
        if (netgame->running) tools::history::History::get().game_ended(why);
        watchdog.arm(false); // (the boards stopped and set up again below: no frames meanwhile)
        netgame->play->on_problem(nullptr);
        if (netgame->running && settings.send_reports >= 1 && (!test_run || report_test)) keep_game_reports();
        parting();
        const bool hosted = netgame->session().hosting(); // (now: the host may have changed)
        netgame->session().leave();
        // (ours: off this computer's own list at once, as the others' (kClosed). With players still in it the game goes on
        // at its next host, listed from there)
        if (hosted && discovery) discovery->closed(netgame->session().session_id(), netgame->session().port());
        net::events::record_to(""); // (the game's timeline file finished: NAME.events beside its recording)
        if (netgame->running)
            reset_game([&] {
                if (!shared.spectating) keep_seat(); // (this player's board, as this computer's cabinet: while still in the game)
                shared.spectating = false, shared.watched = 0;
                shared.netplay = nullptr;
                shared.inputs = nullptr;
                shared.catching_up = false; // (left before catching up: paced again)
                boards = own_boards;
                shared.boards = boards;
                focus = 0;
                if (!test_run) load_nvram(data_folder, shared, boards);
                shared.net_rec.close(), shared.net_record_wanted = false; // (the recording ends with the game)
            });
        problems.game_over(); // (a problem's bundle waiting to be saved again: now, the recording complete)
        netgame.reset();
        if (set_up_display) set_up_display();
        { // (its recordings closed now: their inputs to send, if the player said yes; the list emptied for the next game)
            std::vector<std::string> recordings;
            {
                std::lock_guard guard(shared.recordings_lock);
                recordings = std::exchange(shared.game_recordings, {});
            }
            if (settings.send_reports >= 1 && (!test_run || report_test))
                for (const std::string& r : recordings) tools::problems::keep_inputs(report_folder, r);
        }
        net_game_on = false;
        send_reports(); // (the game over: its numbers, inputs and any problem bundle sent, if the player said yes)
    };
#ifdef SPIKEOUT_GPU
    set_up_display = set_up_3d;
#endif

#ifdef SPIKEOUT_GPU
    // ---- The menu's pages ----
    std::function<ui::MenuPage()> update_page_made; // (the update's page: update_page, below)
    bool settings_changed = false;
    bool window_moved = false; // (its size or place changed by the player: settings.ini written at the end)
    auto changed = [&] { settings_changed = true; };
    auto back_item = [&] { return ui::MenuItem{"Back", "Back to the previous page.", {}, {}, [&] { menu.pop(); }}; };
    // Display (the picture's shape and what's shown over it), Graphics (the 3D's quality: speed against sharpness)
    // and Filters (the arcade picture's look), the owner's three pages. Settings that do nothing as things are set
    // are left out (made again as they change): Widescreen HUD at the arcade's shape, 2D softness with Sharp.
    std::function<ui::MenuPage()> display_page_made, filters_page_made, sound_page_made;
    auto display_page = [&] {
        ui::MenuPage p{"Display", "", {}};
        if (!kWholeScreenOnly) {
            p.items.push_back({"Fullscreen", "Play fullscreen or in a window.", [&] { return on_off(settings.fullscreen); },
                               [&](int) {
                                   settings.fullscreen = !settings.fullscreen;
                                   SDL_SetWindowFullscreen(window, settings.fullscreen);
                                   changed();
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        if (tools::ExternalScreen::possible())
            p.items.push_back({"Monitor",
                               "With a monitor or a TV connected. Game: it's on the monitor by itself, full screen, and the "
                               "controls and this menu are here. Mirror: the monitor shows the same as this screen.",
                               [&] { return std::string(settings.external_screen ? "Game" : "Mirror"); },
                               [&](int) {
                                   settings.external_screen = !settings.external_screen;
                                   changed();
                               }});
        // (the game on a monitor: the shape there, kept apart from this screen's)
        static constexpr const char* kShapeNames[] = {"Arcade", "The window's", "16:10", "16:9", "21:9"};
        p.items.push_back({external.window() ? "Picture shape (monitor)" : "Picture shape",
                           "Arcade: the screen as the cabinet's. Wider shapes open the gameplay's 3D out to the "
                           "sides (the same height, as Supermodel's widescreen); the 2D (scores, text) stays in the "
                           "middle, its plain edges carried across. The game decides what's there for its own "
                           "screen, so things can appear late at the far sides.",
                           [&] {
                               const int shape = std::clamp(picture_shape(), 0, 4);
                               return std::string(external.window() && shape == 1 ? "The monitor's" : kShapeNames[shape]);
                           },
                           [&](int d) {
                               picture_shape() = (picture_shape() + d + 5) % 5;
                               changed();
                               set_up_3d();
                               menu.replace(display_page_made()); // (Widescreen HUD shown or not)
                           }});
        if (shared.extend > 0) {
            p.items.push_back({"Widescreen HUD",
                               "With a wider picture shape: the game's energy bars, scores, credits, the other players "
                               "and the radar moved out to the corners, the time and the "
                               "messages left in the middle. Off: where the arcade's screen has them.",
                               [&] { return on_off(settings.hud_corners); },
                               [&](int) {
                                   settings.hud_corners = !settings.hud_corners;
                                   changed();
                                   set_up_3d();
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        p.items.push_back({"Show FPS",
                           "The frames shown a second, in the top right corner (the arcade's are 57.5).",
                           [&] { return on_off(settings.show_fps); },
                           [&](int) {
                               settings.show_fps = !settings.show_fps;
                               if (!settings.show_fps) menu.set_fps("");
                               changed();
                           }});
        p.items.back().toggle = true; // (a switch)
        p.items.push_back({"Network status",
                           "In a network game, each seat under the frame rate: the players, their connection (bars "
                           "and round trip), and who joined, left or dropped.",
                           [&] { return on_off(settings.show_net); },
                           [&](int) {
                               settings.show_net = !settings.show_net;
                               changed();
                           }});
        p.items.back().toggle = true; // (a switch)
        p.items.push_back(back_item());
        return p;
    };
    display_page_made = display_page;
    auto graphics_page = [&] {
        ui::MenuPage p{"Graphics", "", {}};
        p.items.push_back({"Render scale",
                           kTouchDevice ? "How sharp the 3D is: 1x is the arcade's own 384 lines. Higher is more work for your device: "
                                          "lower it if the game isn't smooth."
                                        : "How sharp the 3D is: 1x is the arcade's own 384 lines. Auto draws it as large as the window "
                                          "shows it. Higher needs a faster graphics card.",
                           [&] {
                               if (settings.render_scale == 0 && draw_scale == 0) return std::string("Auto");
                               return settings.render_scale == 0 ? "Auto (" + std::to_string(draw_scale / settings.antialiasing) + "x)"
                                                                 : std::to_string(settings.render_scale) + "x";
                           },
                           [&](int d) {
                               settings.render_scale = std::clamp(settings.render_scale + d, tools::kMinRenderScale, tools::kMaxRenderScale);
                               changed();
                               set_up_3d();
                           }});
        if (!kTouchDevice) // (none on iOS: too much for a tablet, Settings::antialiasing)
        p.items.push_back({"Antialiasing",
                           "Smooths jagged edges: the 3D drawn 2, 3 or 4 times as large again each way and averaged "
                           "down. Cleaner, but 4, 9 or 16 times the work.",
                           [&] { return settings.antialiasing == 1 ? std::string("Off") : std::to_string(settings.antialiasing) + "x"; },
                           [&](int d) {
                               settings.antialiasing = std::clamp(settings.antialiasing + d, 1, 4);
                               changed();
                               set_up_3d();
                           }});
        p.items.push_back({"Quads drawn whole",
                           "Draws four-sided polygons whole, as the Real3D does, rather than as two triangles "
                           "(Supermodel's quad rendering). Only bent or unevenly textured ones look different.",
                           [&] { return on_off(settings.quads); },
                           [&](int) {
                               settings.quads = !settings.quads;
                               shared.quads = settings.quads;
                               changed();
                               set_up_3d();
                           }});
        p.items.back().toggle = true; // (a switch)
        if (!kTouchDevice) // (iOS: always the GPU, Settings::gpu_3d)
        p.items.push_back({"3D renderer",
                           "Which part of your computer draws the 3D: the graphics card (GPU), or the processor "
                           "(CPU, the reference the GPU is checked against).",
                           [&] {
                               if (settings.gpu_3d && !real3d_gpu) return std::string("GPU (not available: CPU)");
                               return std::string(settings.gpu_3d ? "GPU" : "CPU");
                           },
                           [&](int) {
                               settings.gpu_3d = !settings.gpu_3d;
                               changed();
                               set_up_3d();
                           }});
        p.items.push_back({"Smooth motion",
                           "A picture each refresh of your screen, the 3D placed between the game's frames, so motion "
                           "looks smooth on a fast screen (100 Hz and more). The game still runs at the arcade's 57.5 "
                           "frames a second. Adds up to one frame (17 ms) of delay. GPU renderer only. Off: the "
                           "arcade's own pictures.",
                           [&] { return on_off(settings.smooth_motion); },
                           [&](int) {
                               settings.smooth_motion = !settings.smooth_motion;
                               changed();
                           }});
        p.items.back().toggle = true; // (a switch)
        p.items.push_back(back_item());
        return p;
    };
    auto filters_page = [&] {
        ui::MenuPage p{"Filters", "", {}};
        p.items.push_back({"CRT colours",
                           "The colours as an arcade monitor showed them (Supermodel's CRT colours): Sega arcade is a "
                           "Japanese cabinet's, bluer whites and richer reds; then a Sony studio monitor and the TV "
                           "standards of Japan, the US and Europe. Off: the game's colours as they are.",
                           [&] { return std::string(gpu::Presenter::kCrtColourNames[settings.crt_colours]); },
                           [&](int d) {
                               settings.crt_colours = (settings.crt_colours + d + 6) % 6;
                               presenter->set_look(settings.crt_colours, settings.screen_filter);
                               changed();
                           }});
        p.items.push_back({"Screen filter",
                           "Scanlines: the dark lines between the arcade monitor's rows. CRT: those, its red, green "
                           "and blue stripes and slightly darker corners. The lines need a large window or "
                           "fullscreen to show.",
                           [&] { return std::string(gpu::Presenter::kFilterNames[settings.screen_filter]); },
                           [&](int d) {
                               settings.screen_filter = (settings.screen_filter + d + 3) % 3;
                               presenter->set_look(settings.crt_colours, settings.screen_filter);
                               changed();
                           }});
        p.items.push_back({"2D scaling",
                           "How the arcade's 2D (the score, the text, the title and map screens) is enlarged to the "
                           "window, its 496 x 384 pixels drawn far larger. Sharp-smooth: every pixel a crisp block of "
                           "the same size, its edges blended, also over the 3D. Sharp: each window pixel the arcade "
                           "pixel it falls in, uneven where the scale isn't a whole number. Smooth: blended all over, "
                           "softer. Bicubic: softer still. Biquintic: smooth, a little crisper than Smooth. (Smooth, "
                           "Bicubic and Biquintic are Supermodel's 2D upscaling filters.)",
                           [&] { return std::string(gpu::Presenter::kLayerNames[settings.layers_2d]); },
                           [&](int d) {
                               settings.layers_2d = (settings.layers_2d + d + 5) % 5;
                               presenter->set_layers(settings.layers_2d, settings.layers_softness[settings.layers_2d]);
                               changed();
                               menu.replace(filters_page_made()); // (2D softness shown or not)
                           }});
        if (settings.layers_2d != 0)
            p.items.push_back({"2D softness",
                               "How soft the 2D scaling is, kept for each kind. Sharp-smooth: how wide the blend between "
                               "two pixels is (25%: one screen pixel; 0%: as Sharp; 100%: close to Smooth). Smooth, Bicubic, Biquintic: "
                               "how much of the filter is used (100%: all of it; less: crisper). Not used with Sharp.",
                               [&] {
                                   return settings.layers_2d == 0 ? std::string("-")
                                                                  : std::to_string(settings.layers_softness[settings.layers_2d]) + "%";
                               },
                               [&](int d) {
                                   if (settings.layers_2d == 0) return;
                                   int& s = settings.layers_softness[settings.layers_2d];
                                   s = std::clamp(s + 5 * d, 0, 100);
                                   presenter->set_layers(settings.layers_2d, s);
                                   changed();
                               }});
        p.items.push_back(back_item());
        return p;
    };
    filters_page_made = filters_page;
    // The outputs opened again for the speaker settings (here, not in the
    // page: its items run it after the page's making has returned).
    auto reopen_sound = [&] {
        if (sound) sound->open(speaker_setup());
        changed();
    };
    auto sound_page = [&] {
        ui::MenuPage p{"Sound", "", {}};
        // (each a slider, as players didn't know the effects and the music go past 100%: Left / Right 10% a step, the
        // mouse to the nearest 5%; the effects' and the music's fill orange past 100%, the arcade's level)
        auto volume = [&](const char* label, const char* help, int& v, int most) {
            auto apply = [&] {
                if (sound) sound->set_volumes(effects_volume(settings), music_volume(settings));
                changed();
            };
            ui::MenuItem it{label, help, [&v] { return std::to_string(v) + "%"; }, [&v, most, apply](int d) {
                                v = std::clamp(v + 10 * d, 0, most);
                                apply();
                            }};
            it.slider_max = most;
            it.slider_mark = most > 100 ? 100 : -1;
            it.level = [&v] { return v; };
            it.set = [&v, most, apply](int level) {
                v = std::clamp((level + 2) / 5 * 5, 0, most);
                apply();
            };
            return it;
        };
        p.items.push_back(volume("Volume", "Everything: the effects and the music together.", settings.volume, 100));
        p.items.push_back(volume("Sound effects",
                                 "Hits, voices and effects: the sound board's two SCSPs. 100% is the arcade's level (as "
                                 "Supermodel's); up to 200% for louder voices and hits.",
                                 settings.sound_volume, 200));
        p.items.push_back(volume("Music", "The music board's tunes. 100% is the arcade's level; up to 200%.",
                                 settings.music_volume, 200));
        // Team voice (tools/voice_chat.hpp, docs/voice.md)
        p.items.push_back({"Voice chat",
                           "Talk with the other players of a network or arcade link game, and hear them. The microphone "
                           "opens only once Push-to-talk (Controls) is first pressed. Off: nothing heard, nothing sent.",
                           [&] { return on_off(settings.voice_chat); },
                           [&](int) {
                               settings.voice_chat = !settings.voice_chat;
                               changed();
                               menu.replace(sound_page_made()); // (its other items shown or not)
                           }});
        p.items.back().toggle = true; // (a switch)
        if (settings.voice_chat) { // (off: the rest of voice hidden, as 2D softness with Sharp)
        p.items.push_back({"Voice mode",
                           "Hold: the microphone on while Push-to-talk is held. Toggle: each press turns it on or off. "
                           "Either way only speech is sent.",
                           [&] { return std::string(settings.voice_toggle ? "Toggle" : "Hold"); },
                           [&](int) {
                               settings.voice_toggle = !settings.voice_toggle;
                               voice_toggled = false;
                               changed();
                           }});
        p.items.push_back(volume("Voice volume", "The other players' voices only. 100% as they come; up to 200%.",
                                 settings.voice_volume, 200));
        p.items.push_back({"Echo cancellation",
                           "Takes the game's sound and the other players' voices out of your microphone, so that they "
                           "don't hear themselves or the game through your speakers. With headphones it can be off.",
                           [&] { return on_off(settings.echo_cancel); },
                           [&](int) {
                               settings.echo_cancel = !settings.echo_cancel;
                               changed();
                           }});
        p.items.back().toggle = true; // (a switch)
        p.items.push_back({"Microphone test",
                           "Speak and watch the bar: green means your team hears you (the speech gate lets it through). "
                           "Works alone, with no room; nothing is sent.",
                           {}, {}, [&] {
                               ui::MenuPage t{"Microphone test", "", {}};
                               t.items.push_back({"Microphone",
                                                  "Speak as you would in a game. Green: your team hears you. Yellow: "
                                                  "loud. Red: too loud. Nothing is sent.",
                                                  [&] {
                                                      if (!mic_test.error().empty()) return mic_test.error();
                                                      if (!mic_test.ready()) return std::string("Opening...");
                                                      return std::string(mic_test.segments() >= tools::MicTest::kLoud ? "Too loud"
                                                                         : mic_test.quiet()                            ? "Quiet"
                                                                                                                       : "Good");
                                                  }, {}, {}, true});
                               t.items.back().meter = [&] { return mic_test.segments(); };
                               t.items.back().meter_segments = tools::MicTest::kSegments;
                               t.items.back().meter_yellow = tools::MicTest::kYellow;
                               t.items.back().meter_red = tools::MicTest::kLoud;
                               t.items.push_back({"Hear yourself",
                                                  "Plays your microphone back as your team hears it: the echo canceller, "
                                                  "then coded and decoded at the game's quality. Best with headphones.",
                                                  [&] { return on_off(mic_hear); },
                                                  [&](int) { mic_hear = !mic_hear; }});
                               t.items.back().toggle = true; // (a switch)
                               t.items.push_back(back_item());
                               menu.push(std::move(t));
                           }});
        }
        // The outputs SDL has, by name ("" the default), and how many channels one has.
        auto outputs = [] {
            std::vector<std::string> names{""};
            int n = 0;
            SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
            for (int i = 0; i < n; ++i)
                if (const char* d = SDL_GetAudioDeviceName(ids[i])) names.emplace_back(d);
            SDL_free(ids);
            return names;
        };
        auto channels = [](const std::string& name) {
            SDL_AudioSpec spec{};
            int frames = 0;
            return SDL_GetAudioDeviceFormat(audio_device(name), &spec, &frames) ? spec.channels : 0;
        };
        // (The items keep a copy of `channels`: they're used after this page's
        // making has returned, when a setting changes.)
        static constexpr const char* kSpeakerNames[] = {"Stereo", "Four channels", "Two outputs"};
        p.items.push_back(
            {"Speakers",
             "The cabinet's front pair (first sound chip, music) and rear pair (second chip). Stereo mixes them. Four "
             "channels: both pairs to one output, for quad, 5.1 or 7.1 speakers set up in your system (else mixed to stereo). "
             "Two outputs: each pair to an output of its own.",
             [&, channels] {
                 std::string v = kSpeakerNames[settings.speakers];
                 if (settings.speakers == 1) {
                     const int c = channels(settings.front_output);
                     if (c > 0 && c < 4) v += " (" + std::to_string(c) + " here: mixed)";
                 }
                 return v;
             },
             [&](int d) {
                 settings.speakers = (settings.speakers + d + 3) % 3;
                 reopen_sound();
                 menu.refresh();
             }});
        auto output_item = [&](const char* label, const char* help, std::string& chosen) {
            return ui::MenuItem{label, help,
                                [&chosen] { return chosen.empty() ? std::string("Default") : chosen; },
                                [&, outputs](int d) {
                                    const std::vector<std::string> names = outputs();
                                    std::size_t at = 0;
                                    for (std::size_t i = 0; i < names.size(); ++i)
                                        if (names[i] == chosen) at = i;
                                    const auto n = static_cast<int>(names.size());
                                    chosen = names[static_cast<std::size_t>((static_cast<int>(at) + d + n) % n)];
                                    if (settings.speakers != 0) reopen_sound();
                                }};
        };
        p.items.push_back(output_item("Front output", "Where the front pair (or all four channels) goes.", settings.front_output));
        p.items.push_back(output_item("Rear output", "Where the rear pair goes, with front and rear on two outputs.",
                                      settings.rear_output));
        p.items.push_back(back_item());
        return p;
    };
    sound_page_made = sound_page;
    // Controls: one page for a player (the menu shows player 1's only; player 2's settings stay, for a second cabinet
    // with --boards 2 or several pads on one computer later). The device at the top picks whose buttons the rows
    // show and set: the keyboard or a connected pad (choosing a pad makes it the player's). Both always play.
    SDL_JoystickID controls_device = 0; // (0: the keyboard)
    SDL_JoystickID menu_button_held_by = 0;
    auto device_pad = [&]() -> SDL_Gamepad* {
        for (SDL_Gamepad* pad : gamepads)
            if (SDL_GetGamepadID(pad) == controls_device) return pad;
        controls_device = 0; // (unplugged: back to the keyboard)
        return nullptr;
    };
    auto controls_page = [&](std::size_t player) {
        ui::MenuPage p{"Controls", "Enter: change. Delete: none.", {}};
        p.items.push_back(
            {"Device",
             "The keyboard or a pad: whose buttons to set below. Both play; the pad chosen here is this player's. A pad's "
             "left stick moves too, and Guide (or Back + Start) opens the menu.",
             [&] {
                 SDL_Gamepad* pad = device_pad();
                 if (pad) {
                     const char* name = SDL_GetGamepadName(pad);
                     return std::string(name ? name : "Pad");
                 }
                 if (kTouchDevice && !SDL_HasKeyboard() && gamepads.empty()) return std::string("Nothing connected");
                 return std::string(gamepads.empty() ? "Keyboard (no pad connected)" : "Keyboard");
             },
             [&, player](int d) {
                 device_pad();
                 // The keyboard, then each connected pad, round.
                 const auto n = static_cast<int>(gamepads.size()) + 1;
                 int at = 0;
                 for (std::size_t g = 0; g < gamepads.size(); ++g)
                     if (SDL_GetGamepadID(gamepads[g]) == controls_device) at = static_cast<int>(g) + 1;
                 at = (at + d + n) % n;
                 controls_device = at == 0 ? 0 : SDL_GetGamepadID(gamepads[static_cast<std::size_t>(at - 1)]);
                 if (at > 0) {
                     settings.pads[player] = pad_guid(gamepads[static_cast<std::size_t>(at - 1)]);
                     changed();
                 }
                 menu.refresh();
             }});
        if (player == 0)
            p.items.push_back({"Touch controls",
                               "The buttons on a touch screen: a stick wherever your left thumb goes down, the four buttons "
                               "on the right, Coin and Start between them. Auto: shown unless a controller is connected." +
                                   std::string(kTouchDevice ? " The menu's button at the top right stays." : ""),
                               [&] {
                                   static constexpr const char* kModes[] = {"Auto", "Always", "Hidden"};
                                   return std::string(kModes[std::clamp(settings.touch_controls, 0, 2)]);
                               },
                               [&](int d) {
                                   settings.touch_controls = (settings.touch_controls + d + 3) % 3;
                                   changed();
                                   menu.refresh();
                               }});
        if (player == 0)
            p.items.push_back({"Touch stick",
                               "Floating: the stick goes wherever your thumb comes down on its side of the screen, and "
                               "follows it. Fixed: it stays where it's drawn.",
                               [&] { return std::string(settings.touch_stick_fixed ? "Fixed" : "Floating"); },
                               [&](int) {
                                   settings.touch_stick_fixed = !settings.touch_stick_fixed;
                                   changed();
                                   menu.refresh();
                               }});
        if (player == 0 && touch_menu) {
            p.items.push_back({"Save button on screen",
                               "A small Save button with the touch controls, under the menu's button: a tap saves the game as it "
                               "is. Not in network or Arcade link games.",
                               [&] { return on_off(settings.touch_save); },
                               [&](int) {
                                   settings.touch_save = !settings.touch_save;
                                   changed();
                                   menu.refresh();
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        // (the touch buttons arranged: the menu closes, the game stays paused, Done comes back here; a computer's
        // only while its touch buttons are shown, with the mouse)
        if (player == 0 && (kTouchDevice || settings.touch_controls != 2))
            p.items.push_back({"Arrange touch buttons",
                               "Drag the four buttons, Coin, Start and the stick wherever you want them, and choose the "
                               "buttons' and the stick's sizes. Reset puts them back as they were at first.",
                               {}, {}, [&] {
                                   menu.close();
                                   touch.start_editing();
                               }});
        // (a touch screen with no keyboard and no pad: no keys or buttons to set, so none listed; connected later, the
        // page shows them when it's opened again)
        if (kTouchDevice && !SDL_HasKeyboard() && gamepads.empty()) {
            p.items.push_back({"Connect a controller or a keyboard to set its buttons here.", "", {}, {}, {}, true});
            p.items.push_back(back_item());
            return p;
        }
        for (std::size_t a = 0; a < tools::kActions; ++a) {
            p.items.push_back(
                {tools::kActionNames[a], "",
                 [&, player, a] {
                     if (SDL_Gamepad* pad = device_pad()) return pad_input_name(settings.pad_buttons[player][a], pad);
                     const int key = settings.keys[player][a];
                     return key > 0 ? std::string(SDL_GetScancodeName(static_cast<SDL_Scancode>(key))) : std::string("None");
                 },
                 {},
                 [&, player, a] {
                     const std::string action = tools::kActionNames[a];
                     if (!device_pad()) {
                         menu.capture("Press a key for " + action + " (Esc: cancel)", [&, player, a](const SDL_Event& e) {
                             if (e.type != SDL_EVENT_KEY_DOWN) return false;
                             if (tools::reserved_key(e.key.scancode)) {
                                 shared.say("THE WINDOW KEEPS THAT KEY");
                                 return false;
                             }
                             if (tools::key_hotkey_used(settings, e.key.scancode)) {
                                 shared.say("KEY USED BY A HOTKEY");
                                 return false;
                             }
                             settings.keys[player][a] = e.key.scancode;
                             changed();
                             return true;
                         });
                         return;
                     }
                     const SDL_JoystickID id = controls_device;
                     menu.capture("Press a button for " + action + " (Guide or Esc: cancel)",
                                  [&, player, a, id](const SDL_Event& e) {
                                      int code = 0;
                                      if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.which == id) {
                                          if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) return true; // (cancelled)
                                          code = tools::pad_button(static_cast<SDL_GamepadButton>(e.gbutton.button));
                                      } else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e.gaxis.which == id &&
                                                 (e.gaxis.value > 24000 || e.gaxis.value < -24000)) {
                                          code = tools::pad_axis(static_cast<SDL_GamepadAxis>(e.gaxis.axis), e.gaxis.value > 0);
                                      }
                                      if (code == 0) return false;
                                      if (code == settings.pad_menu_button) {
                                          shared.say("BUTTON OPENS THE MENU");
                                          return false;
                                      }
                                      if (tools::pad_hotkey_used(settings, code)) {
                                          shared.say("BUTTON USED BY A HOTKEY");
                                          return false;
                                      }
                                      settings.pad_buttons[player][a] = code;
                                      changed();
                                      return true;
                                  });
                 },
                 false,
                 [&, player, a] {
                     if (device_pad()) settings.pad_buttons[player][a] = 0;
                     else settings.keys[player][a] = 0;
                     changed();
                 }});
        }
        // The window's hotkeys, the same for every player (issue 44): the keyboard's keys, or with a pad chosen, the
        // buttons that do the same on any player's pad. The menu's key is always Esc (it can't be lost); a pad's menu
        // button (PR 48's) opens and closes it too, as Guide (or Back + Start) does.
        p.items.push_back(
                {"Menu",
                 "Opens and closes the menu. The keyboard's is always Esc. A pad: Guide, or Back + Start, always do; "
                 "set one more button here (any player's pad; not one that moves in the menu, nor an action's or a "
                 "hotkey's). Delete (pad: Y): none.",
                 [&] {
                     if (!device_pad()) return std::string("Esc");
                     return settings.pad_menu_button ? pad_input_name(settings.pad_menu_button, device_pad()) : std::string("None");
                 },
                 {},
                 [&] {
                     if (!device_pad()) {
                         shared.say("ESC ALWAYS OPENS THE MENU");
                         return;
                     }
                     const SDL_JoystickID id = controls_device;
                     menu.capture("Press a button for the menu (B or Esc: cancel)", [&, id](const SDL_Event& e) {
                         if (e.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.gbutton.which != id) return false;
                         const auto button = static_cast<SDL_GamepadButton>(e.gbutton.button);
                         if (button == SDL_GAMEPAD_BUTTON_EAST) return true;
                         const int code = tools::pad_button(button);
                         if (!tools::menu_button_allowed(settings, code)) { // (any player's action, a hotkey's too)
                             shared.say("BUTTON ALREADY USED");
                             return false;
                         }
                         settings.pad_menu_button = code;
                         menu_button_held_by = id; // wait for release before this press can toggle the menu
                         changed();
                         return true;
                     });
                 },
                 false,
                 [&] {
                     if (!device_pad()) return;
                     settings.pad_menu_button = 0;
                     menu_button_held_by = 0;
                     changed();
                 }});
        static constexpr std::array<const char*, tools::kHotkeys> kHotkeyHelp = {
            "Saves the game as it is (one cabinet, not in network play). Within 5 seconds of a load it goes back to the "
            "game before the load instead.",
            "Opens your saves, newest first: Enter loads one.",
            "A picture of the game as the window draws it, into the screenshots folder.",
            "Team voice in a network or arcade link game: held to talk (or pressed to turn the microphone on and off: "
            "Sound > Voice mode)."};
        for (std::size_t h = 0; h < tools::kHotkeys; ++h) {
            const std::string name = tools::kHotkeyNames[h];
            p.items.push_back(
                {name,
                 std::string(kHotkeyHelp[h]) +
                     " A key, or with a pad chosen above, a button (any player's pad); not an action's. Delete (pad: Y): none.",
                 [&, h] {
                     if (SDL_Gamepad* pad = device_pad()) return pad_input_name(settings.hotkey_pads[h], pad);
                     const int key = settings.hotkey_keys[h];
                     return key > 0 ? std::string(SDL_GetScancodeName(static_cast<SDL_Scancode>(key))) : std::string("None");
                 },
                 {},
                 [&, h, name] {
                     if (!device_pad()) {
                         menu.capture("Press a key for " + name + " (Esc: cancel)", [&, h](const SDL_Event& e) {
                             if (e.type != SDL_EVENT_KEY_DOWN) return false;
                             if (!tools::hotkey_key_allowed(settings, h, e.key.scancode)) {
                                 shared.say(tools::reserved_key(e.key.scancode) ? "THE WINDOW KEEPS THAT KEY" : "KEY ALREADY USED");
                                 return false;
                             }
                             settings.hotkey_keys[h] = e.key.scancode;
                             changed();
                             return true;
                         });
                         return;
                     }
                     const SDL_JoystickID id = controls_device;
                     menu.capture("Press a button for " + name + " (Guide or Esc: cancel)", [&, h, id](const SDL_Event& e) {
                         if (e.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.gbutton.which != id) return false;
                         if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) return true; // (cancelled)
                         const int code = tools::pad_button(static_cast<SDL_GamepadButton>(e.gbutton.button));
                         if (!tools::hotkey_pad_allowed(settings, h, code)) {
                             shared.say("BUTTON ALREADY USED");
                             return false;
                         }
                         settings.hotkey_pads[h] = code;
                         changed();
                         return true;
                     });
                 },
                 false,
                 [&, h] {
                     if (device_pad()) settings.hotkey_pads[h] = 0;
                     else settings.hotkey_keys[h] = 0;
                     changed();
                 }});
        }
        p.items.push_back({"Reset to defaults", "This device's buttons and hotkeys as they were.", {}, {}, [&, player] {
                               if (device_pad()) {
                                   settings.pad_buttons[player] = tools::Settings::defaults().pad_buttons[player];
                                   settings.pad_menu_button = 0;
                                   settings.hotkey_pads = tools::kDefaultHotkeyPads;
                                   menu_button_held_by = 0;
                               } else {
                                   settings.keys[player] = tools::Settings::defaults().keys[player];
                                   // (the hotkeys' own keys, unless the other player's keys have one)
                                   settings.hotkey_keys = {};
                                   for (std::size_t h = 0; h < tools::kHotkeys; ++h)
                                       if (tools::hotkey_key_allowed(settings, h, tools::kDefaultHotkeys[h]))
                                           settings.hotkey_keys[h] = tools::kDefaultHotkeys[h];
                               }
                               changed();
                               menu.refresh();
                           }});
        p.items.push_back(back_item());
        return p;
    };
    // The arcade's settings (tools::ArcadeSettings), edited in a copy of board
    // 0's EEPROM, read as the page opens (the game paused); a change goes to
    // every board's as the menu closes, and restarts the game, which reads
    // them as it starts.
    std::array<uint16_t, 64> arcade_words{};
    bool arcade_changed = false;
    auto arcade_page = [&] {
        // (a change not yet applied, the page opened again before the menu closed: kept, not read again from the
        // game: it was lost, the page showing the old value and the game restarting with it; issue #8)
        if (!arcade_changed) {
            std::lock_guard<std::mutex> guard(shared.lock);
            if (m3::Bus* b = shared.screens[0].bus)
                std::copy(b->eeprom().words().begin(), b->eeprom().words().end(), arcade_words.begin());
            else
                arcade_words.fill(0xFFFF);
        }
        const bool valid = tools::ArcadeSettings{arcade_words}.valid();
        ui::MenuPage p{"Arcade settings",
                       valid ? "A change restarts the game when the menu closes."
                             : "Not set up yet: the game sets them up as it first starts.",
                       {}};
        if (valid) {
            p.items.push_back({"Difficulty", "How hard the enemies fight (the test menu's GAME DIFFICULTY).",
                               [&] {
                                   const int d = tools::ArcadeSettings{arcade_words}.difficulty();
                                   return d >= 0 && d < 5 ? std::string(tools::ArcadeSettings::kDifficultyNames[static_cast<std::size_t>(d)])
                                                          : std::string("-");
                               },
                               [&](int d) {
                                   tools::ArcadeSettings s{arcade_words};
                                   const int now = s.difficulty();
                                   if (now < 0 || now > 4) return;
                                   s.set_difficulty(std::clamp(now + d, 0, 4));
                                   arcade_changed = true;
                               }});
            p.items.push_back({"Region",
                               "The arcade's country: Japan, U.S.A., Export (this ROM set's own) or Australia. The "
                               "game's own setting, which its test menu shows but doesn't let the operator change.",
                               [&] {
                                   const int c = tools::ArcadeSettings{arcade_words}.country();
                                   return c >= 1 && c <= 4 ? std::string(tools::ArcadeSettings::kCountryNames[static_cast<std::size_t>(c)])
                                                           : std::string("-");
                               },
                               [&](int d) {
                                   tools::ArcadeSettings s{arcade_words};
                                   const int now = s.country();
                                   if (now < 1 || now > 4) return;
                                   s.set_country(std::clamp(now + d, 1, 4));
                                   arcade_changed = true;
                               }});
            p.items.push_back({"Free play",
                               "Start and continue without coins: the arcade's own COIN/CREDIT SETTING #27. Off, "
                               "back to its default, a coin a credit.",
                               [&] { return on_off(tools::ArcadeSettings{arcade_words}.free_play()); },
                               [&](int) {
                                   tools::ArcadeSettings s{arcade_words};
                                   s.set_free_play(!s.free_play());
                                   arcade_changed = true;
                               }});
            p.items.back().toggle = true; // (a switch)
            p.items.push_back({"Demo sound", "Sound in the demo between games (the test menu's ADVERTISE SOUND).",
                               [&] { return on_off(tools::ArcadeSettings{arcade_words}.advertise_sound()); },
                               [&](int) {
                                   tools::ArcadeSettings s{arcade_words};
                                   s.set_advertise_sound(!s.advertise_sound());
                                   arcade_changed = true;
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        p.items.push_back(back_item());
        return p;
    };
    // The settings into every board's EEPROM (the boards off), from the copy.
    auto apply_arcade_settings = [&] {
        const tools::ArcadeSettings from{arcade_words};
        for (std::size_t b = 0; b < boards; ++b) {
            Screen& s = shared.screens[b];
            if (s.eeprom.size() != 64) continue;
            tools::ArcadeSettings to{std::span<uint16_t, 64>(s.eeprom.data(), 64)};
            if (!to.valid()) continue;
            to.set_difficulty(from.difficulty());
            to.set_advertise_sound(from.advertise_sound());
            if (from.country() >= 1 && from.country() <= 4) to.set_country(from.country());
            if (from.free_play() != to.free_play()) to.set_free_play(from.free_play());
        }
        if (!test_run) save_nvram(data_folder, shared, boards);
    };
    // The ROM set's location, changed from the menu: the system's dialog (its answer comes on another thread, taken
    // in the loop below: checked, kept in the settings, used from the next start).
    struct RomPick {
        std::mutex lock;
        std::optional<std::string> path; // (empty: cancelled)
        std::string status;
        std::optional<std::string> jit_folder; // (the JIT build: the translation's folder chosen; empty: cancelled)
        std::string jit_status;
    } rom_pick;
    auto rom_dialog = [&] {
        auto answer = +[](void* u, const char* const* files, int) {
            auto* pick = static_cast<RomPick*>(u);
            std::lock_guard guard(pick->lock);
            pick->path = files && files[0] ? std::string(files[0]) : std::string();
        };
        open_zip_dialog(answer, &rom_pick, window);
    };
    auto rom_page = [&] {
        ui::MenuPage p{"ROM set", "", {}};
        p.items.push_back({"In use", "", [&] {
                               if (!rom_pick.status.empty()) return rom_pick.status;
                               return path_utf8(utf8_path(rom_in_use).filename());
                           },
                           {}, {}, true});
        p.items.push_back({"Choose the zip file", "spikeofe.zip, as MAME and Supermodel have it. Used from the next start.", {},
                           {}, [&] { rom_dialog(); }});
#ifdef SPIKEOUT_JIT
        // The game translated from the set at the first start, kept in a folder: its size, the folder, and another
        // chosen (used from the next start, translated there again).
        p.items.push_back({"Translated game", "", [&] {
                               if (!rom_pick.jit_status.empty()) return rom_pick.jit_status;
                               if (jit_cache_in_use.empty()) return std::string("Not kept");
                               std::error_code ec;
                               std::uintmax_t bytes = 0;
                               for (const auto& f : std::filesystem::directory_iterator(jit_cache_in_use, ec))
                                   if (f.is_regular_file(ec)) bytes += f.file_size(ec);
                               return std::to_string((bytes + 500000) / 1000000) + " MB";
                           },
                           {}, {}, true});
        p.items.push_back({"Choose its folder",
                           "Where the game translated from the ROM set is kept (about 12 MB)" +
                               (jit_cache_in_use.empty() ? std::string()
                                                         : ", now " + short_path(jit_cache_in_use.parent_path())) +
                               ". Used from the next start, translated there again.",
                           {}, {}, [&] {
                               auto answer = +[](void* u, const char* const* files, int) {
                                   auto* pick = static_cast<RomPick*>(u);
                                   std::lock_guard guard(pick->lock);
                                   pick->jit_folder = files && files[0] ? std::string(files[0]) : std::string();
                               };
                               SDL_ShowOpenFolderDialog(answer, &rom_pick, window, nullptr, false);
                           }});
#endif
        p.items.push_back(back_item());
        return p;
    };
    // Report a problem (src/net/report.hpp, tools/player_report.hpp; the owner's design, 2026-11-09): a GitHub issue on
    // the project's repository, the player's words and the computer's details in it, the logs in its comments. Logged in
    // to GitHub from here: the player's own issue; else the lobby's bot opens it ("Reported by @name" if they gave
    // one). Or the old way: a zip, attached by hand. Sending and logging in run on threads of their own; the menu is
    // brought up to date when they say something (`changed`).
    struct ReportState {
        std::mutex lock;
        std::string words;              // what the player wrote
        std::string status;             // the last sent report ("Issue #12"; "" none yet)
        std::string failed;             // a send that failed: why (said at the bottom, once)
        std::string sent_url;           // the sent issue's page
        int sent_number = 0;            // its number
        net::report::Issue view;        // the sent issue as GitHub has it now (the game's page of it)
        std::atomic<bool> viewing{false}; // (its fetch under way)
        std::string login, token;       // logged in to GitHub
        std::string login_code, login_page, login_status; // the device flow, under way
        std::atomic<bool> busy{false}, logging_in{false}, changed{false};
    };
    auto report_state = std::make_shared<ReportState>();
    const std::string login_file = report_folder + "github-login.txt"; // (the login's GitHub name, then its token)
    if (std::FILE* f = tools::report::detail::open(login_file, "rb")) {
        auto trimmed = [](std::string s) {
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
            return s;
        };
        char line[512];
        if (std::fgets(line, sizeof line, f)) report_state->login = trimmed(line);
        if (std::fgets(line, sizeof line, f)) report_state->token = trimmed(line);
        std::fclose(f);
        if (report_state->token.empty()) report_state->login.clear();
    }
    auto report_about = [&] { // (what only the window knows: its own list of pads)
        std::string about = "Spikeout " + std::string(net::kVersion) + "\n";
        about += "pads in the game's list: " + std::to_string(gamepads.size()) + "\n";
        for (SDL_Gamepad* pad : gamepads) {
            const char* name = SDL_GetGamepadName(pad);
            about += "  " + std::string(name ? name : "?") + "\n";
        }
        return about;
    };
    // A report saved as a zip: said on a page of its own (no window of the system's: the same on every device), its
    // name and folder; the path can be copied, and on a computer the folder opened.
    auto saved_page = [&](const std::filesystem::path& zip) {
        ui::MenuPage p{"Report saved",
                       "Attach the zip to a bug report on the project's GitHub page (Issues > New issue), and say what "
                       "happened. Your last network game's recording, if any, is in it locked: only the project's owner can open it.",
                       {}};
        const std::string name = path_utf8(zip.filename()), folder = path_utf8(zip.parent_path());
        p.items.push_back({"File", "", [name] { return name; }, {}, {}, true});
        p.items.push_back({"In", "", [folder] { return short_path(tools::report::detail::utf8(folder)); }, {}, {}, true});
        p.items.push_back({"Copy its path", "The zip's whole path, to paste where you attach it.", {}, {}, [&, path = path_utf8(zip)] {
                               SDL_SetClipboardText(path.c_str());
                               shared.say("THE ZIP'S PATH COPIED", 4);
                           }});
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
        p.items.push_back({"Open its folder", "In the system's file manager.", {}, {}, [folder] {
                               std::string url = folder;
                               std::replace(url.begin(), url.end(), '\\', '/');
                               SDL_OpenURL(((url.starts_with('/') ? "file://" : "file:///") + url).c_str());
                           }});
#endif
        p.items.push_back(back_item());
        return p;
    };
    auto save_report_zip = [&] {
        std::string words;
        {
            std::lock_guard guard(report_state->lock);
            words = report_state->words;
        }
        const std::filesystem::path zip = tools::report::make_report(report_folder, report_about(), words);
        if (zip.empty()) {
            shared.say("CAN'T WRITE THE REPORT IN THE DATA FOLDER", 6);
            return;
        }
        std::printf("spikeout: report written: %s\n", path_utf8(zip).c_str());
        menu.push(saved_page(zip));
    };
    // GitHub's device flow, on a page: the address and the code; back to the report by itself once logged in.
    auto login_page = [&] {
        ui::MenuPage p{"Log in to GitHub",
                       "On your phone: scan the code below, or go to the address, then type the code and say yes. GitHub's "
                       "own page asks you: the game never sees your password, and may only open issues on this project's "
                       "page, as you.",
                       {}};
        {
            std::lock_guard guard(report_state->lock);
            p.qr = report_state->login_page; // (once GitHub has given it: the page made again, the main loop)
        }
        p.items.push_back({"Go to", "", [st = report_state] {
                               std::lock_guard guard(st->lock);
                               return st->login_page.empty() ? std::string("...") : st->login_page;
                           },
                           {}, {}, true});
        p.items.push_back({"Type the code", "", [st = report_state] {
                               std::lock_guard guard(st->lock);
                               return st->login_code.empty() ? std::string("...") : st->login_code;
                           },
                           {}, {}, true});
        p.items.push_back({"Open the page here", "Opens GitHub's page in your browser, the code copied (paste it there). Or: "
                           "the address above on your phone, and type the code.",
                           {}, {}, [st = report_state] {
                               std::lock_guard guard(st->lock);
                               if (st->login_page.empty()) return;
                               SDL_SetClipboardText(st->login_code.c_str());
                               SDL_OpenURL(st->login_page.c_str());
                           }});
        p.items.push_back({"", "", [st = report_state] {
                               std::lock_guard guard(st->lock);
                               return st->login_status;
                           },
                           {}, {}, true});
        p.items.push_back(back_item());
        if (!report_state->logging_in.exchange(true)) // (asked for a code, then GitHub asked until the player says yes)
            std::thread([st = report_state, login_file] {
                auto say = [&](const std::string& s) {
                    std::lock_guard guard(st->lock);
                    st->login_status = s;
                    st->changed = true;
                };
                say("Asking GitHub for a code...");
                const net::report::DeviceCode d = net::report::login_start();
                if (!d.error.empty()) {
                    say("Can't log in: " + d.error);
                    st->logging_in = false;
                    return;
                }
                {
                    std::lock_guard guard(st->lock);
                    st->login_code = d.user_code, st->login_page = d.verification_uri;
                }
                say("Waiting for you to say yes on GitHub's page...");
                int interval = std::max(d.interval, 5);
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(d.expires_in);
                while (std::chrono::steady_clock::now() < until) {
                    std::this_thread::sleep_for(std::chrono::seconds(interval));
                    const net::report::Poll poll = net::report::login_poll(d.device_code);
                    using State = net::report::Poll::State;
                    if (poll.state == State::pending) continue;
                    if (poll.state == State::slow_down) {
                        interval += 5;
                        continue;
                    }
                    if (poll.state != State::done) {
                        say(poll.state == State::denied ? "You said no on GitHub's page: not logged in."
                            : poll.state == State::expired ? "The code ran out: open this page again."
                                                           : "Can't log in: " + poll.error);
                        break;
                    }
                    std::string why;
                    const std::string name = net::report::login_name(poll.token, &why);
                    if (name.empty()) {
                        say("Can't log in: " + why);
                        break;
                    }
                    if (std::FILE* f = tools::report::detail::open(login_file, "wb")) {
                        std::fprintf(f, "%s\n%s\n", name.c_str(), poll.token.c_str());
                        std::fclose(f);
                    }
                    {
                        std::lock_guard guard(st->lock);
                        st->login = name, st->token = poll.token;
                        st->login_code.clear(), st->login_page.clear(), st->login_status.clear();
                    }
                    std::printf("spikeout: logged in to GitHub as %s\n", name.c_str());
                    st->changed = true;
                    break;
                }
                st->logging_in = false;
            }).detach();
        return p;
    };
    // The sent report as GitHub has it, on a page of the game's own (no browser): open or closed, its title, each
    // answer (who, its first words; selected: more of it below), fetched with the player's login when the page opens
    // and on Refresh. Named "Report #N": made again when the fetch comes (the main loop).
    auto fetch_view = [&] {
        if (report_state->viewing.exchange(true)) return;
        int number = 0;
        std::string token;
        {
            std::lock_guard guard(report_state->lock);
            number = report_state->sent_number, token = report_state->token;
        }
        std::thread([st = report_state, number, token] {
            net::report::Issue issue = net::report::fetch_issue(number, token);
            {
                std::lock_guard guard(st->lock);
                st->view = std::move(issue);
            }
            st->viewing = false;
            st->changed = true;
        }).detach();
    };
    std::function<ui::MenuPage()> view_page;
    view_page = [&] {
        net::report::Issue issue;
        int number = 0;
        {
            std::lock_guard guard(report_state->lock);
            issue = report_state->view, number = report_state->sent_number;
        }
        ui::MenuPage p{"Report #" + std::to_string(number), "The answers on the project's GitHub page. Select one: more of it below.", {}};
        const bool busy = report_state->viewing;
        if (!issue.ok) {
            p.items.push_back({"", "", [why = busy || issue.error.empty() ? std::string("Asking GitHub...") : "Can't read it: " + issue.error] {
                                   return why;
                               },
                               {}, {}, true});
        } else {
            p.items.push_back({"State", "", [s = issue.state == "closed" ? std::string("Closed") : std::string("Open")] { return s; }, {}, {}, true});
            // (a long title cut to the row's width, "..." at its end; whole characters, as UTF-8 has them)
            std::string title = issue.title;
            if (title.size() > 58) {
                std::size_t cut = 55;
                while (cut > 0 && (static_cast<unsigned char>(title[cut]) & 0xC0) == 0x80) --cut;
                title = title.substr(0, cut) + "...";
            }
            p.items.push_back({"", "", [title] { return title; }, {}, {}, true});
            if (issue.answers.empty()) p.items.push_back({"", "", [] { return std::string("No answers yet."); }, {}, {}, true});
            for (const net::report::Answer& a : issue.answers) {
                std::string flat = a.body; // (one line for its row; the help below: up to 700 characters)
                for (char& c : flat)
                    if (c == '\n' || c == '\r') c = ' ';
                const std::string first = flat.size() > 34 ? flat.substr(0, 31) + "..." : flat;
                p.items.push_back({"@" + a.author, flat.size() > 700 ? flat.substr(0, 697) + "..." : flat, [first] { return first; }, {}, [] {}});
            }
            if (issue.logs) p.items.push_back({"The game's logs", "", [n = issue.logs] { return std::to_string(n) + " comments"; }, {}, {}, true});
        }
        p.items.push_back({"Refresh", "Asks GitHub again.", {}, {}, [&] {
                               fetch_view();
                               menu.replace(view_page());
                           }});
        p.items.push_back(back_item());
        return p;
    };
    // Report a problem: what happened, detailed logging, then sent to GitHub (logged in) or saved as a zip. Built anew
    // as the login or a send changes it (report_changed, in the main loop).
    std::function<ui::MenuPage()> report_page;
    report_page = [&] {
        ui::MenuPage p{"Report a problem",
                       "Logged in to GitHub, the report becomes a public issue on the project's page (internet addresses, "
                       "your user name and game files left out). Or save it as a zip and attach it yourself.",
                       {}};
        std::string login, status, sent_url, words;
        {
            std::lock_guard guard(report_state->lock);
            login = report_state->login, status = report_state->status, sent_url = report_state->sent_url;
            words = report_state->words;
        }
        p.items.push_back({"What happened",
                           "What you did, what you expected and what happened. Enter: write it.",
                           [st = report_state] {
                               std::lock_guard guard(st->lock);
                               if (st->words.empty()) return std::string("(not written)");
                               std::string first = st->words.substr(0, st->words.find('\n'));
                               return first.size() > 28 ? first.substr(0, 25) + "..." : first;
                           },
                           {}, [&] {
                               ui::MenuPage t{"What happened", "Type it. Enter: done (Shift+Enter: a new line). Ctrl+V: paste. Esc: back.", {}};
                               t.text = std::make_shared<ui::TextInput>();
                               t.text->multiline = true;
                               t.text->max_bytes = 4000;
                               {
                                   std::lock_guard guard(report_state->lock);
                                   t.text->text = report_state->words;
                               }
                               t.text->done = [&](const std::string& typed) {
                                   {
                                       std::lock_guard guard(report_state->lock);
                                       report_state->words = typed;
                                   }
                                   menu.pop();
                                   menu.replace(report_page()); // (Send can be chosen now, or not)
                               };
                               menu.push(std::move(t));
                           }});
        p.items.push_back({"Detailed logging",
                           "The network and timing lines in the game's log too. Turn it on, start the game again, make the "
                           "problem happen, then report it.",
                           [&] { return on_off(settings.detailed_log); },
                           [&](int) {
                               settings.detailed_log = !settings.detailed_log;
                               changed();
                           }});
        p.items.back().toggle = true; // (a switch)
        if (net::report::available() && net::report::can_log_in()) {
            if (login.empty())
                p.items.push_back({"Log in to GitHub", "To send the report from here (a GitHub account, free).", {}, {},
                                   [&] { menu.push(login_page()); }});
            // (only logged in and with something written: else shown, not chosen, with what it needs first)
            const bool ready = !login.empty() && !words.empty();
            if (!ready) {
                const std::string why = login.empty() ? "log in first" : "as @" + login + ": write what happened first";
                p.items.push_back({"Send to GitHub", "", [why] { return why; }, {}, {}, true});
            } else {
                p.items.push_back({"Send to GitHub", "Opens the report as your issue on the project's page: you get the answers there.",
                                   [st = report_state] {
                                       std::lock_guard guard(st->lock);
                                       return st->busy ? std::string("Sending...") : "as @" + st->login;
                                   },
                                   {}, [&] {
                                       if (report_state->busy.exchange(true)) return;
                                       std::string said, token;
                                       {
                                           std::lock_guard guard(report_state->lock);
                                           said = report_state->words, token = report_state->token;
                                       }
                                       net::report::Report r =
                                           tools::report::github_report(report_folder, report_about(), said, net::kVersion);
                                       menu.refresh();
                                       std::thread([st = report_state, r = std::move(r), token] {
                                           const net::report::Sent s = net::report::send_as_user(r, token);
                                           {
                                               std::lock_guard guard(st->lock);
                                               if (s.ok) {
                                                   st->status = "Issue #" + std::to_string(s.number) + (s.error.empty() ? "" : " (" + s.error + ")");
                                                   st->sent_url = s.url, st->sent_number = s.number, st->view = {};
                                                   st->words.clear();
                                               } else {
                                                   st->failed = s.error; // (said at the bottom; nothing kept)
                                               }
                                           }
                                           std::printf("spikeout: report: %s%s\n", s.ok ? "sent as issue #" : "not sent: ",
                                                       s.ok ? std::to_string(s.number).c_str() : s.error.c_str());
                                           st->busy = false;
                                           st->changed = true;
                                       }).detach();
                                   }});
            }
        }
        p.items.push_back({"Save as a zip", "The same files, and a crash's full record, in one zip in the game's data folder.",
                           {}, {}, [&] { save_report_zip(); }});
        if (!sent_url.empty()) // (only once one was sent)
            p.items.push_back({"Last report", "Enter: it and its answers, as GitHub has them now.", [status] { return status; }, {},
                               [&] {
                                   fetch_view();
                                   menu.push(view_page());
                               }});
        if (!login.empty())
            p.items.push_back({"Log out of GitHub", "Forgets your GitHub login on this computer.", {}, {}, [&] {
                                   {
                                       std::lock_guard guard(report_state->lock);
                                       report_state->login.clear(), report_state->token.clear();
                                   }
                                   std::error_code ec;
                                   std::filesystem::remove(tools::report::detail::utf8(login_file), ec);
                                   menu.replace(report_page());
                               }});
        p.items.push_back(back_item());
        return p;
    };
    // The Saves page (F10, or Game > Saves): F9's saves, newest first, each with its picture, where in the game, when and
    // how long the game had run; Enter loads one (another version's asked first; a damaged one can't), Delete removes one
    // (asked first). Not in network play.
    auto confirm_page = [&](const std::string& title, const std::string& question, const std::string& yes, std::function<void()> act) {
        ui::MenuPage p{title, "", {}};
        p.items.push_back({question, "", {}, {}, {}, true});
        p.items.push_back({yes, "", {}, {}, std::move(act)});
        p.items.push_back({"Cancel", "", {}, {}, [&] { menu.pop(); }});
        return p;
    };
    // (a touch device with nothing else connected: the pages name no keys)
    auto fingers_only = [&, touch_menu] { return touch_menu && gamepads.empty() && !(kTouchDevice && SDL_HasKeyboard()); };
    std::function<ui::MenuPage()> saves_page;
    // Back to the list, made again, from the pages over it.
    auto to_saves = [&] {
        while (menu.depth() > 1 && menu.top_name() != "Saves") menu.pop();
        menu.replace(saves_page());
    };
    saves_page = [&, touch_menu] {
        const bool fingers = fingers_only();
        ui::MenuPage p{"Saves",
                       hotkey_text(tools::Hotkey::Save) + " saves the game as it is. Enter: load (" + hotkey_text(tools::Hotkey::Save) +
                           " within 5 seconds goes back). Delete: remove.",
                       {}};
        if (fingers) p.note = "Tap a save to load it or delete it.";
        if (netgame) {
            p.items.push_back({"Saves are for single-player games", "Not in network play.", {}, {}, {}, true});
            return p;
        }
        const auto saves = list_saves();
        if (touch_menu && can_save()) {
            p.items.push_back({"Save game", "Saves the game as it is and goes back to it.", {}, {}, [&] {
                                   pending_save = true;
                                   menu.close();
                               }});
        }
        if (saves.empty() && fingers) p.items.push_back({"No saves yet", "", {}, {}, {}, true});
        else if (saves.empty()) p.items.push_back({"No saves yet: " + hotkey_text(tools::Hotkey::Save) + " saves the game as it is", "", {}, {}, {}, true});
        for (const auto& [path, info] : saves) {
            // ("—": a save from before release 6, where unknown; outside play: the title, the demo, a player choosing)
            std::string label = info.stage ? playing_text(info.stage, info.area) : info.placed ? "Not in play (title or demo)" : "\xE2\x80\x94";
            if (info.difficulty >= 1 && info.difficulty <= 5) // (as the join list says a room's)
                label += std::string("  \xC2\xB7  ") + tools::ArcadeSettings::kDifficultyNames[info.difficulty - 1];
            // (when: the file's time, as this computer's clock says; how long: the game's frames from its start, as run)
            std::string when;
            {
                // (the file clock's time as the system clock's, by both clocks' now: Apple's library has no clock_cast)
                const auto sys = std::chrono::system_clock::now() + std::chrono::duration_cast<std::chrono::system_clock::duration>(
                                                                         info.when - std::filesystem::file_time_type::clock::now());
                const std::time_t t = std::chrono::system_clock::to_time_t(sys);
                char text[64] = {};
                if (const std::tm* tm = std::localtime(&t)) std::strftime(text, sizeof text, "%d %b %Y %H:%M", tm);
                when = text;
            }
            const uint64_t secs = static_cast<uint64_t>(static_cast<double>(info.frame) / 57.52);
            char played[32];
            std::snprintf(played, sizeof played, "%llu:%02llu:%02llu", static_cast<unsigned long long>(secs / 3600),
                          static_cast<unsigned long long>(secs / 60 % 60), static_cast<unsigned long long>(secs % 60));
            const std::string what = info.damaged ? "DAMAGED" : info.other ? "OTHER VERSION" : "";
            const std::string which = "THE STATE FROM FRAME " + std::to_string(info.frame);
            ui::MenuItem it{label,
                            info.damaged ? std::string("This save is damaged: it can't be loaded. Delete (pad: Y) removes it.")
                            : info.other ? std::string("Made by another version of the game: it may not load as it was. Enter "
                                                       "asks first; Delete (pad: Y) removes it.")
                                         : "Enter loads it (the game as it is now is kept a few seconds: " +
                                               hotkey_text(tools::Hotkey::Save) +
                                               " goes back). Delete (pad: Y) removes it, after asking.",
                            what.empty() ? std::function<std::string()>() : [what] { return what; }, {}, {}, false, {}};
            const std::function<void()> load = [&, path, info, which] {
                if (info.damaged) return;
                auto go = [&, path, which] {
                    std::optional<uint64_t> frame;
                    bool other = false;
                    if (const std::string why = check_state(path, frame, other); !why.empty()) {
                        shared.say("CAN'T LOAD: " + why, 5);
                        mark_damaged(path); // (greyed out from now on)
                        to_saves();
                        return;
                    }
                    pending_load = path, pending_load_which = which;
                    menu.close();
                };
                if (info.other)
                    menu.push(confirm_page("Another version's save",
                                           "This save is from another version of the game: it may not load as it was.",
                                           "Load it anyway", go));
                else
                    go();
            };
            const std::function<void()> remove = [&, path] {
                menu.push(confirm_page("Delete the save", "Delete this save? It can't be brought back.", "Delete", [&, path] {
                    namespace fs = std::filesystem;
                    std::error_code ec;
                    fs::remove(tools::utf8_path(path), ec);
                    fs::remove(tools::utf8_path(path.substr(0, path.size() - 6) + ".png"), ec);
                    save_infos.erase(path);
                    {
                        std::lock_guard<std::mutex> guard(shared.lock);
                        if (shared.last_state == path) shared.last_state.clear();
                    }
                    std::printf("spikeout: deleted the save %s\n", path.c_str());
                    to_saves();
                }));
            };
            // (a tap has no Delete key beside it: it asks which. Enter and a pad's A load at once, as ever)
            it.activate = [&, touch_menu, load, remove, label, when, damaged = info.damaged] {
                if (!touch_menu || !menu.by_touch()) return load();
                ui::MenuPage c{when, "", {}};
                c.items.push_back({label, "", {}, {}, {}, true});
                if (damaged) c.items.push_back({"This save is damaged: it can't be loaded.", "", {}, {}, {}, true});
                else c.items.push_back({"Load", "Goes on from this save. The game as it is now is lost unless you save it first.", {}, {}, load});
                c.items.push_back({"Delete", "Removes this save, after asking.", {}, {}, remove});
                c.items.push_back(back_item());
                menu.push(std::move(c));
            };
            it.clear = remove;
            if (fingers)
                it.help = info.damaged ? "This save is damaged: it can't be loaded. Tap it to delete it."
                          : info.other ? "Made by another version of the game: it may not load as it was. Tap it to load it or delete it."
                                       : "Tap it to load it or delete it.";
            it.tall = true, it.dim = info.damaged, it.detail = when + (info.frame_known ? "  \xC2\xB7  played " + std::string(played) : "");
            if (std::error_code ec; std::filesystem::exists(tools::utf8_path(path.substr(0, path.size() - 6) + ".png"), ec))
                it.image = path.substr(0, path.size() - 6) + ".png";
            p.items.push_back(std::move(it));
        }
        return p;
    };
    // A newer version: installed from here (src/net/install.hpp). Its page is made again as the download goes on.
    auto update_page = [&] {
        using Stage = net::install::Download::Stage;
        const net::Release& r = *newer_version;
        ui::MenuPage p{"Update to " + r.version, "This is version " + std::string(net::kVersion) + ".", {}};
        const auto mb = [](uint64_t bytes) {
            char text[32];
            std::snprintf(text, sizeof text, "%.1f", static_cast<double>(bytes) / 1e6);
            return std::string(text);
        };
        const std::string kept = "Your settings, saves, rankings and the translated game are kept. A game in progress isn't: "
                                 "Save state (" + hotkey_text(tools::Hotkey::Save) + ") keeps your place first. The version before is kept too: Game > Go back.";
        std::string cant;
        if (!net::install::Download::available() || update_install_off) cant = "This build can't install updates itself.";
        else if (r.download.empty()) cant = "The release has no download for this computer.";
        else if (!install_place) cant = "The game can't find where its program is.";
        else if (const std::string why = net::install::cant_install(*install_place); !why.empty()) cant = "Can't install here: " + why + ".";
        if (!cant.empty()) {
            p.items.push_back({cant, "", {}, {}, {}, true});
        } else if (netgame) {
            p.items.push_back({"Install it after the network game", "Restarting would take you out of the room.", {}, {}, {}, true});
        } else {
            switch (update_download.stage()) {
            case Stage::idle:
                p.items.push_back({"Install now",
                                   "Downloads version " + r.version + " (" + mb(r.download_size) +
                                       " MB), checks it, then restarts the game as it. " + kept,
                                   {}, {}, [&] {
                                       update_download.start(*newer_version, install_place->work);
                                       menu.replace(update_page_made());
                                   }});
                break;
            case Stage::downloading: {
                ui::MenuItem it{"Downloading", "Enter stops it.", [&] {
                                    return mb(update_download.done()) + " of " + mb(update_download.total()) + " MB";
                                },
                                {}, [&] {
                                    update_download.cancel();
                                    menu.replace(update_page_made());
                                }};
                const uint64_t total = update_download.total();
                it.progress = total ? static_cast<int>(update_download.done() * 100 / total) : 0;
                p.items.push_back(std::move(it));
                break;
            }
            case Stage::checking: // (a row that can be selected, as the others: the selection stays on the first row)
                p.items.push_back({"Checking the download...", "Its size, its SHA-256, the project's signature, and that it starts.",
                                   {}, {}, [] {}});
                break;
            case Stage::ready:
                p.items.push_back({"Restart as version " + r.version,
                                   "Downloaded and checked. The game closes and starts again as version " + r.version + ". " + kept,
                                   {}, {}, [&] {
                                       update_exit = UpdateExit::restart;
                                       menu.close();
                                       running = false;
                                   }});
                break;
            case Stage::failed:
                p.items.push_back({"Try again", "It failed: " + update_download.error() + ".", {}, {}, [&] {
                                       update_download.start(*newer_version, install_place->work);
                                       menu.replace(update_page_made());
                                   }});
                p.items.push_back({"Failed: " + update_download.error(), "", {}, {}, {}, true});
                break;
            }
        }
        if (update_failed == r.version) // (this start came back from a failed try at this version: why, said here)
            p.items.push_back({"Tried at the last start: " + update_why, "", {}, {}, {}, true});
        p.items.push_back({"What's new", "Opens its page on GitHub: what changed, and the downloads.", {}, {},
                           [&] { SDL_OpenURL(newer_version->page.c_str()); }});
        p.items.push_back(back_item());
        return p;
    };
    update_page_made = update_page;
    auto game_page = [&] {
        ui::MenuPage p{"Game", "", {}};
        p.items.push_back({"Reset game", "Restarts the game, as switching the arcade off and on.", {}, {}, [&] {
                               menu.close();
                               reset_game();
                           }});
        p.items.push_back({"Arcade settings",
                           "The arcade's own settings: difficulty, region, free play and the demo's sound. A change restarts the "
                           "game when the menu closes.",
                           {}, {}, [&] { menu.push(arcade_page()); }});
        p.items.push_back({"Arcade test menu",
                           "Opens the arcade's own test menu: its settings, the network link, the tests. In it, "
                           "the service button (F1) moves and the test button (F2) chooses.",
                           {}, {}, [&] {
                               menu.close();
                               test_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                           }});
        p.items.push_back({"Service credit", "Adds a credit as the arcade's service button does.", {}, {}, [&] {
                               menu.close();
                               service_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                           }});
        p.items.push_back({"ROM set", "The game's ROM set, spikeofe.zip: which one is used.", {}, {},
                           [&] { menu.push(rom_page()); }});
        if (net::UpdateCheck::available()) {
            p.items.push_back({"Check for updates",
                               "At each start, asks GitHub whether a newer version is out, and says so in this menu, where "
                               "it can be installed. This is version " + std::string(net::kVersion) + ".",
                               [&] { return on_off(settings.check_updates); },
                               [&](int) {
                                   settings.check_updates = !settings.check_updates;
                                   changed();
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        // (the version an update replaced, kept beside the game until the next update: started again from here)
        if (install_place && !netgame && !update_install_off && net::install::can_go_back(*install_place))
            if (const auto last = net::install::read_state(*install_place); last && !last->from.empty())
                p.items.push_back({"Go back to version " + last->from,
                                   "The version before the last update, kept beside the game. The game closes and starts "
                                   "again as it; version " + std::string(net::kVersion) + " is deleted (the menu offers it again).",
                                   {}, {}, [&] {
                                       update_exit = UpdateExit::go_back;
                                       menu.close();
                                       running = false;
                                   }});
        p.items.push_back({"Report a problem",
                           "A bug report: what happened, the game's log and settings, this computer's details. Sent to the "
                           "project's GitHub page, or saved as a zip.",
                           {}, {}, [&] { menu.push(report_page()); }});
        // (where everything is kept, said in the game itself (the owner, 2026-11-12): the data folder, opened in the
        // system's file manager)
        p.items.push_back({"Game folder",
                           "Your settings, save states (saves), screenshots (screenshots), the logs, reports and the translated "
                           "game are kept in " + report_folder + ". Enter: open it.",
                           {}, {}, [&] {
                               std::string url = "file://";
                               if (!report_folder.empty() && report_folder[0] != '/') url += '/';
                               for (const char c : report_folder) {
                                   const auto u = static_cast<unsigned char>(c);
                                   if (std::isalnum(u) || std::strchr("/:._-~", c)) url += c;
                                   else if (c == '\\') url += '/';
                                   else {
                                       char hex[4];
                                       std::snprintf(hex, sizeof hex, "%%%02X", u);
                                       url += hex;
                                   }
                               }
                               if (!SDL_OpenURL(url.c_str())) std::printf("spikeout: can't open %s: %s\n", url.c_str(), SDL_GetError());
                           }});
        if (boards == 1) // (one cabinet's saves: F10 opens the same page)
            p.items.push_back({"Saves", fingers_only() ? std::string("Your save states: save the game, load or delete a save.") : "Your save states (" + hotkey_text(tools::Hotkey::Save) + " saves one, " + hotkey_text(tools::Hotkey::Load) + " opens this list): load or delete one.", {}, {},
                               [&] { menu.push(saves_page()); }});
        if (net::report::available()) { // (the same as Network play's: the question covers every problem since 2026-11-12)
            p.items.push_back({"Send reports", kSendReportsText, [&] { return on_off(settings.send_reports >= 1); },
                               [&](int) {
                                   settings.send_reports = settings.send_reports >= 1 ? 0 : 3;
                                   changed();
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        p.items.push_back(back_item());
        return p;
    };
    // Network play: a game offered or joined, as it gathers its players.
    std::function<ui::MenuPage()> make_root; // (the main menu: root_page, below)
    // (a room on this network whose beacons reach no one: said in the room, its host waiting for players who can't see it)
#ifdef SPIKEOUT_IOS
    const char* const kUnannounced = "Not visible: check Wi-Fi and Local Network in Settings";
#else
    const char* const kUnannounced = "Others can't see this room: check your network";
#endif
    std::function<ui::MenuPage()> lobby_page; // (made again from its own rows: a player removed)
    lobby_page = [&]() -> ui::MenuPage {
        ui::MenuPage p{"Network game", "", {}};
        p.items.push_back({"Status", "", [&] {
                               if (!netgame) return std::string("Left");
                               if (netgame->host && !netgame->internet && !netgame->running && netgame->session().unannounced())
                                   return std::string(kUnannounced);
                               return netgame->get_status();
                           },
                           {}, {}, true});
        if (netgame && netgame->spectator) { // (watching: who plays, whose screen this is, and stopping)
            for (std::size_t s = 0; s < net::kMaxSeats; ++s)
                p.items.push_back({"Seat " + std::to_string(s + 1), "Left / Right (a pad's shoulders) change whose screen you watch.",
                                   [&, s] {
                                       if (!netgame) return std::string();
                                       const auto seats = netgame->session().seats();
                                       using State = net::Session::SeatView::State;
                                       if (seats[s].state == State::none) return std::string("-");
                                       const std::string who = seats[s].name.empty() ? std::string("(free)") : seats[s].name;
                                       return who + (netgame->running && shared.spectating && shared.local == s ? "  (watching)" : "");
                                   },
                                   {}, {}, true});
            p.items.push_back({"Stop watching", "Leave the game you watch.", {}, {}, [&] {
                                   net_leave();
                                   menu.open(make_root());
                               }});
            return p;
        }
        if (netgame && netgame->internet)
            p.items.push_back({"Game code", "The others join with this code (Network play, Join on the internet).",
                               [&] {
                                   std::lock_guard guard(netgame->lock);
                                   return netgame->code.empty() ? std::string("...") : netgame->code;
                               },
                               {}, {}, true});
        // (the host, before the start: another player's seat can be chosen, to remove them from the room; the page made
        // again as players come and go: tools/spikeout.cpp's "Network game" refresh)
        const bool removing = netgame && netgame->host && !netgame->running;
        const auto seat_views = netgame ? netgame->session().seats() : std::array<net::Session::SeatView, net::kMaxSeats>{};
        for (std::size_t s = 0; s < net::kMaxSeats; ++s) {
            p.items.push_back({"Seat " + std::to_string(s + 1), "Seat 1 is the host's cabinet, the link's master.",
                               [&, s] {
                                   if (!netgame) return std::string();
                                   const auto players = netgame->session().players();
                                   if (s >= players.size()) return std::string("-");
                                   return players[s].empty() ? std::string("(free)") : players[s];
                               },
                               {}, {}, true});
            const auto& seat = seat_views[s];
            using State = net::Session::SeatView::State;
            if (!removing || seat.state != State::playing || !seat.player) continue;
            ui::MenuItem& it = p.items.back();
            it.info = false;
            it.help = "Enter / A or a click: remove " + seat.name + " from the room.";
            it.activate = [&, s, name = seat.name, player = seat.player] {
                ui::MenuPage confirm{"Remove player?",
                                     "Seat " + std::to_string(s + 1) + ", " + name +
                                         ", leaves the room and is told why; the seat is free for another player.",
                                     {}};
                confirm.items.push_back({"Cancel", "Keep " + name + " in the room.", {}, {}, [&] { menu.pop(); }});
                confirm.items.push_back({"Remove " + name, "Out of the room now.", {}, {}, [&, s, name, player] {
                                             const bool done = netgame && netgame->host && !netgame->running &&
                                                               netgame->session().remove(static_cast<uint8_t>(s), player);
                                             menu.pop();
                                             std::string who = name;
                                             for (char& c : who) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                                             shared.say(done ? who + " REMOVED FROM THE ROOM" : who + " ISN'T IN THE ROOM NOW", 4);
                                             if (netgame && menu.top_name() == "Network game") menu.replace(lobby_page());
                                         }});
                menu.push(std::move(confirm));
            };
        }
        const bool started = netgame && netgame->running;
        if (netgame && netgame->host && !started) // (once it has started, nothing to start)
            p.items.push_back({"Start game",
                               "Every cabinet from power-on, each player's from their own cabinet (the host's country). "
                               "Alone too: the empty cabinets stand in attract mode until players join the game in progress.",
                               {}, {}, [&] {
                                   if (!netgame || netgame->session().running()) return;
                                   std::size_t present = 0;
                                   for (const std::string& name : netgame->session().players()) present += name.empty() ? 0 : 1;
                                   if (netgame->session().ready_players() >= present) net_start(); // (each player's cabinet in)
                               }});
        // What leaving does here: a room not started (the host's closes it), or
        // a game (the others go on, this player's character standing idle).
        const bool host = netgame && netgame->host;
        p.items.push_back({started ? "Leave game" : host ? "Close room" : "Leave room",
                           started ? "Leave the game: the others go on, your character standing idle; your own cabinet "
                                     "comes back here."
                           : host  ? "Close the room: nobody can join it any more."
                                   : "Leave the room, before the game starts.",
                           {}, {}, [&] {
                               net_leave();
                               menu.open(make_root()); // (out of the room: the main menu as it is now)
                           }});
        return p;
    };
    // Into a room (hosted or joined): its page straight over the main menu, so
    // Back from it never comes to Network play's Host / Join (which would
    // start another room, closing this one).
    // The main menu made again (it shows "Your room" in a room only).
    auto to_room = [&] {
        menu.open(make_root());
        menu.push(lobby_page());
    };
    // Looking for games on the networks this computer is on (a broadcast; no
    // internet), from when the Network play page opens.
    auto look_nearby = [&] {
        if (discovery) return;
        discovery = std::make_unique<net::Discovery>();
        if (!discovery->open()) std::printf("spikeout: can't look for games: %s\n", discovery->error().c_str());
    };
    // A game's code: typed (or pasted, Ctrl+V), or picked from an on-screen
    // keyboard with a pad or the mouse (ui::CodeInput). The lobby's codes
    // leave out I, O, 0 and 1 (too like each other).
    // (`watch`: to watch it, a spectator)
    auto code_page = [&](bool watch) {
        ui::MenuPage p{watch ? "Watch by code" : "Join by code",
                       std::string("Type the code the host's lobby page shows (Ctrl+V pastes it), or pick its letters below. "
                                   "Backspace / Y: delete. Enter / Start: ") +
                           (watch ? "watch." : "join."),
                       {}};
        p.code = std::make_shared<ui::CodeInput>();
        p.code->alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        p.code->length = 6;
        if (watch) p.code->done_label = "WATCH";
        p.code->done = [&, watch](const std::string& code) {
            if (watch) net_watch_code(code);
            else net_join_code(code);
            to_room();
        };
        return p;
    };
    // A listed game chosen: join it (a cabinet free), or watch it (fewer than net::kMaxWatchers watching).
    auto game_choice = [&](const std::string& name, bool can_join, bool can_watch, std::function<void()> join,
                           std::function<void()> watch) {
        ui::MenuPage p{name, "", {}};
        if (can_join) p.items.push_back({"Join", "Play in this game: a free cabinet is yours.", {}, {}, [join] { join(); }});
        else p.items.push_back({"Join", "", [] { return std::string("Full"); }, {}, {}, true});
        if (can_watch)
            p.items.push_back({"Watch", "Watch the players, about 2 seconds behind them, any player's screen (Left / Right "
                                        "change it). Nobody waits for you.",
                               {}, {}, [watch] { watch(); }});
        else p.items.push_back({"Watch", "", [] { return std::to_string(net::kMaxWatchers) + " watching already"; }, {}, {}, true});
        p.items.push_back(back_item());
        menu.push(std::move(p));
    };
    // Every game there is to join, in one list (the owner's choice): this
    // network's first (found by its broadcasts, no internet), then the
    // internet lobby's listed ones (private ones: Join by code). A game in
    // both (the same session) is shown once, nearby.
    std::function<ui::MenuPage()> join_page = [&] {
        ui::MenuPage p{"Join a game", "Games on this network and on the internet.", {}};
        look_nearby();
        nearby_games = discovery->poll();
        const char* const kInProgress = "Join this game in progress: an empty cabinet is yours once you've caught up.";
        // (difficulty: the room's + 1, 0 not known: an older build's room)
        auto label = [](const std::string& name, int taken, int seats, const std::string& where, bool playing, int stage = 0, int area = 0,
                        int difficulty = 0) {
            const std::string level = difficulty >= 1 && difficulty <= 5 ? std::string(", ") + tools::ArcadeSettings::kDifficultyNames[difficulty - 1] : "";
            return name + "  (" + std::to_string(taken) + "/" + std::to_string(seats) + ", " + where + level +
                   (playing ? ", " + playing_text(stage, area) + ")" : ", waiting to start)"); // (not started: the owner, 2026-12-15)
        };
        for (const net::GameInfo& g : nearby_games) {
            const std::string text = label(g.name, g.taken, g.seats, "nearby", g.started, g.stage, g.area, g.difficulty);
            if (g.build != build) {
                p.items.push_back({text, "Another version of the game, or another ROM set: players need the same ones to play together.", [] { return std::string(); }, {}, {}, true});
            } else {
                ui::MenuItem it{text, g.taken >= g.seats ? "Full: watch it." : g.started ? kInProgress : "Join or watch this game (on this network).",
                                {}, {}, [&, g] {
                                    game_choice(g.name, g.taken < g.seats, g.watchers < net::kMaxWatchers,
                                                [&, g] { net_join_nearby(g), to_room(); },
                                                [&, g] { net_watch_nearby(g), to_room(); });
                                }};
                it.watchers = g.watchers; // (an eye and the count)
                p.items.push_back(std::move(it));
            }
        }
        std::string lobby_note;
        if (net::LobbyClient::available()) {
            if (!browser) {
                browser = std::make_unique<net::LobbyClient>();
                browser->connect(tools::hex64(build), player_name(settings), net::kLobbyUrl);
            }
            // A page of the lobby's list (it sends 50 at a time: waiting games
            // first, then those in progress, the newest first in each).
            // (made again while open, join_refreshing: the list as the lobby last sent it, asked for apart: the main loop)
            net::Json list = net::Json::object();
            list.set("t", "list"), list.set("from", internet_from);
            if (!join_refreshing) browser->send(list);
            if (auto answer = join_refreshing ? std::nullopt : browser->wait_for("games", 3000); answer && (*answer)["t"].as_string() == "games") {
                internet_games = (*answer)["games"].items();
                internet_total = static_cast<int>((*answer)["total"].as_number()); // (0 from an older lobby: no pages)
                internet_others = static_cast<int>((*answer)["others"].as_number(0));
            }
            if (browser->failed()) lobby_note = "No internet lobby: " + browser->error();
            for (const net::Json& g : internet_games) {
                const std::string name = g["name"].as_string();
                const std::string session = g["session"].as_string(); // (hex; none from an older lobby)
                if (!session.empty() && std::any_of(nearby_games.begin(), nearby_games.end(), [&](const net::GameInfo& n) {
                        return tools::hex64(n.session) == session;
                    }))
                    continue; // (shown nearby)
                const std::string code = g["code"].as_string();
                const bool playing = g["started"].as_bool();
                std::string country = g["country"].as_string(); // (the host's, as Cloudflare sees it: its flag)
                for (char& c : country) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const int taken = static_cast<int>(g["taken"].as_number()), seats = static_cast<int>(g["seats"].as_number());
                const int watchers = static_cast<int>(g["watchers"].as_number(0));
                ui::MenuItem it{label(name, taken, seats, "internet", playing, static_cast<int>(g["stage"].as_number(0)),
                                      static_cast<int>(g["area"].as_number(0)), static_cast<int>(g["difficulty"].as_number(0))),
                                std::string(taken >= seats ? "Full: watch it." : playing ? kInProgress : "Join or watch this game (through the internet).") +
                                    " The speed (~) is an estimate, from how far away its host is; the real one shows in the game.",
                                {}, {}, [&, code, name, taken, seats, watchers] {
                                    game_choice(name, taken < seats, watchers < static_cast<int>(net::kMaxWatchers),
                                                [&, code] { net_join_code(code), to_room(); },
                                                [&, code] { net_watch_code(code), to_room(); });
                                }};
                it.country = country;
                it.watchers = watchers;
                it.estimate_ms = static_cast<int>(g["ms"].as_number(-1)); // (-1: the lobby doesn't know where one of you is)
                p.items.push_back(std::move(it));
            }
        }
        if (p.items.empty()) p.items.push_back({"No games found yet", "", {}, {}, {}, true});
        if (internet_others > 0) {
            // Games the lobby has on other versions: not listed, but said, so a player whose friends updated knows why.
            std::string help = "Their players have another version of the game (this is " + std::string(net::kVersion) +
                               "): players need the same one to play together.";
            if (newer_version) help += " Version " + newer_version->version + " is out: Enter to install it.";
            p.items.push_back({std::to_string(internet_others) + (internet_others == 1 ? " game" : " games") + " on another version",
                               help, {}, {}, [&] {
                                   if (newer_version) menu.push(update_page_made());
                               }});
        }
        if (!lobby_note.empty()) p.items.push_back({lobby_note, "", {}, {}, {}, true});
        constexpr int kPage = 50; // (the lobby's)
        if (internet_from + kPage < internet_total)
            p.items.push_back({"More games (" + std::to_string(internet_from + kPage + 1) + "-" +
                                   std::to_string(std::min(internet_from + 2 * kPage, internet_total)) + " of " +
                                   std::to_string(internet_total) + ")",
                               "The lobby's next games.", {}, {}, [&] {
                                   internet_from += kPage;
                                   menu.pop();
                                   menu.push(join_page());
                               }});
        if (internet_from > 0)
            p.items.push_back({"Earlier games", "The lobby's games before these.", {}, {}, [&] {
                                   internet_from = std::max(0, internet_from - kPage);
                                   menu.pop();
                                   menu.push(join_page());
                               }});
        if (net::LobbyClient::available()) {
            p.items.push_back({"Join by code", "A private internet game, or one you were told the code of.", {}, {},
                               [&] { menu.push(code_page(false)); }});
            p.items.push_back({"Watch by code", "Watch a private internet game, or one you were told the code of.", {}, {},
                               [&] { menu.push(code_page(true)); }});
        }
        p.items.push_back({"Refresh", "Look again (a game nearby shows within a second or two).", {}, {}, [&] {
                               menu.pop();
                               menu.push(join_page());
                           }});
        p.items.push_back(back_item());
        return p;
    };
    // Offering a game: how many cabinets, and where (this network, or the
    // internet lobby: in its list, or only by its code).
    auto host_page = [&] {
        ui::MenuPage p{"Host a game", "", {}};
        p.items.push_back({"Players", "How many cabinets your game has (one for each player).",
                           [&] { return std::to_string(net_seats); },
                           [&](int d) { net_seats = std::clamp(net_seats + d, 2, static_cast<int>(net::kMaxSeats)); }});
        if (net::LobbyClient::available())
            p.items.push_back({"Where",
                               "This network: computers on your network find it (no internet needed). Internet (listed): in "
                               "the lobby's list for anyone. Internet (private): only by its code.",
                               [&] {
                                   return std::string(net_where == 0 ? "This network" : net_where == 1 ? "Internet (listed)"
                                                                                                       : "Internet (private)");
                               },
                               [&](int d) { net_where = (net_where + d + 3) % 3; }});
        p.items.push_back({"Start hosting", "Offer the game; it starts when you choose (players can also join it later).", {}, {},
                           [&] {
                               net_listed = net_where != 2;
                               net_host(net_where != 0 && net::LobbyClient::available());
                               to_room();
                           }});
        p.items.push_back(back_item());
        return p;
    };
    // The name the others see: typed, or picked like a game's code (the
    // owner's choice: up to 10 of A-Z, 0-9, space, - _ .).
    auto name_page = [&] {
        ui::MenuPage p{"Player name",
                       "The name the other players see (up to 10: A-Z, 0-9, space, - _ .). Type it, or pick its letters "
                       "below. Backspace / Y: delete. Enter / Start: OK.",
                       {}};
        p.code = std::make_shared<ui::CodeInput>();
        p.code->alphabet = tools::kNameLetters;
        p.code->length = tools::kNameLength;
        p.code->min_length = 1;
        p.code->done_label = "OK";
        p.code->text = player_name(settings);
        p.code->done = [&](const std::string& name) {
            if (const std::string clean = tools::clean_name(name); !clean.empty()) {
                settings.player_name = clean;
                changed();
            }
            menu.pop();
        };
        return p;
    };
    // ---- Direct connect's pages (docs/direct-connect.md) ----
    // Out of the room: the game (if it had started) back to this computer's own, the room let go.
    auto direct_end = [&](const std::string& why) {
        if (!direct_room) return;
        if (direct_worker.joinable()) direct_worker.join(); // (going to the lobby: its answer first, some seconds at most)
        direct_busy = false;
        // (a room of ours: off this computer's own lists at once, as the others' (kClosed); the lobby's list here is from
        // before, asked for again)
        const bool ours = direct_room->view().my_seat == 0;
        if (ours && direct_lobby && !direct_lobby->code.empty()) {
            std::erase_if(direct_listed, [&](const net::Json& g) { return g["code"].as_string() == direct_lobby->code; });
            direct_closed_code = direct_lobby->code;
            direct_list_at = {};
        }
        direct_lobby.reset(); // (the room's listing goes with the lobby's connection)
        direct_room->leave();
        if (ours && direct_discovery) direct_discovery->closed(direct_room->session());
        if (direct_running)
            reset_game([&] {
                shared.direct = nullptr;
                boards = own_boards;
                shared.boards = boards;
                focus = 0;
                if (!test_run) save_nvram(data_folder, shared, 1); // (this computer's cabinet, as it played)
            });
        direct_running = false;
        direct_room.reset();
        if (!why.empty()) {
            std::string upper = why;
            for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            shared.say(upper, 8);
        }
        std::printf("spikeout: direct: out of the room%s%s\n", why.empty() ? "" : ": ", why.c_str());
    };
    std::function<ui::MenuPage()> direct_room_page;
    // An internet room: hosted (`code` empty: listed or private, direct_where) or joined by its code, through the lobby
    // on a thread of its own (some seconds); its room page meanwhile.
    auto direct_internet = [&](const std::string& code) {
        direct_room = std::make_unique<net::DirectRoom>(direct_build, [](const std::string& s) { std::printf("spikeout: %s\n", s.c_str()); });
        direct_lobby = std::make_unique<tools::DirectLobby>();
        {
            std::lock_guard guard(direct_failed_lock);
            direct_failed.clear();
        }
        direct_busy = true;
        const std::string name = player_name(settings);
        const auto seats = static_cast<uint8_t>(direct_seats);
        const bool listed = direct_where == 1;
        direct_worker = std::thread([&, name, seats, listed, code] {
            std::string why;
            const bool ok = code.empty()
                                ? tools::direct_lobby_host(*direct_lobby, *direct_room, direct_build, name, seats, listed, why)
                                : tools::direct_lobby_join(*direct_lobby, *direct_room, direct_build, name, code, why);
            if (!ok) {
                std::lock_guard guard(direct_failed_lock);
                direct_failed = why.empty() ? "can't reach the lobby" : why;
            }
            direct_busy = false;
        });
        menu.open(make_root());
        menu.push(direct_room_page());
    };
    // Leaving a game that has started ends it for everyone: asked first (the owner, 2026-11-17).
    auto direct_leave_page = [&] {
        ui::MenuPage p{"Leave the game?", "Leaving ends the game for everyone in the room: no cabinet can go on without its "
                                          "player's computer.",
                       {}};
        p.items.push_back({"Stay", "Back to the game.", {}, {}, [&] {
                               direct_close_asked = false;
                               menu.pop();
                           }});
        p.items.push_back({"Leave", "End the game for everyone and leave the room.", {}, {}, [&] {
                               direct_end("");
                               menu.open(make_root());
                               if (std::exchange(direct_close_asked, false)) { // (asked by closing the window: closed now)
                                   SDL_Event quit{};
                                   quit.type = SDL_EVENT_QUIT;
                                   SDL_PushEvent(&quit);
                               }
                           }});
        return p;
    };
    direct_room_page = [&] {
        ui::MenuPage p{"Arcade link room", "", {}};
        if (!direct_room) return p;
        const net::DirectRoom::View v = direct_room->view();
        const bool host = v.my_seat == 0;
        p.items.push_back({"Status", "", [&] {
                               if (!direct_room) return std::string("Left");
                               if (direct_busy) return std::string("Going to the lobby...");
                               const auto w = direct_room->view();
                               if (!w.ended.empty()) return w.ended;
                               if (w.my_seat == 0xFF) return std::string("Joining...");
                               if (w.started) return std::string("Playing");
                               if (!direct_lobby && direct_room->unannounced()) return std::string(kUnannounced);
                               std::string why;
                               if (w.my_seat == 0) return direct_room->can_start(&why) ? std::string("Everyone is ready") : why;
                               return std::string(w.seat[w.my_seat].ready ? "Ready: waiting for the host" : "Not ready");
                           },
                           {}, {}, true});
        if (direct_lobby && host)
            p.items.push_back({"Room code", "Your friends join with this code (Arcade link, Join by code).",
                               [&] {
                                   if (!direct_lobby || direct_busy) return std::string("...");
                                   return direct_lobby->code.empty() ? std::string("...") : direct_lobby->code;
                               },
                               {}, {}, true});
        // (each seat a row (the owner's choice, 2026-11-17: the list beside the ring): its link to this player as the
        // glossy bar (10 ms its whole length), coloured by its grade, the time, READY or WAITING; the selected row's
        // links lit in the ring beside, and said in words under the rows)
        auto upper = [](std::string s) {
            for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return s;
        };
        auto said = [](float ms) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%.1f ms", ms);
            return std::string(buf);
        };
        std::vector<int> seat_of_item(p.items.size(), -1);
        for (uint8_t s = 0; s < v.seats; ++s) {
            const auto& seat = v.seat[s];
            const bool me = s == v.my_seat;
            ui::MenuItem it{std::to_string(s + 1) + "P  " + (seat.present ? upper(seat.name) + (me ? " (YOU)" : "") : "(FREE)")};
            // (its words: this seat's links to every other one, the slowest named)
            std::string words, slowest;
            float worst = -1;
            for (uint8_t o = 0; o < v.seats; ++o)
                if (o != s && seat.present && v.seat[o].present) {
                    const auto& l = v.links[s][o];
                    const std::string who = o == v.my_seat ? std::string("you") : v.seat[o].name;
                    words += (words.empty() ? "" : ", ") + (l.direct && l.one_way_ms >= 0 ? said(l.one_way_ms) : std::string("not yet")) +
                             " to " + who;
                    if (l.one_way_ms > worst) worst = l.one_way_ms, slowest = who;
                }
            it.help = !seat.present ? "A free seat: waiting for a player."
                      : words.empty() ? std::string("Waiting for the others.")
                                      : (me ? std::string("Your links: ") : seat.name + ": ") + words + "." +
                                            (worst > tools::kFarOneWayMs    ? " The link to " + slowest + " is too far for the arcade's link."
                                             : worst > tools::kGoodOneWayMs ? " The link to " + slowest + " may slow the game now and then."
                                                                            : "");
            if (!me && seat.present && v.my_seat < v.seats) {
                const auto& l = v.links[v.my_seat][s];
                const tools::LinkGrade g = tools::grade(l);
                if (l.direct && l.one_way_ms >= 0) { // (the glossy bar, full for a short link: tools::link_bar)
                    it.progress = tools::link_bar(l);
                    it.progress_look = g == tools::LinkGrade::good ? 'g' : g == tools::LinkGrade::warn ? 0 : 'r';
                    const std::string t = g == tools::LinkGrade::too_far ? "TOO FAR" : said(l.one_way_ms);
                    it.value = [t] { return t; };
                } else {
                    it.value = [g] { return std::string(g == tools::LinkGrade::none ? "NO LINK" : "..."); };
                }
            }
            if (seat.present) it.badge = seat.ready ? "READY" : "WAITING", it.badge_look = seat.ready ? 'g' : 0;
            if (me && !v.started) { // (our own row is our Ready (the owner's choice): its pill says to press it)
                it.badge = seat.ready ? "READY" : "SET READY", it.badge_look = seat.ready ? 'g' : 'o';
                it.help = (seat.ready ? std::string("You're ready (Enter / A or a click: not ready). ")
                                      : std::string("Enter / A or a click: ready. The host starts the game once everyone is. ")) +
                          it.help;
                it.activate = [&] {
                    if (!direct_room) return;
                    const auto w = direct_room->view();
                    if (w.my_seat >= w.seats) return;
                    const bool now_ready = !w.seat[w.my_seat].ready;
                    const tools::LinkGrade g = tools::my_grade(w);
                    if (now_ready && (g == tools::LinkGrade::none || (g == tools::LinkGrade::too_far && !std::getenv("SPIKEOUT_TEST_ANY_DISTANCE")))) { // (tests: SPIKEOUT_TEST_ANY_DISTANCE=1, Ready however far)
                        shared.say(g == tools::LinkGrade::none ? "NOT CONNECTED DIRECTLY TO EVERYONE YET" : "A LINK IS TOO FAR FOR THE ARCADE'S LINK", 5);
                        return;
                    }
                    if (now_ready && g == tools::LinkGrade::warn) shared.say("A LINK MAY SLOW THE GAME NOW AND THEN", 5);
                    direct_room->set_ready(now_ready);
                    menu.replace(direct_room_page());
                };
            }
            if (host && !me && seat.present && !v.started) { // (the host, before the start: this player out of the room)
                it.help = "Enter / A or a click: remove " + seat.name + " from the room. " + it.help;
                it.activate = [&, s, name = seat.name, joined = seat.joined] {
                    ui::MenuPage confirm{"Remove player?",
                                         std::to_string(s + 1) + "P " + name +
                                             " leaves the room and is told why; the seat is free for another player.",
                                         {}};
                    confirm.items.push_back({"Cancel", "Keep " + name + " in the room.", {}, {}, [&] { menu.pop(); }});
                    confirm.items.push_back({"Remove " + name, "Out of the room now.", {}, {}, [&, s, name, joined] {
                                                 const bool done = direct_room && direct_room->remove(s, joined);
                                                 menu.pop();
                                                 std::string who = name;
                                                 for (char& c : who) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                                                 shared.say(done ? who + " REMOVED FROM THE ROOM" : who + " ISN'T IN THE ROOM NOW", 4);
                                                 if (direct_room && menu.top_name() == "Arcade link room") menu.replace(direct_room_page());
                                             }});
                    menu.push(std::move(confirm));
                };
            }
            p.items.push_back(std::move(it));
            seat_of_item.push_back(s);
        }
        // (beside them, the ring of every cabinet's link, four seats always (the owner's choice): those not in this room
        // grey, the selected row's seat's links lit with their times)
        const uint8_t my = v.my_seat < v.seats ? v.my_seat : 0;
        p.side = [&, seat_of_item, my](int selected) {
            if (!direct_room) return std::string();
            const int lit = selected >= 0 && static_cast<std::size_t>(selected) < seat_of_item.size() && seat_of_item[static_cast<std::size_t>(selected)] >= 0
                                ? seat_of_item[static_cast<std::size_t>(selected)]
                                : my;
            return direct_ring_rml(direct_room->view(), lit);
        };
        p.side_fx = [&, seat_of_item, my](int selected) {
            if (!direct_room) return std::string();
            const int lit = selected >= 0 && static_cast<std::size_t>(selected) < seat_of_item.size() && seat_of_item[static_cast<std::size_t>(selected)] >= 0
                                ? seat_of_item[static_cast<std::size_t>(selected)]
                                : my;
            return direct_ring_fx_rml(direct_room->view(), lit);
        };
        if (!v.started) {
            if (host) {
                std::string why;
                const bool can = direct_room->can_start(&why);
                // (the reason it can't start yet is the Status row's and the description's: on the button it ran past
                // its pill, "START · ALEX AND SAM CAN'T CONNECT DIRECTLY")
                ui::MenuItem start_button{"START",
                                          can ? "Every cabinet from power-on together."
                                              : "Not yet: " + why + ". Once everyone is ready, every cabinet starts from power-on together.",
                                          {}, {}, [&, upper] {
                                              std::string not_yet;
                                              if (!direct_room) return;
                                              if (!direct_room->start() && !direct_room->can_start(&not_yet)) shared.say(upper(not_yet), 5);
                                          }};
                start_button.button = true, start_button.dim = !can;
                p.items.push_back(std::move(start_button));
            } else { // (a joiner: where the host has Start, what the room is waiting for: a pill, not selectable)
                std::string waiting_for;
                for (uint8_t s = 0; s < v.seats; ++s)
                    if (!v.seat[s].present) waiting_for = "PLAYERS";
                if (waiting_for.empty())
                    for (uint8_t s = 0; s < v.seats; ++s)
                        if (!v.seat[s].ready) {
                            waiting_for = (s == v.my_seat ? std::string("YOU") : upper(v.seat[s].name)) + " TO BE READY";
                            break;
                        }
                if (waiting_for.empty()) waiting_for = upper(v.seat[0].name) + " TO START";
                ui::MenuItem waiting{"WAITING FOR " + waiting_for};
                waiting.button = true, waiting.dim = true, waiting.info = true;
                p.items.push_back(std::move(waiting));
            }
            p.items.push_back({host ? "Close room" : "Leave room", host ? "Close the room." : "Leave the room.", {}, {}, [&] {
                                   direct_end("");
                                   menu.open(make_root());
                               }});
        } else {
            p.items.push_back({"Leave game", "Leaving ends the game for everyone in the room.", {}, {},
                               [&] { menu.push(direct_leave_page()); }});
        }
        return p;
    };
    auto direct_host_page = [&] {
        ui::MenuPage p{"Host an arcade link room", "", {}};
        p.items.push_back({"Players", "How many cabinets (one for each player's computer).", [&] { return std::to_string(direct_seats); },
                           [&](int d) { direct_seats = std::clamp(direct_seats + d, 2, static_cast<int>(net::kDirectSeats)); }});
        if (net::LobbyClient::available())
            p.items.push_back({"Where",
                               arcade_link_only()
                                   ? "Internet (listed): in everyone's Arcade link list. Internet (private): only by its code. "
                                     "This network: no internet needed, but other iPads may not see the room."
                                   : "This network: computers on your network find it (no internet needed). Internet (listed): in "
                                     "the lobby's Arcade link list. Internet (private): only by its code.",
                               [&] {
                                   return std::string(direct_where == 0 ? "This network" : direct_where == 1 ? "Internet (listed)"
                                                                                                             : "Internet (private)");
                               },
                               [&](int d) { direct_where = (direct_where + d + 3) % 3; }});
        p.items.push_back({"Start hosting", "Open the room; the others find it in Arcade link.", {}, {}, [&] {
                               if (direct_where != 0 && net::LobbyClient::available()) return direct_internet("");
                               direct_room = std::make_unique<net::DirectRoom>(direct_build, [](const std::string& s) {
                                   std::printf("spikeout: %s\n", s.c_str());
                               });
                               if (!direct_room->host(player_name(settings), static_cast<uint8_t>(direct_seats))) {
                                   shared.say("CAN'T HOST: " + direct_room->error(), 5);
                                   direct_room.reset();
                                   return;
                               }
                               menu.open(make_root());
                               menu.push(direct_room_page());
                           }});
        p.items.push_back(back_item());
        return p;
    };
    // Join by code: typed or picked (ui::CodeInput, as network play's).
    auto direct_code_page = [&] {
        ui::MenuPage p{"Join by code",
                       "Type the code the host's room page shows (Ctrl+V pastes it), or pick its letters below. Backspace / Y: "
                       "delete. Enter / Start: join.",
                       {}};
        p.code = std::make_shared<ui::CodeInput>();
        p.code->alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        p.code->length = 6;
        p.code->done = [&](const std::string& code) { direct_internet(code); };
        return p;
    };
    auto direct_page = [&] {
        ui::MenuPage p{"Arcade link",
                       "The arcade's link: each computer runs only its own cabinet, the cabinets linked over the network as "
                       "the cable was. For friends very close: a LAN, or a few milliseconds apart. No joining after the "
                       "start; if the network can't keep up, the game slows down.",
                       {}};
        if (direct_room) {
            p.items.push_back({"Your room", "The room you're in.", {}, {}, [&] { menu.push(direct_room_page()); }});
            p.items.push_back(back_item());
            return p;
        }
        if (!direct_discovery) {
            direct_discovery = std::make_unique<net::DirectDiscovery>(direct_build);
            if (!direct_discovery->open()) std::printf("spikeout: can't look for arcade link rooms: %s\n", direct_discovery->error().c_str());
        }
        if (!direct_browser && net::LobbyClient::available()) { // (the lobby's listed rooms: asked while this page is open)
            direct_browser = std::make_unique<net::LobbyClient>();
            direct_browser->connect(tools::direct_hex(direct_build), player_name(settings), net::kLobbyUrl, "direct");
            direct_listed.clear(), direct_list_asked = false;
        }
        p.items.push_back({"Host a room", "Open a room for your friends, on this network or on the internet.", {}, {},
                           [&] { menu.push(direct_host_page()); }});
        if (net::LobbyClient::available())
            p.items.push_back({"Join by code", "A room on the internet, by the code its host gives you.", {}, {},
                               [&] { menu.push(direct_code_page()); }});
        const auto rooms = direct_discovery->poll();
        if (rooms.empty() && direct_listed.empty()) p.items.push_back({"No rooms open yet", "", {}, {}, {}, true});
        for (const net::Json& g : direct_listed) { // (the internet's listed rooms)
            const std::string code = g["code"].as_string();
            const int seats = static_cast<int>(g["seats"].as_number()), taken = static_cast<int>(g["taken"].as_number());
            const bool started = g["started"].as_bool();
            ui::MenuItem item{g["name"].as_string() + "'s room  " + std::to_string(taken) + "/" + std::to_string(seats) +
                                  (started ? "  PLAYING" : "  WAITING"),
                              started ? "This room's game has started." : "Join this room on the internet: its game hasn't started yet.", {}, {},
                              [&, code, started, taken, seats] {
                                  if (!started && taken < seats) direct_internet(code);
                              }};
            item.country = g["country"].as_string();
            item.estimate_ms = static_cast<int>(g["ms"].as_number(-1));
            p.items.push_back(std::move(item));
        }
        for (const net::DirectRoomInfo& r : rooms) {
            const std::string label = r.name + "'s room  " + std::to_string(r.taken) + "/" + std::to_string(r.seats) +
                                      (r.started ? "  PLAYING" : "  WAITING");
            p.items.push_back({label, r.started ? "This room's game has started." : "Join this room: its game hasn't started yet.", {}, {}, [&, r] {
                                   if (r.started || r.taken >= r.seats) return;
                                   direct_room = std::make_unique<net::DirectRoom>(direct_build, [](const std::string& s) {
                                       std::printf("spikeout: %s\n", s.c_str());
                                   });
                                   if (!direct_room->join(r.host, player_name(settings))) {
                                       shared.say("CAN'T JOIN: " + direct_room->error(), 5);
                                       direct_room.reset();
                                       return;
                                   }
                                   menu.open(make_root());
                                   menu.push(direct_room_page());
                               }});
        }
        p.items.push_back(back_item());
        return p;
    };
    auto network_page = [&] {
        ui::MenuPage p{"Network play",
                       arcade_link_only() ? "On iPad, play with others by Arcade link for now. Online play with every cabinet on "
                                            "each device can't hold full speed on iPads yet."
                                          : "Each player on their own computer: every computer runs every cabinet, only the "
                                            "controls go between them.",
                       {}};
        const bool online = !arcade_link_only();
        if (online) look_nearby(); // (so the games nearby are found by the time Join a game opens)
        if (online) p.items.push_back({"Join a game", "Games on this network and on the internet, or one by its code.", {}, {},
                           [&] {
                               if (netgame) return to_room(); // (in a room already: that one)
                               internet_from = 0; // (the lobby's first games)
                               menu.push(join_page());
                           }});
        if (online) p.items.push_back({"Host a game", "Offer a game on this network or on the internet.", {}, {}, [&] {
                               if (netgame) return to_room(); // (in a room already)
                               menu.push(host_page());
                           }});
        if (netgame || direct_room) p.items.clear(); // (in a room: no other until it's left)
        if (!netgame)
            p.items.insert(p.items.end(),
                           ui::MenuItem{"Arcade link",
                                        "The arcade's link, for friends very close (a LAN, or a few ms apart): each computer "
                                        "runs only its own cabinet.",
                                        {}, {}, [&] { menu.push(direct_page()); }});
        p.items.push_back({"Player name", "The name the other players see. Enter: change it.", [&] { return player_name(settings); },
                           {}, [&] { menu.push(name_page()); }});
        if (net::report::available()) {
            p.items.push_back({"Send reports", kSendReportsText, [&] { return on_off(settings.send_reports >= 1); },
                               [&](int) {
                                   settings.send_reports = settings.send_reports >= 1 ? 0 : 3;
                                   changed();
                               }});
            p.items.back().toggle = true; // (a switch)
        }
        // (no input delay, board mode or rollback to set: chosen by themselves, net_begin; the owner's choice)
        p.items.push_back(back_item());
        return p;
    };
    // Asked once, at the first start (the owner, 2026-11-12; before, the first time Network play opened, for network play's
    // only: those who said yes then are asked again, the question being wider; again since 2026-12-12, a game alone's speed): may the game send its network numbers
    // and the problems it notices (tools/problem_report.hpp, part 2)? Either answer closes the menu; "Send reports" in
    // Game and in Network play changes it.
    auto ask_reports_page = [&] {
        ui::MenuPage p{"Help improve the game?", kSendReportsText, {}};
        auto answer = [&](int yes) {
            settings.send_reports = yes;
            changed();
            std::printf("settings: reports: %s\n", yes ? "yes (sent by the game)" : "no");
            menu.close();
        };
        p.items.push_back({"Yes, send them", "Sent between games, never during a network game. You can change this in Game or Network play.", {},
                           {}, [answer] { answer(3); }});
        p.items.push_back({"No", "Nothing is sent. Problems are still saved here, for Report a problem.", {}, {}, [answer] { answer(0); }});
        return p;
    };
    auto root_page = [&] {
        ui::MenuPage p{"", "", {}};
        // In a room (the menu closed with Esc doesn't leave it): first, and
        // selected when the menu opens, so Enter goes back to it.
        if (netgame)
            p.items.push_back({"Your room",
                               "You're still in this network game's room: Enter goes back to it (to start the game, or leave).",
                               [&] {
                                   if (!netgame) return std::string();
                                   if (netgame->spectator)
                                       return netgame->running && shared.spectating ? "Watching " + std::to_string(shared.local + 1) + "P"
                                                                                    : std::string("Watching");
                                   std::size_t taken = 0;
                                   const auto players = netgame->session().players();
                                   for (const std::string& name : players) taken += name.empty() ? 0 : 1;
                                   const std::string count = std::to_string(taken) + "/" + std::to_string(players.size());
                                   if (netgame->running) {
                                       const auto seats = netgame->session().seats();
                                       for (std::size_t s = 0; s < seats.size(); ++s)
                                           if (seats[s].state == net::Session::SeatView::State::me)
                                               return "Playing as " + std::to_string(s + 1) + "P";
                                       return std::string("Playing");
                                   }
                                   return std::string(netgame->host ? "Hosting, " : "Joined, ") + count;
                               },
                               {}, [&] { menu.push(lobby_page()); }});
        p.items.push_back({"Resume", "Back to the game.", {}, {}, [&] { menu.close(); }});
        if (touch_menu && can_save()) // (a finger has no F9; the saves made are in Game > Saves)
            p.items.push_back({"Save game", "Saves the game as it is and goes back to it. Game > Saves loads it.", {}, {}, [&] {
                                   pending_save = true;
                                   menu.close();
                               }});
        if (newer_version)
            p.items.push_back({"Version " + newer_version->version + " is out",
                               "This is version " + std::string(net::kVersion) +
                                   ". Install it from here, or see what's new. Players need the same version to play together.",
                               [&] { // (how its download is going, on the right)
                                   using Stage = net::install::Download::Stage;
                                   const auto s = update_download.stage();
                                   if (s == Stage::downloading && update_download.total())
                                       return std::to_string(update_download.done() * 100 / update_download.total()) + "%";
                                   return std::string(s == Stage::checking ? "Checking" : s == Stage::ready ? "Ready"
                                                      : s == Stage::failed ? "Failed" : "");
                               },
                               {}, [&] { menu.push(update_page()); }});
        p.items.push_back({"Network play", netgame ? "The game you're in."
                                           : arcade_link_only() ? "Play with friends close by: Arcade link."
                                                                : "Play with others, on this network or the internet.", {},
                           {}, [&] {
                               menu.push(netgame ? lobby_page() : network_page());
                           }});
        p.items.push_back({"Display",
                           kWholeScreenOnly ? "The picture's shape, the widescreen HUD, the frame rate and the network status."
                                            : "Fullscreen, the picture's shape, the widescreen HUD, the frame rate and the network status.",
                           {}, {}, [&] { menu.push(display_page()); }});
        p.items.push_back({"Graphics", "How sharp the 3D is: render scale, antialiasing, quads, the 3D renderer, smooth motion.",
                           {}, {}, [&] { menu.push(graphics_page()); }});
        p.items.push_back({"Filters", "The arcade picture's look: CRT colours, the screen filter, the 2D's scaling and softness.",
                           {}, {}, [&] { menu.push(filters_page()); }});
        p.items.push_back({"Sound", "The volumes, and the speakers: stereo, or the cabinet's front and rear apart.", {}, {}, [&] { menu.push(sound_page()); }});
        p.items.push_back({"Controls", "Your keys or pad buttons.", {}, {}, [&] { menu.push(controls_page(0)); }});
        if (!(netgame && netgame->running)) // (not in a network game: the same for everyone)
            p.items.push_back({"Game", "Reset, the arcade's test menu, a service credit.", {}, {}, [&] { menu.push(game_page()); }});
        if (!kWholeScreenOnly)
            p.items.push_back({"Quit", "Saves the settings and closes the game.", {}, {}, [&] {
                                   menu.close();
                                   running = false;
                               }});
        return p;
    };
    make_root = root_page;
    bool menu_was_open = false;
    auto open_menu = [&] {
        if (menu_ready && !menu.is_open()) menu.open(root_page());
    };
#endif

    // Tests: SPIKEOUT_MENU_KEYS=esc,down,enter,... presses these keys (esc,
    // up, down, left, right, enter, or SDL key names) a quarter of a second
    // apart, from the game's frame 300.
    std::vector<SDL_Scancode> test_keys;
    if (const char* keys = std::getenv("SPIKEOUT_MENU_KEYS")) {
        std::string list = keys;
        for (size_t at = 0; at <= list.size();) {
            const size_t comma = std::min(list.find(',', at), list.size());
            const std::string name = list.substr(at, comma - at);
            const SDL_Scancode sc = name == "esc" ? SDL_SCANCODE_ESCAPE
                                    : name == "enter" ? SDL_SCANCODE_RETURN
                                                      : SDL_GetScancodeFromName(name.c_str());
            if (sc != SDL_SCANCODE_UNKNOWN) test_keys.push_back(sc);
            at = comma + 1;
        }
        // (this window's own: a program it starts, another version by the in-game update, doesn't press them again)
#ifdef _WIN32
        _putenv_s("SPIKEOUT_MENU_KEYS", "");
#else
        unsetenv("SPIKEOUT_MENU_KEYS");
#endif
    }
    std::size_t test_key = 0;
    bool test_key_ready = false; // (frame 300 reached once)
    auto test_key_due = std::chrono::steady_clock::time_point{};

    uint64_t frames_seen = 0;
    uint64_t loops_run = 0;
    // Tests (SPIKEOUT_SMOOTH_LOG): a pass of the loop that takes over 100 ms, its steps' times printed
    std::vector<std::pair<const char*, std::chrono::steady_clock::time_point>> loop_laps;
    auto lap = [&](const char* step) {
        if (smooth_log) loop_laps.emplace_back(step, std::chrono::steady_clock::now());
    };
    name_this_thread(L"window");
    while (running) {
        loop_laps.clear();
        lap("start");
        if (++loops_run == 2) start_went_well(); // (the first picture shown: an update to this version went well)
#ifdef SPIKEOUT_GPU
        // (F12's picture, drawn again by the presenter at the last present: written on a thread of its own, the game not
        // waiting for a large PNG)
        if (!pending_shot.empty() && presenter) {
            std::vector<uint32_t> pixels;
            int pw = 0, ph = 0;
            if (presenter->take_capture(pixels, pw, ph)) {
                std::thread([path = std::move(pending_shot), pixels = std::move(pixels), pw, ph] {
                    if (tools::write_png(path, pixels, static_cast<uint32_t>(pw), static_cast<uint32_t>(ph)))
                        std::printf("screenshot: %s (%dx%d)\n", path.c_str(), pw, ph);
                    else
                        std::printf("screenshot: can't write %s\n", path.c_str());
                }).detach();
                pending_shot.clear();
            }
        }
        // (F9's small picture (the Saves page): asked of the presenter as the save was, kept until the save's file is
        // written, then beside it as NAME.png; a save that failed: none)
        if (thumb_wanted && pending_shot.empty() && presenter) {
            int pw = 0, ph = 0;
            if (presenter->take_capture(thumb_pixels, pw, ph)) thumb_wanted = false, thumb_w = pw, thumb_h = ph;
        }
        if (!thumb_pixels.empty() && shared.saves_done != thumb_saves_before) {
            std::string saved;
            {
                std::lock_guard<std::mutex> guard(shared.lock);
                saved = std::exchange(shared.just_saved, {});
            }
            if (!saved.empty() && saved.size() > 6) {
                const std::string png = saved.substr(0, saved.size() - 6) + ".png"; // (NAME.state: NAME.png)
                std::thread([png, pixels = std::move(thumb_pixels), w = thumb_w, h = thumb_h] {
                    if (!tools::write_png(png, pixels, static_cast<uint32_t>(w), static_cast<uint32_t>(h)))
                        std::printf("spikeout: the save's picture can't be written: %s\n", png.c_str());
                }).detach();
            }
            thumb_pixels.clear();
        }
#endif
        // Each frame shown as soon as it is finished (and, with the game
        // paused or stopped, the menu and events 50 times a second: longer
        // than a frame, 17.4 ms).
        // Smooth motion: a picture each refresh of the display instead, its
        // time held to (slept to 1 ms before with SDL's precise delay, then
        // waited for: Windows' plain sleep wakes on its 15.6 ms tick, which
        // held the pictures to 64 a second on a 99 Hz screen).
#ifdef SPIKEOUT_GPU
        const bool smoothing = settings.smooth_motion && on_gpu && shared.gpu_3d && real3d_gpu;
#else
        const bool smoothing = false;
#endif
        if (smoothing) {
            using clock = std::chrono::steady_clock;
            // (each picture's time a refresh after the last's; fallen behind
            // by more than a refresh: from now)
            const auto period =
                std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(smooth.period()));
            smooth.due += period;
            if (smooth.due + period < clock::now()) smooth.due = clock::now();
            const auto due = smooth.due;
            const auto rest = due - clock::now() - std::chrono::milliseconds(1);
            if (rest > clock::duration::zero())
                SDL_DelayPrecise(static_cast<Uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(rest).count()));
            lap("before the wait");
            while (clock::now() < due) std::this_thread::yield();
            lap("waited");
            std::lock_guard<std::mutex> guard(shared.lock);
            lap("the game's lock");
            frames_seen = shared.frames_done;
        } else {
            // The keys and pads read just before the game's next frame starts (Shared::next_due; a little before: the
            // read takes a moment, and one late is the last one's), so it runs with them fresh, as Supermodel reads
            // them before each frame. (The menu open: read below, as before.)
            static const bool late_read = std::getenv("SPIKEOUT_EARLY_INPUTS") == nullptr; // (tests: the old order, read after each frame)
            if (const int64_t due = shared.next_due.load(); late_read && due > 0 && !shared.paused) {
                const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch()).count();
                constexpr int64_t kReadLead = 1'500'000; // ns
                const int64_t wait = due - kReadLead - now;
                if (wait > 0 && wait < 25'000'000) {
                    SDL_DelayPrecise(static_cast<Uint64>(wait));
                    SDL_PumpEvents();
#ifdef SPIKEOUT_GPU
                    // (a touch screen's buttons too: a pad's state is the newest by itself, a finger's comes as events.
                    // They were left for after the frame, up to a frame late; the owner's iPad, 2026-12-13)
                    if (menu_ready && !menu.is_open() && !touch.editing()) {
                        const bool set = tools::TouchControls::shown(settings.touch_controls, !gamepads.empty());
                        if (set) {
                            SDL_Event f;
                            while (SDL_PeepEvents(&f, 1, SDL_GETEVENT, SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_CANCELED) > 0)
                                touch.handle(f, false);
                            touch_held = touch.held();
                        }
                    }
#endif
                    const auto at = std::chrono::steady_clock::now();
                    read_inputs(shared, focus, settings, player_pads(), at < test_until, at < service_until, touch_held);
                }
            }
            std::unique_lock<std::mutex> guard(shared.lock);
            shared.frame_done.wait_for(guard, std::chrono::milliseconds(20),
                                       [&] { return shared.frames_done != frames_seen; });
            frames_seen = shared.frames_done;
        }
#ifdef SPIKEOUT_GPU
        // Tests: SPIKEOUT_TEST_JOIN=CODE joins that internet room from the game's frame 300, as Join by code does (no
        // keys to go astray while other test players load the PC).
        if (static const char* test_join = std::getenv("SPIKEOUT_TEST_JOIN"); test_join && *test_join && !netgame) {
            static bool asked = false;
            if (!asked && shown_number[0] >= 300) {
                asked = true;
                net_join_code(test_join);
                to_room();
            }
        }
        // (SPIKEOUT_TEST_LOST_HOLD=SECONDS: Enter pressed that long after everyone was lost, held 2.5 s: the window's own
        // events, nothing sent to the system)
        if (static const char* test_hold = std::getenv("SPIKEOUT_TEST_LOST_HOLD"); test_hold && lost_stood) {
            static std::chrono::steady_clock::time_point since{};
            static int step = 0;
            const auto t = std::chrono::steady_clock::now();
            if (step == 0) since = t, step = 1;
            const double s = std::chrono::duration<double>(t - since).count() - std::atof(test_hold);
            if ((step == 1 && s >= 0) || (step == 2 && s >= 2.5)) {
                SDL_Event key{};
                key.type = step == 1 ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                key.key.windowID = SDL_GetWindowID(window), key.key.scancode = SDL_SCANCODE_RETURN, key.key.key = SDLK_RETURN, key.key.down = step == 1;
                SDL_PushEvent(&key);
                ++step;
            }
        }
        // (SPIKEOUT_TEST_WATCH=CODE: the same, watching it, as Watch by code does)
        if (static const char* test_watch = std::getenv("SPIKEOUT_TEST_WATCH"); test_watch && *test_watch && !netgame) {
            static bool asked = false;
            if (!asked && shown_number[0] >= 300) {
                asked = true;
                net_watch_code(test_watch);
                to_room();
            }
        }
        // Tests: SPIKEOUT_TEST_TAPS=SECOND:X:Y,... taps the window there as a finger does (SDL's mouse made from it: moved
        // there, down, up 120 ms later), each at that second from the game's frame 300 (X and Y of the window, 0-1): the
        // menu's touches checked with no touch screen (nothing is sent to the system).
        if (static const char* test_taps = std::getenv("SPIKEOUT_TEST_TAPS"); test_taps && *test_taps && shown_number[0] >= 300) {
            static const auto from = std::chrono::steady_clock::now();
            static const char* at = test_taps;
            static bool down = false;
            float sec = 0, x = 0, y = 0;
            int used = 0;
            if (*at && std::sscanf(at, "%f:%f:%f%n", &sec, &x, &y, &used) == 3) {
                const float gone = std::chrono::duration<float>(std::chrono::steady_clock::now() - from).count();
                int ww = 0, wh = 0;
                SDL_GetWindowSize(window, &ww, &wh);
                auto mouse = [&](SDL_EventType type) {
                    SDL_Event m{};
                    m.type = type;
                    const float mx = x * static_cast<float>(ww), my = y * static_cast<float>(wh);
                    if (type == SDL_EVENT_MOUSE_MOTION) {
                        m.motion.windowID = SDL_GetWindowID(window), m.motion.which = SDL_TOUCH_MOUSEID, m.motion.x = mx, m.motion.y = my;
                    } else {
                        m.button.windowID = SDL_GetWindowID(window), m.button.which = SDL_TOUCH_MOUSEID;
                        m.button.button = SDL_BUTTON_LEFT, m.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN, m.button.clicks = 1;
                        m.button.x = mx, m.button.y = my;
                    }
                    SDL_PushEvent(&m);
                    // (and the finger itself, as a touch screen sends both: the touch controls take it, the menu closed)
                    if (type == SDL_EVENT_MOUSE_MOTION) return;
                    SDL_Event f{};
                    f.type = type == SDL_EVENT_MOUSE_BUTTON_DOWN ? SDL_EVENT_FINGER_DOWN : SDL_EVENT_FINGER_UP;
                    f.tfinger.windowID = SDL_GetWindowID(window), f.tfinger.fingerID = 50, f.tfinger.x = x, f.tfinger.y = y;
                    SDL_PushEvent(&f);
                };
                if (!down && gone >= sec) {
                    down = true;
                    mouse(SDL_EVENT_MOUSE_MOTION), mouse(SDL_EVENT_MOUSE_BUTTON_DOWN);
                } else if (down && gone >= sec + 0.12f) {
                    down = false;
                    mouse(SDL_EVENT_MOUSE_BUTTON_UP);
                    at += used;
                    if (*at == ',') ++at;
                    std::printf("test tap: %.2f,%.2f on %s\n", x, y, menu.is_open() ? menu.top_name().c_str() : "the game");
                    std::fflush(stdout);
                }
            }
        }
        // Tests: SPIKEOUT_TEST_FINGERS=X:Y[,X:Y...] puts fingers down there (the window's, 0-1) from frame 300 and leaves
        // them there: the touch controls held, as they look and as the game takes them.
        if (static const char* test_fingers = std::getenv("SPIKEOUT_TEST_FINGERS"); test_fingers && *test_fingers && shown_number[0] >= 300 &&
            (!std::getenv("SPIKEOUT_TEST_MONITOR") || external.window())) { // (with a monitor: once it's connected)
            static const auto from = std::chrono::steady_clock::now();
            static int step = 0;
            if (step < 2 && std::chrono::steady_clock::now() - from > std::chrono::seconds(1 + step)) {
                SDL_FingerID id = 100;
                float x = 0, y = 0;
                int used = 0;
                for (const char* at = test_fingers; std::sscanf(at, "%f:%f%n", &x, &y, &used) == 2; at += *at == ',') {
                    at += used;
                    SDL_Event f{};
                    f.type = step ? SDL_EVENT_FINGER_MOTION : SDL_EVENT_FINGER_DOWN;
                    f.tfinger.windowID = SDL_GetWindowID(window);
                    f.tfinger.fingerID = id++, f.tfinger.x = step ? x + 0.015f : x, f.tfinger.y = step ? y - 0.03f : y;
                    SDL_PushEvent(&f);
                }
                ++step;
            }
        }
        // Tests: SPIKEOUT_TEST_HOST=SEATS offers a private internet game of that many cabinets from frame 300 and starts
        // it alone at once (players join it in progress), its code printed ("spikeout: test room CODE"); SPIKEOUT_TEST_HOST_LAN=1 a LAN
        // game instead; SPIKEOUT_TEST_LEAVE_AT=FRAME leaves it at that frame (single play goes on).
        if (static const char* test_host = std::getenv("SPIKEOUT_TEST_HOST"); test_host && *test_host) {
            static int step = 0;
            if (step == 0 && !netgame && shown_number[0] >= 300) {
                step = 1;
                net_seats = std::clamp(std::atoi(test_host), 2, 4), net_listed = false;
                net_host(!std::getenv("SPIKEOUT_TEST_HOST_LAN"));
                to_room();
            } else if (step == 1 && netgame && netgame->ready && (!netgame->code.empty() || !netgame->internet)) {
                step = 2;
                std::printf("spikeout: test room %s\n", netgame->code.empty() ? "(LAN)" : netgame->code.c_str());
                std::fflush(stdout);
                if (!std::getenv("SPIKEOUT_TEST_HOST_HOLD")) net_start(); // (HOLD=1: the room waits, not started)
            } else if (static const char* leave_at = std::getenv("SPIKEOUT_TEST_LEAVE_AT"); // (and SPIKEOUT_TEST_LEAVE_AT=FRAME:
                       step == 2 && leave_at && netgame && netgame->running &&          // the room left at that frame)
                       shown_number[shared.local] >= std::strtoull(leave_at, nullptr, 0)) {
                step = 3;
                std::printf("spikeout: SPIKEOUT_TEST_LEAVE_AT: leaving the room at frame %llu\n",
                            static_cast<unsigned long long>(shown_number[shared.local]));
                std::fflush(stdout);
                net_leave();
            }
        }
        // Tests: SPIKEOUT_TEST_REMOVE=SECONDS: a host (Network play or arcade link) before the start removes seat 2's player
        // SECONDS after one is there, through the room's own pages: the seat's row, then the confirm page's Remove.
        if (static const char* test_remove = std::getenv("SPIKEOUT_TEST_REMOVE"); test_remove && *test_remove && menu_ready) {
            static int step = 0;
            const auto now = std::chrono::steady_clock::now();
            static auto due = now;
            const bool net_room = netgame && netgame->host && !netgame->running;
            const bool arcade_room = direct_room && direct_room->view().my_seat == 0 && !direct_room->view().started;
            const bool seated = net_room ? netgame->session().seats()[1].state == net::Session::SeatView::State::playing
                                         : arcade_room && direct_room->view().seat[1].present;
            if (step == 0 && seated) {
                step = 1, due = now + std::chrono::seconds(std::atoi(test_remove));
            } else if (step == 1 && now >= due && (net_room || arcade_room)) {
                step = 2, due = now + std::chrono::seconds(2);
                menu.open(make_root());
                menu.push(net_room ? lobby_page() : direct_room_page());
                const bool asked = menu.press(net_room ? "Seat 2" : "2P ");
                std::printf("spikeout: SPIKEOUT_TEST_REMOVE: seat 2's row %s, page %s\n", asked ? "pressed" : "NOT FOUND", menu.top_name().c_str());
                std::fflush(stdout);
            } else if (step == 2 && now >= due) {
                step = 3;
                const bool removed = menu.press("Remove ");
                std::printf("spikeout: SPIKEOUT_TEST_REMOVE: Remove %s, page %s\n", removed ? "pressed" : "NOT FOUND", menu.top_name().c_str());
                std::fflush(stdout);
            }
        }
#endif
        // Tests: SPIKEOUT_TEST_CRASH=FRAME, from the shown board's frame FRAME a C++ error no one catches, on a helper
        // thread (as the macOS "mutex lock failed"): the crash report and its issue text checked
        if (static const char* test_crash = std::getenv("SPIKEOUT_TEST_CRASH"); test_crash && *test_crash) {
            static bool thrown = false;
            if (!thrown && shown_number[0] >= std::strtoull(test_crash, nullptr, 0)) {
                thrown = true;
                std::printf("spikeout: SPIKEOUT_TEST_CRASH: a C++ error thrown on purpose\n");
                std::thread([] { throw std::system_error(EINVAL, std::generic_category(), "mutex lock failed (a test)"); }).detach();
            }
        }
        // (from the game's frame 300: the board shown, in a network game this player's; and then on, through a
        // network game starting: its frames begin again)
        if (test_key < test_keys.size() && (test_key_ready || shown_number[shared.netplay ? shared.local : 0] >= 300) && std::chrono::steady_clock::now() >= test_key_due) {
            test_key_ready = true;
            SDL_Event key{};
            key.type = SDL_EVENT_KEY_DOWN;
            key.key.scancode = test_keys[test_key++];
            key.key.key = SDL_GetKeyFromScancode(key.key.scancode, SDL_KMOD_NONE, false);
            key.key.down = true;
            SDL_PushEvent(&key);
            test_key_due = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        }
        lap("tests");
        bool display_events = false;
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
#ifdef SPIKEOUT_GPU
            if (e.type == SDL_EVENT_QUIT && direct_running && menu_ready) { // (a direct game: closing ends it for everyone:
                                                                            // asked first, as Leave game)
                if (!menu.is_open()) menu.open(make_root());
                if (menu.top_name() != "Leave the game?") menu.push(direct_leave_page());
                direct_close_asked = true;
                continue;
            }
#endif
            if (e.type == SDL_EVENT_QUIT) running = false;
#ifdef SPIKEOUT_GPU
            // (a monitor connected or unplugged: looked at once the events are done. Two windows: SDL says Quit only as the
            // last one closes)
            if (e.type == SDL_EVENT_DISPLAY_ADDED || e.type == SDL_EVENT_DISPLAY_REMOVED) display_events = true;
            if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && external.window() && e.window.windowID == SDL_GetWindowID(window)) {
                SDL_Event quit{};
                quit.type = SDL_EVENT_QUIT;
                SDL_PushEvent(&quit);
            }
            // (a touch screen's controls: their fingers theirs while the menu is closed; the menu takes touches as clicks)
            if (menu_ready && !menu.is_open()) {
                // (arranging them: every touch and click theirs, Escape (or a pad's Back) is Done)
                if (touch.editing()) {
                    if ((e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) ||
                        (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
                         (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START))) {
                        touch.finish();
                        continue;
                    }
                    if (touch.handle(e, false)) continue;
                }
                const bool set = tools::TouchControls::shown(settings.touch_controls, !gamepads.empty());
                if ((set || kTouchDevice || external.window()) && touch.handle(e, !set)) continue;
            }
            // (sent away: the system takes the fingers, nothing stays held)
            if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_WINDOW_FOCUS_LOST) touch.release_all();
            // (iOS has no Quit: the system may close the app while it's away, so settings changed with the menu still
            // open are kept now)
            if (e.type == SDL_EVENT_DID_ENTER_BACKGROUND && settings_changed && !test_run) {
                tools::save_settings(settings_path, settings);
                settings_changed = false;
            }
            // (and the numbers of the game played alone: kept now, and sent, as nobody plays meanwhile)
            if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND && !(netgame && netgame->running)) solo_report.flush(), send_reports();
#endif
            if (e.type == SDL_EVENT_JOYSTICK_ADDED) tools::pads::make_generic_layouts(); // (no layout: SDL then offers it as a gamepad)
            if (e.type == SDL_EVENT_GAMEPAD_ADDED) add_pad(e.gdevice.which);
            if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
#ifdef SPIKEOUT_GPU
                if (e.gdevice.which == menu_button_held_by) menu_button_held_by = 0;
#endif
                for (auto it = gamepads.begin(); it != gamepads.end(); ++it)
                    if (SDL_GetGamepadID(*it) == e.gdevice.which) {
                        SDL_CloseGamepad(*it);
                        gamepads.erase(it);
                        break;
                    }
            }
#ifdef SPIKEOUT_GPU
            if (e.type == SDL_EVENT_KEY_DOWN) hold_key = "ENTER";
            else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                hold_key = pad_input_name(SDL_GAMEPAD_BUTTON_SOUTH + 1, SDL_GetGamepadFromID(e.gbutton.which));
                for (char& c : hold_key) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            } else if (e.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN && !SDL_IsGamepad(e.jbutton.which)) hold_key = "ANY BUTTON";
            // (the Controls page open: what each controller sends, as it changes, in the log: the controller's own
            // buttons, hat and axes, and SDL's pad buttons and axes made from them. A report then shows where a direction
            // comes out turned round (issues 19 and 21: a stick's directions reversed). Nothing logged in play)
            if (menu_ready && menu.is_open() && menu.top_name() == "Controls") {
                static std::map<std::pair<uint32_t, int>, int> axis_was; // (each axis's side last logged: -1, 0, 1)
                auto side = [](int v) { return v < -kAxisPressed ? -1 : v > kAxisPressed ? 1 : 0; };
                auto axis = [&](const char* what, uint32_t id, int key, int a, int v) {
                    const int s = side(v);
                    int& was = axis_was[{id, key}];
                    if (s != was) std::printf("controls: %u %s %d %s (%d)\n", id, what, a, s < 0 ? "-" : s > 0 ? "+" : "back", v), was = s;
                };
                switch (e.type) {
                case SDL_EVENT_JOYSTICK_BUTTON_DOWN: std::printf("controls: %u raw button %d\n", e.jbutton.which, e.jbutton.button); break;
                case SDL_EVENT_JOYSTICK_HAT_MOTION:
                    std::printf("controls: %u raw hat %d: %s%s%s%s%s\n", e.jhat.which, e.jhat.hat, e.jhat.value & SDL_HAT_UP ? "up " : "",
                                e.jhat.value & SDL_HAT_DOWN ? "down " : "", e.jhat.value & SDL_HAT_LEFT ? "left " : "",
                                e.jhat.value & SDL_HAT_RIGHT ? "right " : "", e.jhat.value == SDL_HAT_CENTERED ? "centred" : "");
                    break;
                case SDL_EVENT_JOYSTICK_AXIS_MOTION: axis("raw axis", e.jaxis.which, e.jaxis.axis, e.jaxis.axis, e.jaxis.value); break;
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                    std::printf("controls: %u pad %s\n", e.gbutton.which,
                                SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(e.gbutton.button))
                                    ? SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(e.gbutton.button)) : "?");
                    break;
                case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
                    const char* name = SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(e.gaxis.axis));
                    axis(name ? name : "pad axis", e.gaxis.which, 100 + e.gaxis.axis, e.gaxis.axis, e.gaxis.value);
                    break;
                }
                default: break;
                }
            }
            if (menu_ready && settings.pad_menu_button &&
                (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
                tools::pad_button(static_cast<SDL_GamepadButton>(e.gbutton.button)) == settings.pad_menu_button) {
                const SDL_JoystickID id = e.gbutton.which;
                if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP && id == menu_button_held_by) {
                    menu_button_held_by = 0;
                    continue;
                }
                // (any player's pad; a pad no player has is left to the menu's usual handling)
                bool players = false;
                for (SDL_Gamepad* pad : player_pads())
                    if (pad && SDL_GetGamepadID(pad) == id) players = true;
                if (players) {
                    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP || menu_button_held_by == id) continue;
                    if (!menu.capturing()) {
                        menu_button_held_by = id;
                        if (menu.is_open()) menu.close();
                        else open_menu();
                        continue;
                    }
                }
            }
            // (the lost screen's button, held to go on without the others: only a press begun here counts, so a button
            // still down from the game does nothing until pressed again)
            if (lost_stood && menu_ready) {
                uint64_t by = 0;
                bool down = false;
                if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) {
                    const SDL_Scancode k = e.key.scancode;
                    if ((k == SDL_SCANCODE_RETURN || k == SDL_SCANCODE_KP_ENTER || k == SDL_SCANCODE_SPACE) && !e.key.repeat)
                        by = 0x100000000ull + k, down = e.type == SDL_EVENT_KEY_DOWN;
                } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
                    if (e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)
                        by = 0x200000000ull + (uint64_t{e.gbutton.which} << 8) + e.gbutton.button, down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
                } else if ((e.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN || e.type == SDL_EVENT_JOYSTICK_BUTTON_UP) && !SDL_IsGamepad(e.jbutton.which)) {
                    by = 0x300000000ull + (uint64_t{e.jbutton.which} << 8) + e.jbutton.button, down = e.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN;
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) {
                    by = 0x400000000ull;
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT && menu.lost_button_at(e.button.x, e.button.y)) {
                    by = 0x400000000ull, down = true;
                }
                if (by && down && !hold_source && !menu.is_open()) hold_source = by, hold_from = std::chrono::steady_clock::now();
                else if (by && !down && by == hold_source) hold_source = 0;
                if (menu.is_open()) hold_source = 0;
            }
            if (menu_ready && menu.handle_event(e)) continue;
            if (menu_ready && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                SDL_Gamepad* pad = SDL_GetGamepadFromID(e.gbutton.which);
                const bool both = pad && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK) &&
                                  SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START);
                if (e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE || e.gbutton.button == SDL_GAMEPAD_BUTTON_TOUCHPAD || both)
                    open_menu();
            }
#endif
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE && !e.key.repeat) {
#ifdef SPIKEOUT_GPU
                if (menu_ready) open_menu();
                else running = false;
#else
                running = false;
#endif
            }
#ifdef SPIKEOUT_GPU
            const bool menu_shown = menu.is_open();
#else
            const bool menu_shown = false;
#endif
            if (hotkey(e, tools::Hotkey::Talk) && settings.voice_toggle && !menu_shown) voice_toggled = !voice_toggled;
            if (hotkey(e, tools::Hotkey::Screenshot)) {
                const std::string path = shared.shots_dir + "spikeout-" + std::to_string(shown_number[shared.netplay ? shared.local : 0]) + ".png";
#ifdef SPIKEOUT_GPU
                // (the picture as the window draws it (the owner, 2026-11-12): at the render scale, in the picture's
                // shape, with its CRT colours and filter, no menu: the presenter draws the next one again for it
                // (Presenter::request_capture), written below on a thread of its own. Without the GPU: the arcade's
                // 496x384, as before)
                if (on_gpu) {
                    const int k = std::max(1, draw_scale / std::max(1, settings.antialiasing));
                    const int sides = shared.gpu_3d && real3d_gpu ? real3d_gpu->extend() : 0;
                    presenter->request_capture((shared.gpu_3d ? kWidth + 2 * sides : width) * k, (shared.gpu_3d ? kHeight : height) * k);
                    pending_shot = path;
                } else
#endif
                if (tools::write_png(path, shown, width, height)) std::printf("screenshot: %s\n", path.c_str());
            }
            // Save states (the owner's safeguards, 2026-11-04). F9 saves (a network game's every cabinet only with
            // --net-save-key: for gamerun, nothing a player can load); a few seconds after a load, F9 goes back to the
            // game as it was before it instead. F10 loads the last saved: pressed twice (the first says what it would
            // load), the file checked first (its build, then loaded into a spare board), the game as it is saved first.
            // Not in network play; the menu takes the keys while open.
            const auto now_key = std::chrono::steady_clock::now();
            if (hotkey(e, tools::Hotkey::Save)) {
                if (shared.netplay || shared.direct) {
                    if (shared.net_save_key) {
                        shared.net_save_request = true;
                        std::printf("spikeout: saving every cabinet at the end of a frame (spikeout-net-<frame>.state)\n");
                    } else {
                        shared.say("SAVE STATES ARE FOR SINGLE-PLAYER GAMES");
                    }
                } else if (boards == 1 && now_key < undo_until) {
                    undo_until = {};
                    reset_game([&] { shared.load_path = undo_state; });
                    shared.say("BACK TO THE GAME BEFORE THE LOAD");
                    std::printf("spikeout: back to the game before the load (%s)\n", undo_state.c_str());
                } else if (boards == 1) {
                    save_now();
                } else {
                    shared.say("SAVE STATES ARE FOR ONE CABINET");
                }
                std::fflush(stdout);
            }
#ifdef SPIKEOUT_GPU
            // (F10 with the menu: the Saves page, newest first, release 6; without it (no GPU menu): the last save,
            // pressed twice, below)
            if (hotkey(e, tools::Hotkey::Load) && boards == 1 && !shared.netplay && !shared.direct &&
                menu_ready) {
                if (!menu.is_open()) menu.open(saves_page());
                continue;
            }
#endif
            if (hotkey(e, tools::Hotkey::Load) && boards == 1 && !shared.netplay && !shared.direct) {
                std::string last;
                {
                    std::lock_guard<std::mutex> guard(shared.lock);
                    last = shared.last_state;
                }
                std::optional<uint64_t> frame; // (the file's, from its header)
                bool other = false;            // (from another version of the game: offered, said)
                const std::string why = last.empty() ? std::string() : check_state(last, frame, other);
                const std::string which = frame ? "THE STATE FROM FRAME " + std::to_string(*frame) : "THE LAST SAVE STATE";
                if (last.empty()) {
                    shared.say(hotkey_name(tools::Hotkey::Save).empty() ? std::string("NO SAVE STATE YET") : "NO SAVE STATE YET: " + hotkey_caps(tools::Hotkey::Save) + " SAVES ONE");
                } else if (!why.empty()) {
                    load_armed_until = {};
                    shared.say("CAN'T LOAD: " + why, 5);
                    std::printf("spikeout: can't load %s: %s\n", last.c_str(), why.c_str());
                } else if (now_key >= load_armed_until) { // (the first press: what it would do)
                    load_armed_until = now_key + std::chrono::seconds(3);
                    shared.say(other ? "THIS SAVE IS FROM ANOTHER VERSION: PRESS " + hotkey_caps(tools::Hotkey::Load) + " AGAIN TO TRY IT" : "PRESS " + hotkey_caps(tools::Hotkey::Load) + " AGAIN TO LOAD " + which);
                } else { // (the second: the game as it is kept first, then the load)
                    load_armed_until = {};
                    load_save(last, which);
                }
            }
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode >= SDL_SCANCODE_F5 && e.key.scancode <= SDL_SCANCODE_F8) {
                const auto board = static_cast<std::size_t>(e.key.scancode - SDL_SCANCODE_F5);
                if (board < boards) focus = board;
            }
            // A spectator: the cabinet watched, the next or the one before (Left / Right, a pad's shoulders; 1-4 for
            // that seat), each board taking it at its next frame.
            if (shared.spectating && boards > 1) {
                int step = 0;
                std::size_t to = shared.local;
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                    if (e.key.scancode == SDL_SCANCODE_LEFT) step = -1;
                    if (e.key.scancode == SDL_SCANCODE_RIGHT) step = 1;
                    if (e.key.scancode >= SDL_SCANCODE_1 && e.key.scancode <= SDL_SCANCODE_4 &&
                        static_cast<std::size_t>(e.key.scancode - SDL_SCANCODE_1) < boards)
                        to = static_cast<std::size_t>(e.key.scancode - SDL_SCANCODE_1);
                } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                    if (e.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) step = -1;
                    if (e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) step = 1;
                }
                if (step > 0) to = (shared.local + 1) % boards;
                if (step < 0) to = (shared.local + boards - 1) % boards;
                // (on one board, this device too slow for every board: only the cabinet it watches runs whole here; the
                // other made whole first from its player's backup, a second or so: Shared::switch_to; one at a time)
                if (to != shared.local && (shared.one_board_frame != ~0ull || shared.switch_to != ~std::size_t{0})) {
                    if (shared.switch_to == ~std::size_t{0}) {
                        shared.switch_to = to;
                        std::printf("spikeout: watching seat %zu asked for: on one board here, its board made whole first\n", to + 1);
                    }
                    to = shared.local;
                }
                if (to != shared.local) {
                    shared.local = to, focus = to;
                    shared.watched = to;
                    watch_banner_until = std::chrono::steady_clock::now() + std::chrono::seconds(5); // (the banner again)
                    std::printf("spikeout: watching seat %zu\n", to + 1);
                }
            }
#ifdef SPIKEOUT_GPU
            // Auto render scale and the window's picture shape: the window's size decides them.
            if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && (settings.render_scale == 0 || picture_shape() == 1))
                set_up_3d();
#endif
            // The window's size and place as the player leaves them, for the next start (kept in settings.ini at the
            // end: not written at every step of a drag). Maximised: only that, its size before kept to go back to.
            if (!test_run && (e.type == SDL_EVENT_WINDOW_RESIZED || e.type == SDL_EVENT_WINDOW_MOVED ||
                              e.type == SDL_EVENT_WINDOW_MAXIMIZED || e.type == SDL_EVENT_WINDOW_RESTORED)) {
                const SDL_WindowFlags f = SDL_GetWindowFlags(window);
                if (!(f & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN))) {
                    settings.window_maximized = (f & SDL_WINDOW_MAXIMIZED) != 0;
                    if (!settings.window_maximized) {
                        SDL_GetWindowSize(window, &settings.window_w, &settings.window_h);
                        SDL_GetWindowPosition(window, &settings.window_x, &settings.window_y);
                    }
                    window_moved = true;
                }
            }
        }
#ifdef SPIKEOUT_GPU
        // The game to a monitor connected to the iPad, and back as it's unplugged (or the setting changed): the game
        // itself goes on, only where it's drawn changes (the 3D made again for the new size and shape).
        if (on_gpu && menu_ready) {
            using Change = tools::ExternalScreen::Change;
            const Change change = external.look(window, settings.external_screen,
                                                shown_number[shared.netplay ? shared.local : 0], display_events);
            bool moved = false;
            if (change == Change::connected) {
                if (gpu_device->show_on(external.window())) {
                    int pw = 0, ph = 0;
                    SDL_GetWindowSizeInPixels(external.window(), &pw, &ph);
                    std::printf("spikeout: the game on the monitor (%d x %d), the controls here\n", pw, ph);
                    moved = true;
                } else {
                    std::printf("spikeout: the monitor can't be drawn to: %s\n", gpu_device->error().c_str());
                    external.refuse();
                }
            } else if (change == Change::gone) {
                gpu_device->show_on(nullptr); // (before its window goes)
                external.close();
                std::printf("spikeout: the game back on this screen\n");
                moved = true;
            }
            if (moved) {
                std::fflush(stdout);
                touch.release_all();
                menu.set_pad(external.window() != nullptr);
                set_up_3d();
                if (menu.is_open() && menu.top_name() == "Display") menu.replace(display_page_made()); // (its picture shape)
            }
        }
        lap("tests, keys, events");
        // The menu pauses the game (not a network game: the others play on);
        // closing it keeps the settings.
        {
            std::optional<std::string> picked;
            {
                std::lock_guard guard(rom_pick.lock);
                picked.swap(rom_pick.path);
            }
            if (picked && !picked->empty()) {
                std::filesystem::path p = utf8_path(*picked);
                const std::string why = rom_problem(p);
                if (why.empty()) {
                    settings.rom_path = path_utf8(p);
                    changed();
                    rom_pick.status = path_utf8(p.filename()) + ", from the next start";
                } else {
                    rom_pick.status = why;
                }
                std::printf("spikeout: ROM set chosen: %s (%s)\n", path_utf8(p).c_str(), why.empty() ? "good" : why.c_str());
                if (menu_ready && menu.is_open()) menu.refresh();
            }
#ifdef SPIKEOUT_JIT
            std::optional<std::string> folder;
            {
                std::lock_guard guard(rom_pick.lock);
                folder.swap(rom_pick.jit_folder);
            }
            if (folder && !folder->empty()) {
                settings.jit_cache = *folder;
                changed();
                rom_pick.jit_status = path_utf8(utf8_path(*folder).filename()) + ", from the next start";
                std::printf("spikeout: the translation's folder chosen: %s\n", folder->c_str());
                if (menu_ready && menu.is_open()) menu.refresh();
            }
#endif
        }
        // (arranging the touch buttons counts as the menu: the game paused, settings kept as the menu closes)
        const bool menu_open = menu_ready && (menu.is_open() || touch.editing());
        if (menu_open != menu_was_open) {
            {
                const std::size_t board = shared.netplay ? shared.local : 0;
                std::printf("spikeout: menu %s (board %zu at frame %llu)\n", menu_open ? "opened" : "closed", board + 1,
                            static_cast<unsigned long long>(shared.screens[board].frame_number));
                std::fflush(stdout);
            }
            shared.paused = menu_open;
            // (closing it always plays the sound again: a network game started from the menu was paused before it began)
            if (sound && !lost_stood && (!menu_open || !shared.netplay)) sound->pause(menu_open);
            // (the log: what the player changed in the menu, a line each; the arcade's own settings as they go in. A
            // report couldn't tell before, issue #8)
            static std::string settings_before;
            if (menu_open) settings_before = tools::settings_text(settings);
            else
                for (const std::string& c : tools::settings_changes(settings_before, tools::settings_text(settings)))
                    std::printf("settings: %s\n", c.c_str());
            if (!menu_open && arcade_changed) {
                const tools::ArcadeSettings a{arcade_words};
                const int d = a.difficulty(), c = a.country();
                std::printf("arcade settings: difficulty %s, region %s, free play %s, demo sound %s: into every board, the game "
                            "started again\n",
                            d >= 0 && d < 5 ? tools::ArcadeSettings::kDifficultyNames[static_cast<std::size_t>(d)] : "?",
                            c >= 1 && c <= 4 ? tools::ArcadeSettings::kCountryNames[static_cast<std::size_t>(c)] : "?",
                            a.free_play() ? "on" : "off", a.advertise_sound() ? "on" : "off");
            }
            if (!menu_open && settings_changed && !test_run) {
                tools::save_settings(settings_path, settings);
                settings_changed = false;
                // (each player's pad set by hand: its layout kept to send, once per new choice, if the player said yes;
                // sent with the reports at the next start or network game's end: pad_layout_json)
                if (settings.send_reports >= 1)
                    for (std::size_t p = 0; p < 2; ++p)
                        for (SDL_Gamepad* pad : gamepads)
                            if (tools::pads::guid_text(SDL_GetJoystickGUID(SDL_GetGamepadJoystick(pad))) == settings.pads[p])
                                if (const std::string json = pad_layout_json(pad, settings.pad_buttons[p]); !json.empty())
                                    tools::problems::keep_pad(report_folder, settings.pads[p], json);
            }
            if (!menu_open && arcade_changed) {
                arcade_changed = false;
                shared.paused = false;
                reset_game(apply_arcade_settings);
            }
            menu_was_open = menu_open;
        }
        if (pending_save && !menu_open && !shared.paused) { // (the Saves page's button: the same)
            pending_save = false;
            if (can_save()) save_now();
        }
        // (a save chosen on the Saves page: loaded now the menu has closed and the game runs again)
        if (!pending_load.empty() && !menu_open && !shared.paused) {
            load_save(std::exchange(pending_load, {}), pending_load_which);
        }
#endif
#ifdef SPIKEOUT_GPU
        // A touch screen's controls (tools/touch_controls.hpp): laid out in the screen's safe area, drawn under the
        // menu, closed with it open (the menu takes the touches then, as clicks); the menu's button opens it.
        if (menu_ready) {
            const bool set = tools::TouchControls::shown(settings.touch_controls, !gamepads.empty());
            const bool editing = touch.editing();
            // (the menu's button stays on a touch device: its only way in; all of them while they're arranged)
            const bool any = set || kTouchDevice || editing || external.window();
            if (touch.take_pause() && !menu.is_open() && !editing) open_menu();
            if (!any || menu.is_open()) touch.release_all();
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(window, &pw, &ph);
            SDL_Rect safe{0, 0, 0, 0};
            const float density = SDL_GetWindowPixelDensity(window);
            SDL_FRect safe_px{0, 0, static_cast<float>(pw), static_cast<float>(ph)};
            if (SDL_GetWindowSafeArea(window, &safe) && safe.w > 0 && safe.h > 0)
                safe_px = {static_cast<float>(safe.x) * density, static_cast<float>(safe.y) * density,
                           static_cast<float>(safe.w) * density, static_cast<float>(safe.h) * density};
            touch.set_save(touch_menu && settings.touch_save && can_save());
            touch.layout(static_cast<float>(pw), static_cast<float>(ph), safe_px, density);
            if (touch.take_save() && !menu.is_open() && !editing) save_now();
            touch.set_fixed_stick(settings.touch_stick_fixed);
            // (tests: SPIKEOUT_TEST_ARRANGE=1 starts arranging the touch buttons once the game shows its first picture,
            // then, with fingers made as SDL's (the iPad's path), drags Jump onto Beat and the stick up and right,
            // makes the buttons bigger twice and the stick smaller once, waits 6 s and presses Done)
            static int test_arrange = std::getenv("SPIKEOUT_TEST_ARRANGE") ? 0 : -1;
            if (test_arrange == 0 && shared.screens[0].frame_number > 0) test_arrange = 1, touch.start_editing();
            if (test_arrange > 0 && touch.editing() && pw > 0 && ph > 0) {
                static auto started = std::chrono::steady_clock::now();
                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
                const float fw = static_cast<float>(pw), fh = static_cast<float>(ph);
                auto find = [&](const char* label, int nth) {
                    for (const auto& d : touch.view(false))
                        if (d.label == label && nth-- == 0) return std::array<float, 2>{d.x / fw, d.y / fh};
                    return std::array<float, 2>{-1, -1};
                };
                auto finger = [&](SDL_EventType type, float x, float y) {
                    SDL_Event f{};
                    f.type = type;
                    f.tfinger.fingerID = 7, f.tfinger.x = x, f.tfinger.y = y;
                    SDL_PushEvent(&f);
                };
                auto drag = [&](std::array<float, 2> from, float dx, float dy) {
                    finger(SDL_EVENT_FINGER_DOWN, from[0], from[1]);
                    for (int k = 1; k <= 8; ++k) finger(SDL_EVENT_FINGER_MOTION, from[0] + dx * static_cast<float>(k) / 8, from[1] + dy * static_cast<float>(k) / 8);
                    finger(SDL_EVENT_FINGER_UP, from[0] + dx, from[1] + dy);
                };
                auto tap = [&](std::array<float, 2> at) { drag(at, 0, 0); };
                static const double steps[] = {1.0, 1.3, 1.6, 1.8, 2.0, 8.0};
                if (test_arrange <= 6 && t >= steps[test_arrange - 1]) {
                    switch (test_arrange) {
                    case 1: drag(find("JUMP", 0), -0.2f, -0.02f); break; // (onto Beat: the others pushed aside)
                    case 2: {
                        // (the stick: the faint knob at rest, the second disc of kind stick)
                        for (const auto& d : touch.view(false))
                            if (d.kind == tools::TouchControls::kStickBase) {
                                drag({d.x / fw, d.y / fh}, 0.12f, -0.2f);
                                break;
                            }
                        break;
                    }
                    case 3: tap(find("+", 0)); break;
                    case 4: tap(find("+", 0)); break;
                    case 5: tap(find("-", 1)); break;
                    case 6: tap(find("DONE", 0)); break;
                    }
                    ++test_arrange;
                }
            }
            touch_held = set && !menu.is_open() ? touch.held() : std::array<bool, tools::kActions>{};
            std::vector<ui::TouchDisc> discs;
            if (any && !menu.is_open())
                for (const auto& d : touch.view(!set && !editing))
                    discs.push_back({d.x, d.y, d.r, static_cast<ui::TouchDisc::Kind>(d.kind), d.label, d.down, d.font, d.mic});
            if (external.window()) menu.set_pad_controls(discs, !set && !editing); // (a controller: nearly dark)
            else menu.set_touch(discs);
            // (Done: the arrangement kept, back to the Controls page it came from)
            if (touch.take_done()) {
                settings.touch_layout = touch.places();
                settings.touch_button_size = touch.button_size();
                settings.touch_stick_size = touch.stick_size();
                changed();
                std::printf("touch: buttons arranged (%s, buttons %d%%, stick %d%%)\n",
                            settings.touch_layout.empty() ? "the usual places" : settings.touch_layout.c_str(),
                            settings.touch_button_size, settings.touch_stick_size);
                menu.open(root_page());
                menu.push(controls_page(0));
            }
        }
#endif
        const auto now = std::chrono::steady_clock::now();
        lap("menu");
        read_inputs(shared, focus, settings, player_pads(), now < test_until, now < service_until, touch_held);
        lap("inputs read");
        // Network play: the game, as it gathers its players, starts; the
        // lobby told of players joining; the menu's lobby page kept up to
        // date; the controls let go while the menu is open (the game goes on).
        static auto net_refreshed = now;
        // A report sent, or a GitHub login moving on (their threads): the menu's page up to date
        if (report_state->changed.exchange(false) && menu_ready && menu.is_open()) {
            bool logged_in = false;
            std::string failed;
            {
                std::lock_guard guard(report_state->lock);
                logged_in = !report_state->login.empty();
                failed = std::exchange(report_state->failed, {});
            }
            if (!failed.empty()) {
                std::string upper = "NOT SENT: " + failed;
                for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                shared.say(upper, 8);
            }
            if (menu.top_name() == "Log in to GitHub" && logged_in) menu.pop(); // (logged in: back to the report)
            else if (menu.top_name() == "Log in to GitHub") menu.replace(login_page()); // (the code come: its QR code)
            if (menu.top_name() == "Report a problem") menu.replace(report_page()); // (its items as they are now)
            else if (menu.top_name().rfind("Report #", 0) == 0) menu.replace(view_page()); // (GitHub's answer come)
            else menu.refresh();
        }
        // The update check answered: a newer version said once at the bottom (the menu's first items say it from now on).
        if (!update_told && update_check.done()) {
            update_told = true;
            newer_version = update_check.newer();
            if (newer_version) {
                std::printf("spikeout: version %s is out (%s)\n", newer_version->version.c_str(), newer_version->page.c_str());
                std::string upper = newer_version->version;
                for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                shared.say("VERSION " + upper + " IS OUT: SEE THE MENU (ESC)", 8);
            } else if (const std::string why = update_check.error(); !why.empty()) {
                std::printf("spikeout: the update check: %s\n", why.c_str());
            }
        }
        // The in-game update: this start's note (after an update, a failed one, or going back), said once.
        if (!update_noted) {
            update_noted = true;
            auto upper = [](std::string s) {
                for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                return s;
            };
            if (!updated_from.empty()) {
                std::printf("spikeout: updated from version %s\n", updated_from.c_str());
                shared.say("UPDATED TO VERSION " + upper(net::kVersion), 8);
            } else if (!update_failed.empty()) {
                std::printf("spikeout: the update to %s failed: %s\n", update_failed.c_str(), update_why.c_str());
                shared.say("UPDATE TO " + upper(update_failed) + " FAILED: STILL VERSION " + upper(net::kVersion), 10);
            } else if (!went_back_from.empty()) {
                std::printf("spikeout: went back from version %s\n", went_back_from.c_str());
                shared.say("BACK ON VERSION " + upper(net::kVersion), 8);
            }
        }
        // ... and its download going on: said when it's ready or failed, its page made again as it moves.
        if (const auto stage = update_download.stage(); stage != update_stage_seen || update_percent() != update_percent_seen) {
            using Stage = net::install::Download::Stage;
            if (stage != update_stage_seen && newer_version) {
                std::string v = newer_version->version;
                for (char& c : v) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                if (stage == Stage::ready) shared.say("VERSION " + v + " IS READY: RESTART AS IT IN THE MENU (ESC)", 8);
                if (stage == Stage::failed) shared.say("THE UPDATE TO " + v + " FAILED: SEE THE MENU (ESC)", 8);
            }
            update_stage_seen = stage, update_percent_seen = update_percent();
#ifdef SPIKEOUT_GPU
            if (menu_ready && menu.is_open()) {
                if (menu.top_name().rfind("Update to ", 0) == 0 && newer_version) menu.replace(update_page_made());
                else menu.refresh();
            }
#endif
        }
        // The host closed the room before the game started: out of it, and told.
        // A spectator's game ended (its host gone, no new one): out of it too.
        if (netgame && (!netgame->running || shared.spectating) && !netgame->host && netgame->session().room_closed()) {
            const bool watched = shared.spectating;
            const bool watch_waiting = !watched && netgame->spectator; // (let in, the game not here yet: issue #9)
            const bool removed = netgame->session().removed();
            net_leave(removed ? "the host removed us from the room" : "the host closed the room");
            net_notice = watched ? "THE GAME YOU WATCHED ENDED"
                         : watch_waiting ? "COULDN'T WATCH: THE HOST STOPPED ANSWERING"
                         : removed       ? "THE HOST REMOVED YOU FROM THE ROOM"
                                         : "THE HOST CLOSED THE ROOM";
            net_notice_until = now + std::chrono::seconds(6);
            std::printf("notice: %s\n", net_notice.c_str());
#ifdef SPIKEOUT_GPU
            if (menu_ready && menu.is_open()) menu.open(make_root());
#endif
        }
#ifdef SPIKEOUT_GPU
        // Direct connect: the room started (this computer's cabinet from power-on, on the room's link), ended (back to
        // this computer's own game, why said), a player's link data waited for over a second (said); its pages kept up
        // to date.
        // (tests: SPIKEOUT_TEST_DIRECT=host:N hosts a direct room of N, join joins the first on this network; ready at
        // once, the host starting 2 s after everyone is in, as gamerun --direct-host / --direct-join)
        static const std::string test_direct = std::getenv("SPIKEOUT_TEST_DIRECT") ? std::getenv("SPIKEOUT_TEST_DIRECT") : "";
        static bool test_direct_done = false;
        static auto test_direct_all_in = now;
        static bool test_direct_counting = false;
        if (!test_direct.empty() && !test_direct_done && menu_ready) {
            if (!direct_room && test_direct.rfind("host:", 0) == 0) {
                direct_seats = std::clamp(std::atoi(test_direct.c_str() + 5), 2, static_cast<int>(net::kDirectSeats));
                if (test_direct.find(":internet") != std::string::npos) { // (host:N:internet: by its code, the lobby's)
                    direct_where = 2;
                    direct_internet("");
                } else {
                    direct_room = std::make_unique<net::DirectRoom>(direct_build, [](const std::string& s) { std::printf("spikeout: %s\n", s.c_str()); });
                    if (!direct_room->host(player_name(settings), static_cast<uint8_t>(direct_seats))) direct_room.reset();
                }
            } else if (!direct_room && test_direct.rfind("code:", 0) == 0) { // (code:CODE: joined through the lobby)
                direct_internet(test_direct.substr(5));
            } else if (!direct_room && test_direct == "join") {
                if (!direct_discovery) {
                    direct_discovery = std::make_unique<net::DirectDiscovery>(direct_build);
                    direct_discovery->open();
                }
                for (const net::DirectRoomInfo& r : direct_discovery->poll())
                    if (!direct_room && !r.started && r.taken < r.seats) {
                        direct_room = std::make_unique<net::DirectRoom>(direct_build, [](const std::string& s) { std::printf("spikeout: %s\n", s.c_str()); });
                        if (!direct_room->join(r.host, player_name(settings))) direct_room.reset();
                    }
            }
            if (direct_room && !direct_busy) {
                static bool page_shown = false; // (SPIKEOUT_TEST_DIRECT_SHOW=1: the room's page open, for pictures of it)
                if (!page_shown && std::getenv("SPIKEOUT_TEST_DIRECT_SHOW") && direct_room->view().my_seat != 0xFF) {
                    page_shown = true;
                    menu.open(make_root());
                    menu.push(direct_room_page());
                }
                static bool code_said = false;
                if (direct_lobby && !direct_lobby->code.empty() && !code_said)
                    code_said = true, std::printf("spikeout: direct: the room's code: %s\n", direct_lobby->code.c_str()), std::fflush(stdout);
                direct_room->set_ready(true);
                if (direct_room->view().my_seat != 0) test_direct_done = direct_room->view().my_seat != 0xFF;
                else if (direct_room->can_start()) {
                    if (!test_direct_counting) test_direct_counting = true, test_direct_all_in = now;
                    static const int hold = std::getenv("SPIKEOUT_TEST_DIRECT_HOLD") ? std::atoi(std::getenv("SPIKEOUT_TEST_DIRECT_HOLD")) : 2;
                    if (now - test_direct_all_in > std::chrono::seconds(hold)) {
                        const auto v = direct_room->view();
                        for (uint8_t a = 0; a < v.seats; ++a)
                            for (uint8_t b = static_cast<uint8_t>(a + 1); b < v.seats; ++b)
                                std::printf("spikeout: direct: link %u-%u: %.2f ms one way, spread %.2f ms, %s\n", a + 1, b + 1,
                                            v.links[a][b].one_way_ms, v.links[a][b].spread_ms, tools::grade_text(tools::grade(v.links[a][b])));
                        direct_room->start(), test_direct_done = true;
                    }
                } else {
                    test_direct_counting = false;
                }
            }
        }
        if (direct_room) { // (an internet room: the lobby's part failed (said, out of the room), or the host's kept up)
            std::string failed;
            {
                std::lock_guard guard(direct_failed_lock);
                failed = std::exchange(direct_failed, {});
            }
            if (!failed.empty()) {
                direct_end(failed);
                if (menu_ready && menu.is_open()) menu.open(make_root());
            } else if (direct_lobby && !direct_busy && direct_room->view().my_seat == 0) {
                tools::direct_lobby_pump(*direct_lobby, *direct_room);
            }
        }
        if (direct_room) {
            const net::DirectRoom::View v = direct_room->view();
            if (!v.ended.empty()) {
                direct_end(v.ended);
                if (menu_ready && menu.is_open()) menu.open(make_root());
            } else if (v.started && !direct_running) {
                direct_running = true;
                std::printf("spikeout: direct: the game starts, seat %u of %u\n", v.my_seat + 1, v.seats);
                reset_game([&] {
                    shared.direct = direct_room.get();
                    shared.direct_seat = v.my_seat;
                    boards = 1;
                    shared.boards = 1;
                    focus = 0;
                });
                if (menu_ready && menu.is_open()) menu.close();
            } else if (direct_running) {
                static auto logged = now;
                if (now - logged > std::chrono::seconds(10)) { // (the log: how the link goes, for reports)
                    logged = now;
                    const auto c = direct_room->counters();
                    std::printf("spikeout: direct: %llu exchanged, %llu stalled over 1 ms, %.2f s waited (longest %.1f ms), "
                                "%llu resent\n",
                                static_cast<unsigned long long>(c.gathers), static_cast<unsigned long long>(c.stalled),
                                c.waited_s, c.longest_ms, static_cast<unsigned long long>(c.resent));
                }
                const auto [seat, ms] = direct_room->waiting();
                if (seat < v.seats && ms > 1000) {
                    std::string who = v.seat[seat].name;
                    for (char& c : who) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    shared.say("WAITING FOR " + who, 1);
                }
            }
        }
        // The rooms and games on this network, read all the time (a beacon counts as heard when it is read); one come or
        // gone: its list made again now, not at its next turn.
        static auto direct_refreshed = now;
        {
            auto changed_ids = [](const auto& list, std::vector<uint64_t>& ids) {
                std::vector<uint64_t> now_ids;
                for (const auto& g : list) now_ids.push_back(g.session);
                std::sort(now_ids.begin(), now_ids.end());
                return std::exchange(ids, now_ids) != now_ids;
            };
            static std::vector<uint64_t> direct_ids, nearby_ids;
            if (direct_discovery && changed_ids(direct_discovery->poll(), direct_ids)) direct_refreshed = {};
            if (discovery && changed_ids(discovery->poll(), nearby_ids)) join_refreshed = {};
        }
        // (the host's Network game page before the start: made again as players come and go, its seats' rows chosen to
        // remove them only while someone is there)
        if (menu_ready && menu.is_open() && menu.top_name() == "Network game" && netgame && netgame->host && !netgame->running) {
            static std::string seated;
            std::string now_seated;
            for (const auto& s : netgame->session().seats())
                now_seated += std::to_string(static_cast<int>(s.state)) + ":" + std::to_string(s.player) + ";";
            if (std::exchange(seated, now_seated) != now_seated) menu.replace(lobby_page());
        }
        if (menu_ready && menu.is_open() && now - direct_refreshed >= std::chrono::milliseconds(250)) {
            if (menu.top_name() == "Arcade link room") {
                direct_refreshed = now;
                menu.replace(direct_room_page()); // (its rows as they are now: the links' bars, READY, the ring; the selected row kept)
            } else if (menu.top_name() == "Arcade link" && now - direct_refreshed >= std::chrono::seconds(1)) {
                direct_refreshed = now;
                if (direct_browser && direct_browser->connected()) { // (the lobby's list: asked every 5 s, its answer taken)
                    if (auto answer = direct_browser->wait_for("games", 0); answer && (*answer)["t"].as_string() == "games") {
                        direct_listed = (*answer)["games"].items();
                        std::erase_if(direct_listed, [&](const net::Json& g) {
                            return !direct_closed_code.empty() && g["code"].as_string() == direct_closed_code;
                        });
                        direct_list_asked = false;
                    }
                    if (!direct_list_asked && now - direct_list_at > std::chrono::seconds(5)) {
                        direct_list_asked = true, direct_list_at = now;
                        net::Json m = net::Json::object();
                        m.set("t", "list");
                        direct_browser->send(m);
                    }
                }
                menu.replace(direct_page()); // (the rooms as they are now)
            }
        }
        // The Join list open: made again every 3 s (the nearby games as they are now; the internet's as the lobby last
        // sent them, asked again every 10 s without waiting: its answer taken on a later turn), the selected row kept.
        if (menu_ready && menu.is_open() && menu.top_name() == "Join a game" && now - join_refreshed >= std::chrono::seconds(3)) {
            join_refreshed = now;
            if (browser) {
                if (join_list_asked) {
                    if (auto answer = browser->wait_for("games", 0); answer && (*answer)["t"].as_string() == "games") {
                        internet_games = (*answer)["games"].items();
                        internet_total = static_cast<int>((*answer)["total"].as_number());
                        internet_others = static_cast<int>((*answer)["others"].as_number(0));
                        join_list_asked = false;
                    } else if (now - join_asked_at > std::chrono::seconds(30)) {
                        join_list_asked = false; // (no answer: asked again)
                    }
                } else if (now - join_asked_at >= std::chrono::seconds(10)) {
                    net::Json list = net::Json::object();
                    list.set("t", "list"), list.set("from", internet_from);
                    browser->send(list);
                    join_list_asked = true, join_asked_at = now;
                }
            }
            join_refreshing = true;
            menu.replace(join_page());
            join_refreshing = false;
        }
#endif
        // The hang watchdog in a game alone too (the owner, 2026-11-12: any freeze reported, not only network play's):
        // on while its frames run (not with the menu open: the game paused), from the first picture on. A network game's
        // own arming is net_begin's and net_leave's.
#ifdef SPIKEOUT_GPU
        // (reports: asked once, at the first picture: never asked, or said yes to a narrower question (1, 2); never in
        // a test run, whose menu keys are scripted)
        if (first_picture && !reports_asked) {
            reports_asked = true;
            if (settings.send_reports != 0 && settings.send_reports < 3 && net::report::available() && !test_run && menu_ready &&
                !menu.is_open()) {
                menu.open(root_page());
                menu.push(ask_reports_page());
            }
        }
#endif
        if (first_picture) {
            if (netgame && netgame->running) solo_armed = false, watchdog.set_alone(false);
            else if (const bool want = !shared.paused && !shared.quit && reported == 0; want != solo_armed) { // (a board stopped: no more frames)
                watchdog.set_alone(true);
                watchdog.arm(solo_armed = want);
            }
        }
        // Joining or watching, no answer from the host's machine (issue 18: a second room's watch waited for ever, its
        // log silent): how long, every 15 s; given up after kNoAnswer, said why.
        if (netgame && !netgame->host && !netgame->running && netgame->ready && !netgame->failed) {
            constexpr auto kNoAnswer = std::chrono::seconds(45);
            if (netgame->session().greeted()) {
                if (netgame->told_at != netgame->asked_at) netgame->set_status("The host let us in"); // ("no answer" was shown)
                netgame->asked_at = netgame->told_at = {};
            }
            else if (netgame->asked_at == std::chrono::steady_clock::time_point{}) netgame->asked_at = now, netgame->told_at = now;
            else if (now - netgame->asked_at >= kNoAnswer) {
                const net::Session::JoinTries tries = netgame->session().join_tries();
                std::printf("net: no answer from the host's computer in %lld s: given up (%s)\n",
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - netgame->asked_at).count()), tries.text.c_str());
                netgame->fail(std::string("No answer from the host's computer (") + (netgame->spectator ? "watching" : "joining") +
                              (tries.host_heard ? "): it's there, but your network and the host's block each other."
                                                : "): it has probably closed the game or lost its connection."));
            } else if (now - netgame->told_at >= std::chrono::seconds(15)) {
                netgame->told_at = now;
                const net::Session::JoinTries tries = netgame->session().join_tries();
                std::printf("net: still waiting for the host's answer after %lld s (%s)\n",
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(now - netgame->asked_at).count()), tries.text.c_str());
                netgame->set_status(tries.host_heard ? "The host is there, but hard to reach. Still trying..."
                                                     : "No answer from the host: it may have gone. Still trying...");
            }
        }
        // The host left the game in progress and this machine hosts the room
        // now (host migration): on the internet, the room listed again under
        // its code (the lobby still knows it), so the others can join it.
        // (a report's history: a sample a second; this PC put out of play, too slow for the room, and still out of it 30 s
        // on: a bundle each)
        if (static auto sampled = now; netgame && netgame->running && now - sampled >= std::chrono::seconds(1)) {
            sampled = now;
            const auto found = tools::history::History::get().sample(history_sample());
            const uint64_t at = shared.shown_frame.load();
            if (found.went_watching) problems.note("watching", "this PC couldn't keep up with the room: watching, its seat kept (" + tools::history::History::get().lately() + ")", at);
            if (found.stuck_watching) problems.note("watching-stuck", "still watching after 30 s, its seat not back (" + tools::history::History::get().lately(3) + ")", at);
        }
        // A game played alone: its speed, for the reports (tools/solo_report.hpp), a sample a second. (Paused, in a network
        // game or an arcade link room, fast forward: not counted.)
        if (static auto sampled = now; first_picture && (!test_run || report_test) && now - sampled >= std::chrono::seconds(1)) {
            sampled = now;
            if (static bool started = false; !started) {
                started = true;
                using tools::problems::json_text;
                std::random_device random;
                const std::string session = tools::hex64((static_cast<uint64_t>(random()) << 32) | random());
                std::string gpu = tools::report::gpu_line();
                if (const auto at = gpu.find("GPU "); at != std::string::npos) gpu = gpu.substr(at + 4, gpu.find('\n') - at - 4);
                solo_report.start("\"session\":" + json_text(session) + ",\"version\":" + json_text(net::kVersion) + ",\"os\":" +
                                      json_text(tools::report::os_name()) + ",\"cpu\":" + json_text(tools::report::cpu_name()) +
                                      ",\"gpu\":" + json_text(gpu) + ",\"boards\":" + std::to_string(boards),
                                  [] { return [w = std::make_shared<tools::PcWatch>()] { return w->sample(); }; },
                                  [folder = report_folder, session](const std::string& json) { tools::problems::keep_solo(folder, session, json); });
            }
            tools::solo::Sample s;
            s.frame = shared.shown_frame.load(), s.shown = shown_in_all, s.pictures = pictures_in_all;
            if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(game_window())))
                s.hz = static_cast<int>(mode->refresh_rate + 0.5f);
            s.playing = !netgame && !shared.direct && !shared.paused && !shared.fast && !shared.quit && reported == 0;
            s.allowed = settings.send_reports >= 3;
            s.scale = settings.render_scale;
#ifdef SPIKEOUT_GPU
            if (draw_scale > 0) s.scale = draw_scale / std::max(1, settings.antialiasing);
#endif
            int percent = -1;
            if (SDL_GetPowerInfo(nullptr, &percent) == SDL_POWERSTATE_ON_BATTERY) s.battery = percent;
            solo_report.sample(s, now);
        }
        // A network game running slow (the owner, 2026-11-13: a room that crawls saves nothing, yet that's what the slow-PC
        // work needs): each minute, the frames shown; under 90% of the arcade's pace, a "slow" problem bundle (its
        // timeline: time sync's decisions, each player's lateness), at most one a minute and ten a run (the saver's).
        {
            static auto slow_from = now;
            static uint64_t slow_frames_from = 0;
            // (counted afresh with each network game: its start zeroes net_frames, and a minute measured from the
            // game before's count said "slow" wrongly, issue 38: 43.1 for 57.3 after watching a game first)
            static auto slow_game = net_game_began;
            if (!(netgame && netgame->running) || shared.catching_up || going_back || slow_game != net_game_began) {
                slow_game = net_game_began;
                slow_from = now, slow_frames_from = shared.net_frames.load();
            } else if (now - slow_from >= std::chrono::seconds(60)) {
                const double secs = std::chrono::duration<double>(now - slow_from).count();
                const uint64_t frames = shared.net_frames.load() - slow_frames_from;
                const double rate = static_cast<double>(frames) / secs;
                if (rate < 0.9 * recomp::FrameTiming::kRefreshHz) {
                    char pace[160];
                    std::snprintf(pace, sizeof pace, "the game ran slow: %.1f frames a second over the last minute (the arcade's %.2f): ",
                                  rate, recomp::FrameTiming::kRefreshHz);
                    const std::string what = pace + tools::history::History::get().lately();
                    std::printf("problem: %s\n", what.c_str());
                    problems.note("slow", what, shared.shown_frame.load());
                }
                slow_from = now, slow_frames_from = shared.net_frames.load();
            }
        }
        // The input delay in play (Auto): each second, tools::DelayTuner::step (gamerun's the same), a frame at a time
        // (a raised delay leaves a frame held, a lowered one drops one: the session's stream takes either).
        static auto delay_checked = now;
        if (netgame && netgame->running && !shared.spectating && net_delay < 0 && now - delay_checked >= std::chrono::seconds(1)) {
            delay_checked = now;
            const int one_way = furthest_one_way(shared.local, shared.boards);
            const auto [catches, late] = shared.rollback ? shared.rollback->take_catches() : std::pair<uint64_t, uint64_t>{0, 0};
            const uint64_t have = shared.input_delay;
            // (the room timing plan's delay, once the authority has sent one: docs/room-timing.md)
            if (shared.catching_up) tools::net_frame::RoomPlanner::pause(*shared.netplay); // (nothing measured while catching up)
            const int64_t planned = shared.catching_up ? -1
                                                       : room_planner.step(*shared.netplay, shared.local, shared.boards,
                                                                           shared.rollback ? shared.rollback_frames : 0, late, have, "spikeout");
            // (no plan yet: the starting delay, the furthest player's half distance, 2 at most; the plan decides from there)
            const uint64_t want = planned >= 0 ? static_cast<uint64_t>(planned) : std::clamp<uint64_t>(tools::DelayTuner::base(one_way, shared.rollback != nullptr), have ? have - 1 : 0, have + 1); // (a frame at a time)
            if (want != have) {
                shared.input_delay = want;
                net::events::add(net::events::Kind::delay, 0xFF, 0xFF, want, shared.shown_frame.load()); // (the timeline)
                std::printf("spikeout: input delay %llu (the furthest player %d ms away one way, %llu of %llu catch-ups late)\n",
                            static_cast<unsigned long long>(want), one_way, static_cast<unsigned long long>(late),
                            static_cast<unsigned long long>(catches));
            }
        }
        // Every other player lost at once, none with a goodbye (net::Session::held, issue 52): the game stands still and
        // dims while the room is looked for over a lobby connection of its own (tools/room_return.hpp): back into it if
        // it's there, its host after it if it's gone; or on without them, the button held 2 s (the owner's choices,
        // 2026-12-19).
        // The room's own host, its last players gone the same way: asked too, its game going on meanwhile. Nobody else
        // hosts it: nothing is seen (a player's connection gone, not ours). No answer in 2 s, or another machine its
        // host since: the game stands still as above, and goes into that room as a player (the owner's choices,
        // 2026-12-20).
        const bool lost_now = netgame && netgame->running && netgame->session().lost_everyone();
        if (lost_now && !going_back) {
            lost_by = netgame->session().lost().value_or(net::Session::Lost{});
            lost_asked = now;
            if (lost_by.ours && netgame->ready) netgame->lobby->ping(); // (whether our listing's connection still works)
            way_back = std::make_shared<GoingBack>();
            {
                std::lock_guard guard(netgame->lock);
                way_back->asker.code = netgame->code;
            }
            way_back->asker.build = build, way_back->asker.session = netgame->session().session_id();
            way_back->asker.name = player_name(settings), way_back->asker.url = net::kLobbyUrl;
            way_back->asker.ours = lost_by.ours, way_back->asker.key = netgame->session().room_key(), way_back->asker.lost_at = now;
            tools::RoomReturn::Steps steps;
            if (lost_by.several) steps.ours_for = std::chrono::seconds(5); // (one of them hosts it now? not listed yet, maybe)
            steps.ask = [b = way_back](const tools::RoomReturn::Stop& stop) { return b->asker(stop); };
            steps.join = [b = way_back, build, cabinet = netgame->session().cabinet()](const tools::RoomReturn::Stop& stop,
                                                                                  const std::function<void(tools::RoomReturn::Now)>& tell) {
                b->room = std::make_unique<NetGame>(build); // (the old game untouched until this one can start)
                b->room->session().set_cabinet(cabinet.first, cabinet.second);
                const auto joined = tools::join_again(b->asker, b->room->session(),
                                                      [&] { return b->room->play->wait_start(std::chrono::milliseconds(0)).has_value(); }, stop, tell);
                if (joined != tools::RoomReturn::Join::in || stop) { // (not in, or given up meanwhile: gone from that room at
                    b->room->session().leave();                       // once, not knocking on, nor holding a seat of it)
                    b->room.reset();
                }
                return joined;
            };
            going_back = std::make_unique<tools::RoomReturn>(std::move(steps));
            hold_source = 0, lost_stood = false;
        }
        if (going_back && lost_now && !lost_stood) {
            if (!netgame->session().held() && going_back->end() == tools::RoomReturn::End::none && going_back->stand_still())
                netgame->session().stand_still();
            if (netgame->session().held()) {
                lost_stood = true;
                watchdog.arm(false); // (no frames meanwhile)
                if (sound) sound->pause(true);
            }
        }
        if (going_back && !lost_now) { // (left from the menu, or settled (a player heard again): the search dropped, its thread ending by itself)
            going_back->cancel();
            stopped_search = std::move(going_back);
            way_back.reset();
            if (lost_by.ours && netgame && netgame->running && netgame->ready) netgame->lobby->ping(), listing_asked = now;
            if (lost_stood) {
                lost_stood = false;
                if (netgame && netgame->running) watchdog.arm(true);
#ifdef SPIKEOUT_GPU
                if (sound) sound->pause(menu_ready && menu.is_open() && !shared.netplay);
#else
                if (sound) sound->pause(false);
#endif
            }
        }
        // This machine's room listed on the lobby, under its code where the lobby lets it: hosting it since its host went,
        // or its own again after its connection was gone.
        auto list_room = [&](NetGame* g, bool dead = false) {
            g->ready = false; // (the listing below waits for this)
            g->keeper.drop();
            if (g->worker.joinable()) g->worker.join();
            g->worker = std::thread([g, build, &shared, dead, name = player_name(settings)] {
                std::string code;
                {
                    std::lock_guard guard(g->lock);
                    code = g->code;
                }
                const auto seats = static_cast<uint8_t>(g->session().players().size());
                // (listed or not as it was, if the lobby takes it over; else by its new code only, our own as we chose)
                const auto again = tools::list_again(g->lobby, g->session(), build, name, net::kLobbyUrl, seats, g->listed, code, dead);
                std::string said;
                {
                    std::lock_guard guard(g->lock);
                    g->code = again ? *again : std::string();
                    if (g->back_online && again) said = "YOU ARE BACK ONLINE: OTHERS CAN JOIN YOU WITH CODE " + *again;
                    else if (!g->alone_from.empty()) // (lost, not left: what became of it, and how others find us)
                        said = g->room_gone && again ? "THE ROOM IS GONE: YOU HOST IT NOW, CODE " + *again
                               : again ? "PLAYING WITHOUT " + g->alone_from + ": OTHERS CAN JOIN YOU WITH CODE " + *again
                                       : "PLAYING WITHOUT " + g->alone_from + ": YOU'RE OFFLINE, NOBODY CAN JOIN YET";
                    g->alone_from.clear(), g->back_online = false;
                }
                if (!said.empty()) shared.say(said, 8);
                std::printf("net: the room on the lobby: %s\n", again ? again->c_str() : "not listed (no answer)");
                g->listed_taken = 0; // (the lobby told who's in, below)
                g->set_status(again ? "You host the room now" : "You host the room now (the lobby didn't answer)");
                g->ready = true;
            });
        };
        // (someone back in our room before the search had settled it: listed again if the lobby doesn't answer us)
        if (listing_asked) {
            if (!netgame || !netgame->running || !netgame->ready || netgame->lobby->heard_since(*listing_asked)) listing_asked.reset();
            else if (now - *listing_asked > std::chrono::seconds(5)) listing_asked.reset(), list_room(netgame.get(), true);
        }
        if (going_back) {
            using End = tools::RoomReturn::End;
            End end = going_back->end();
            const bool chosen = end == End::none && hold_source && now - hold_from >= kHoldToGoOn;
            if (chosen) {
                std::printf("net: going on without them, the player's choice after %d s\n", going_back->seconds());
            } else if (end == End::back) {
                std::printf("net: back in the room after %d s\n", going_back->seconds());
                going_back.reset(), lost_stood = false;
                const auto there = std::move(way_back);
                auto room = std::move(there->room);
                const auto start = room->play->wait_start(std::chrono::milliseconds(0));
                room->internet = true, room->ready = true;
                room->code = there->asker.code, room->lobby = std::move(there->asker.lobby);
#ifdef SPIKEOUT_GPU
                if (menu_ready && menu.is_open()) menu.close();
#endif
                if (sound) sound->pause(false);
                net_leave("lost the room and went back to it");
                netgame = std::move(room);
                net_game_on = true;
                net_begin(*start);
                say_back = true;
            }
            // Our own room: still ours. Listed again where our connection to the lobby didn't live through it.
            if (netgame && lost_by.ours && (chosen || end == End::ours || end == End::unanswered || end == End::full)) {
                if (!chosen)
                    std::printf("net: %s after %d s: going on here\n",
                                end == End::ours ? "the room is still ours" : end == End::full ? "the room is full" : "the room's host doesn't answer",
                                going_back->seconds());
                const bool listing = !netgame->ready; // (being listed right now already)
                const bool listed = !listing && netgame->lobby->heard_since(lost_asked);
                const bool answered = !chosen && way_back->asker.lobby != nullptr;
                if (!listing && !listed && answered) netgame->lobby = std::move(way_back->asker.lobby);
                going_back->cancel();
                stopped_search = std::move(going_back);
                way_back.reset();
                const bool stood = std::exchange(lost_stood, false);
                if (stood) {
                    watchdog.arm(true);
                    if (sound) sound->pause(false);
                }
                netgame->session().go_on();
                std::string code;
                {
                    std::lock_guard guard(netgame->lock);
                    code = netgame->code;
                    netgame->back_online = stood && end == End::ours, netgame->room_gone = false;
                    netgame->alone_from = stood && end != End::ours ? lost_by.several ? std::string("THE OTHERS") : tools::clean_name(lost_by.who) : "";
                }
                if (!listing && !listed) list_room(netgame.get(), !answered);
                else if (stood) {
                    shared.say(end == End::ours ? "YOU ARE BACK ONLINE: OTHERS CAN JOIN YOU WITH CODE " + code
                                                : "PLAYING ON: OTHERS CAN JOIN YOU WITH CODE " + code, 8);
                    std::lock_guard guard(netgame->lock);
                    netgame->back_online = false, netgame->alone_from.clear();
                }
            } else if (chosen || end == End::gone || end == End::unanswered || end == End::full) {
                // (this machine hosts the room from here, listed below: under its code if the lobby lets it go, else a
                // new one)
                {
                    std::lock_guard guard(netgame->lock);
                    netgame->alone_from = lost_by.several ? std::string("THE OTHERS") : tools::clean_name(lost_by.who);
                    netgame->room_gone = end == End::gone || end == End::unanswered;
                }
                if (!chosen) {
                    std::printf("net: %s after %d s: going on here\n",
                                end == End::gone ? "the room is gone" : end == End::full ? "the room is full" : "the room's host doesn't answer",
                                going_back->seconds());
                    if (way_back->asker.lobby) netgame->lobby = std::move(way_back->asker.lobby); // (a connection that works)
                }
                going_back->cancel();
                stopped_search = std::move(going_back);
                way_back.reset(), lost_stood = false;
                watchdog.arm(true);
                if (sound) sound->pause(false);
                netgame->session().go_on();
            }
        }
        if (say_back && netgame && netgame->running && !shared.catching_up) say_back = false, shared.say("BACK IN THE ROOM", 4);
        if (netgame && netgame->running && !netgame->host && netgame->session().hosting() && !netgame->session().held()) {
            netgame->host = true;
            netgame->set_status(netgame->alone_from.empty() ? "The host left: you host the room now" : "You host the room now");
            if (netgame->internet) list_room(netgame.get());
        }
        lap("reports, updates, rooms, watchdog, delay");
        if (netgame) {
            if (netgame->host && netgame->internet && netgame->ready && !netgame->failed) { // (the lobby's connection gone, its players here)
                tools::ListingKeeper::Room room{build, player_name(settings), net::kLobbyUrl, {}, static_cast<uint8_t>(netgame->session().players().size()), netgame->listed};
                {
                    std::lock_guard guard(netgame->lock);
                    room.code = netgame->code;
                }
                if (const auto code = netgame->keeper.keep(netgame->lobby, netgame->session(), room, !lost_now && !going_back && !listing_asked)) {
                    netgame->listed_taken = 0; // (the lobby told who's in, below)
                    if (*code != room.code) {
                        std::lock_guard guard(netgame->lock);
                        netgame->code = *code;
                        shared.say((room.code.empty() ? "YOU ARE BACK ONLINE: OTHERS CAN JOIN YOU WITH CODE " : "THE ROOM'S CODE IS NOW ") + *code, 8);
                    }
                }
            }
            if (netgame->internet && netgame->ready && !netgame->failed && !(netgame->spectator && netgame->session().greeted())) {
                tools::RelayKeeper::Room room{build, player_name(settings), net::kLobbyUrl, {}, netgame->spectator};
                if (!netgame->host && !netgame->session().greeted()) { // (still waiting to be let in)
                    std::lock_guard guard(netgame->lock);
                    room.code = netgame->code;
                }
                if (netgame->relay.keep(netgame->session(), room, !lost_now && !going_back)) netgame->addresses_changed = true;
            }
            if (netgame->host && netgame->internet && netgame->ready) { // (a game in progress too: players join it)
                tools::lobby_pump(*netgame->lobby, netgame->session());
                std::size_t taken = 0;
                for (const std::string& name : netgame->session().players()) taken += name.empty() ? 0 : 1;
                // (and the game's stage and area, the owner's "which stage the game is in": stage_of, area_of)
                const int stage = netgame->running ? shared.room_stage.load() : 0, area = netgame->running ? shared.room_area.load() : 0;
                const int difficulty = shared.room_difficulty.load(); // (the room's, + 1: a coloured pill in the lists)
                if (netgame->addresses_changed) {
                    netgame->addresses_changed = false;
                    tools::tell_addresses(*netgame->lobby, netgame->session(), taken, netgame->running);
                }
                if (taken != netgame->listed_taken || stage != netgame->listed_stage || area != netgame->listed_area ||
                    difficulty != netgame->listed_difficulty) { // the lobby's list up to date
                    netgame->listed_taken = taken, netgame->listed_stage = stage, netgame->listed_area = area;
                    netgame->listed_difficulty = difficulty;
                    net::Json m = net::Json::object();
                    m.set("t", "update"), m.set("taken", static_cast<int>(taken)), m.set("started", netgame->running);
                    m.set("stage", stage), m.set("area", area), m.set("difficulty", difficulty);
                    netgame->lobby->send(m);
                }
            }
            if (netgame->host) { // (the game's stage and area in this network's beacons too, and the room's difficulty)
                const uint8_t stage = netgame->running ? shared.room_stage.load() : 0, area = netgame->running ? shared.room_area.load() : 0;
                if (stage != netgame->beacon_stage || area != netgame->beacon_area) {
                    netgame->beacon_stage = stage, netgame->beacon_area = area, netgame->session().set_stage(stage, area);
                    std::printf("net: the room's listing: %s (area %d)\n", playing_text(stage, area).c_str(), area - 1);
                }
                if (const uint8_t d = shared.room_difficulty.load(); d != netgame->beacon_difficulty) {
                    netgame->beacon_difficulty = d, netgame->session().set_difficulty(d);
                    std::printf("net: the room's difficulty: %s\n", d ? tools::ArcadeSettings::kDifficultyNames[d - 1] : "not known");
                }
            }
            if (!netgame->running)
                if (const auto start = netgame->play->wait_start(std::chrono::milliseconds(0))) {
                    net_begin(*start);
#ifdef SPIKEOUT_GPU
                    if (menu_ready) menu.close();
#endif
                }
            if (netgame->running)
                if (const auto again = netgame->play->take_resync()) net_resync(*again);
            if (netgame && netgame->running && shared.paused) { // (the menu open)
                shared.screens[shared.local].set_input({});
            }
        }
        lap("the room, the lobby");
#ifdef SPIKEOUT_GPU
        // The log (player reports): each other player's link as it is first known or changes (on this network, direct
        // over the internet, or through the relay; the round trip), and a line a minute: each seat's link, round trip
        // and wrong guesses here, the time sync's slowed frames and rollback's catch-ups that minute. (Only on screen
        // before: a report couldn't tell whether a player's connection was the trouble, issues #8 and #9.)
        if (netgame && netgame->running) {
            using Link = net::Session::SeatView::Link;
            static std::array<Link, net::kMaxSeats> link_told{};
            static auto summary_at = now;
            static uint64_t slowed_before = 0, sooner_before = 0;
            static const NetGame* told_for = nullptr; // (each network game told afresh)
            if (told_for != netgame.get()) {
                told_for = netgame.get(), summary_at = now, link_told = {};
                slowed_before = shared.sync_slowed, sooner_before = shared.sync_sooner;
            }
            const auto seats = netgame->session().seats();
            auto kind = [](Link l) { return l == Link::lan ? "on this network" : l == Link::relay ? "through the relay" : "direct"; };
            for (std::size_t s = 0; s < seats.size(); ++s) {
                const auto& v = seats[s];
                if (v.link == Link::none || v.link == link_told[s]) continue;
                std::printf("net: %s (seat %zu): %s%s, %d ms there and back\n", v.name.empty() ? "a player" : v.name.c_str(), s + 1,
                            kind(v.link), v.same_public ? " (our own public address: this home's router between us)" : "", v.round_trip);
                link_told[s] = v.link;
            }
            if (now - summary_at >= std::chrono::seconds(60)) {
                summary_at = now;
                const uint64_t frame_now = shared.inputs ? shared.inputs->next(shared.local) : 0;
                const uint64_t minute_ago = frame_now > 3451 ? frame_now - 3451 : 0; // (60 s of the game's frames)
                std::string line;
                for (std::size_t s = 0; s < seats.size(); ++s) {
                    const auto& v = seats[s];
                    using State = net::Session::SeatView::State;
                    if (v.state != State::playing && v.state != State::joining) continue;
                    line += "; seat " + std::to_string(s + 1) + " " + (v.name.empty() ? "?" : v.name) + ": " +
                            (v.link == Link::none ? "not reached" : kind(v.link)) + ", " + std::to_string(v.round_trip) + " ms";
                    if (shared.rollback && shared.inputs) line += ", " + std::to_string(shared.inputs->wrongs_since(s, minute_ago)) + " wrong guesses";
                }
                const uint64_t slowed = shared.sync_slowed, sooner = shared.sync_sooner;
                std::printf("net: the last minute: %s%s; time sync %llu frames slowed, %llu sooner; input delay %llu\n",
                            shared.rollback ? "rollback" : "waiting for inputs", line.empty() ? "; no other players" : line.c_str(),
                            static_cast<unsigned long long>(slowed - slowed_before), static_cast<unsigned long long>(sooner - sooner_before),
                            static_cast<unsigned long long>(shared.input_delay.load()));
                slowed_before = slowed, sooner_before = sooner;
            }
        }
        // Network status (Settings::show_net), 4 times a second: each seat
        // under the frame rate. A seat's news (joined, left) shows in its
        // row for a few seconds in place of its connection. In a room whose
        // game hasn't started, a line above them says so (and its code): the
        // menu can be closed without leaving the room, so it's always shown.
        static auto net_status_at = now;
        static std::array<net::Session::SeatView::State, net::kMaxSeats> seat_was{};
        static std::array<std::chrono::steady_clock::time_point, net::kMaxSeats> seat_news{};
        lap("links logged");
        // Team voice (tools/voice_chat.hpp): each frame drawn, the room we are in (a network game's, or an arcade link
        // room's, from its waiting room on: never a spectator), push-to-talk held (or toggled on); never while the menu
        // is open (its keys are the menu's then)
        {
            tools::VoiceChat::Room room;
            const tools::VoiceChat::Room* in = nullptr;
            if (netgame && !netgame->spectator) {
                net::Session& session = netgame->session();
                room.id = session.session_id(), room.my_seat = session.own_seat();
                const auto seats = session.seats();
                for (std::size_t s = 0; s < seats.size() && s < voice::kSeats; ++s)
                    room.seats[s] = seats[s].state == net::Session::SeatView::State::playing ||
                                    seats[s].state == net::Session::SeatView::State::joining;
                room.send = [&session](uint8_t s, const std::vector<uint8_t>& d) { session.send_voice(s, d); };
                room.take = [&session] {
                    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> out;
                    for (auto& v : session.take_voice()) out.emplace_back(v.seat, std::move(v.data));
                    return out;
                };
                in = &room;
            } else if (direct_room) {
                const net::DirectRoom::View v = direct_room->view();
                net::DirectRoom& dr = *direct_room;
                room.id = dr.session(), room.my_seat = v.my_seat;
                for (uint8_t s = 0; s < v.seats && s < voice::kSeats; ++s) room.seats[s] = v.seat[s].present && s != v.my_seat;
                room.send = [&dr](uint8_t s, const std::vector<uint8_t>& d) { dr.send_voice(s, d); };
                room.take = [&dr] {
                    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> out;
                    for (auto& d : dr.take_voice()) out.emplace_back(d.seat, std::move(d.data));
                    return out;
                };
                in = &room;
            }
            const auto talk = static_cast<std::size_t>(tools::Hotkey::Talk);
            bool held = false;
            if (!menu.is_open()) {
                const bool* keys = SDL_GetKeyboardState(nullptr);
                if (settings.hotkey_keys[talk] > 0 && keys && keys[settings.hotkey_keys[talk]]) held = true;
                if (settings.hotkey_pads[talk] > 0)
                    for (SDL_Gamepad* pad : player_pads())
                        if (pad && SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(settings.hotkey_pads[talk] - 1))) held = true;
            }
            if (!in) voice_toggled = false;
            // (the touch screen's Talk: shown in a room with voice on, always held to talk, whatever the keys' mode)
            touch.set_talk(in && settings.voice_chat);
            const bool touch_talk = !menu.is_open() && touch.talking();
            voice_chat.update(in, {settings.voice_chat, (settings.voice_toggle ? voice_toggled : held) || touch_talk,
                                   settings.voice_volume, settings.echo_cancel});
            // (Sound > Microphone test: its page shown, the meter moved ~20 times a second)
            const bool testing = menu.is_open() && menu.top_name() == "Microphone test";
            if (!testing) mic_hear = false; // (its page left: off)
            mic_test.update(testing, mic_hear, settings.echo_cancel, settings.voice_volume);
            static auto meter_at = now;
            if (testing && now - meter_at > std::chrono::milliseconds(50)) meter_at = now, menu.refresh();
        }
        // The lost screen over the held game (the owner's wording, 2026-12-19).
        if (menu_ready) {
            ui::LostScreen lost;
            if (going_back && lost_stood) {
                using Now = tools::RoomReturn::Now;
                const std::string who = tools::clean_name(lost_by.who);
                const std::string secs = std::to_string(going_back->seconds()) + " s";
                lost.title = lost_by.several ? "LOST THE CONNECTION TO THE ROOM" : "LOST THE CONNECTION TO " + who;
                switch (going_back->now()) {
                case Now::ours:
                case Now::asking: lost.line = (lost_by.ours ? "Your game is paused. Checking your connection... " : "Your game is paused. Trying to get you back into the room... ") + secs; break;
                case Now::no_internet: lost.line = "Your internet connection seems to be down. Trying again... " + secs; break;
                case Now::found: lost.line = (lost_by.ours ? "The others are still playing. Going back in... " : "The room is still there. Going back in... ") + secs; break;
                case Now::not_answering: lost.line = "The room is still listed, but its host isn't answering... " + secs; break;
                case Now::full: lost.line = "The room is full. Trying again... " + secs; break;
                }
                lost.key = hold_key, lost.button = lost_by.several ? "to continue without them" : "to continue without " + who;
                if (hold_source) { // (what it means, by the lobby's last answer: no room promised that isn't known to be there)
                    lost.held = std::chrono::duration<float>(now - hold_from).count() / std::chrono::duration<float>(kHoldToGoOn).count();
                    const Now n = going_back->now();
                    const std::string offline = n == Now::no_internet ? "You're offline: nobody can join you until your internet is back. " : "";
                    if (lost_by.ours) {
                        lost.note = offline + (n == Now::asking || n == Now::ours || n == Now::no_internet
                                                   ? "You keep hosting your room."
                                                   : "The others play on without you. You keep hosting a room of your own.");
                    } else if (n == Now::found) {
                        lost.note = (lost_by.several ? std::string("The others' game") : who + "'s game") + " goes on without you. Rejoin with code " +
                                    way_back->asker.code + "; what you play until then isn't kept.";
                    } else {
                        lost.note = offline + (n == Now::full            ? "The room is full now. "
                                               : n == Now::not_answering ? (lost_by.several ? std::string("The host") : who) + " isn't answering. "
                                               : n == Now::asking        ? "The room hasn't been checked yet. "
                                                                         : "") +
                                    "You can try code " + way_back->asker.code + " later; what you play until then isn't kept.";
                    }
                }
                static std::string noted; // (in the log, for tests)
                if (lost.note != noted && !lost.note.empty()) std::printf("lost screen: held: %s\n", lost.note.c_str());
                noted = lost.note;
                static std::string told; // (in the log as it changes, for reports and tests)
                const std::string line = lost.line.substr(0, lost.line.rfind("... "));
                if (line != told) std::printf("lost screen: %s: %s\n", lost.title.c_str(), line.c_str()), told = line;
            }
            menu.set_lost(lost);
        }
        if (menu_ready && now - net_status_at > std::chrono::milliseconds(250)) {
            net_status_at = now;
            std::vector<ui::NetRow> net_rows;
            std::string net_header = !netgame && now < net_notice_until ? net_notice : std::string();
            ui::NetPills net_pills;
            using State = net::Session::SeatView::State;
            using Status = net::Session::Status;
            // (each machine's platform and how it plays, for the others' lists: sent only as it changes, and repeated)
            if (netgame && netgame->running && !shared.spectating) {
                Status me;
#if defined(__ANDROID__)
                me.platform = Status::Platform::android;
#elif defined(_WIN32)
                me.platform = Status::Platform::windows;
#elif defined(__APPLE__)
                me.platform = Status::Platform::macos;
#elif defined(__linux__)
                me.platform = Status::Platform::linux_os;
#endif
                me.boards = shared.one_board_frame != ~0ull ? Status::Boards::one : Status::Boards::every;
                me.net = shared.rollback ? Status::Net::rollback : Status::Net::delay;
                me.delay = static_cast<int16_t>(shared.input_delay), me.auto_delay = net_delay < 0;
                me.room = static_cast<int8_t>(net_delay < 0 ? room_planner.room() : -1); // (the room timing plan: only with Auto)
                me.floor = static_cast<int8_t>(room_planner.floor());
                me.jitter = tools::net_frame::RoomPlanner::jitter(*shared.netplay, shared.local); // (and each seat's jitter here)
                if (shared.catching_up) { // (joined in progress: how far caught up, for the host's seat list; by fives)
                    const uint64_t behind = shared.catch_up_behind, start = shared.catch_up_start;
                    const int percent = start && behind <= start ? static_cast<int>(100 * (start - behind) / start) : 0;
                    me.catch_up = static_cast<int8_t>(percent / 5 * 5);
                    me.watching = shared.watching;
                }
                netgame->session().set_status(me);
            }
            const auto platform_icon = [](const Status& s) -> std::string {
                static const char* const kNames[] = {"", "windows", "macos", "linux", "android"};
                return kNames[static_cast<int>(s.platform)];
            };
            const auto mode_tag = [](const Status& s) -> std::string {
                if (s.boards == Status::Boards::unknown) return {};
                // ("1 BOARD · RB · AUTO 2": its boards, rollback or waiting for inputs, its input delay (frames) and
                // whether Auto chose it)
                std::string t = s.boards == Status::Boards::one ? "1 BOARD" : "ALL BOARDS";
                if (s.net != Status::Net::unknown) t += s.net == Status::Net::rollback ? " \xC2\xB7 RB" : " \xC2\xB7 WAIT";
                if (s.delay >= 0) t += std::string(s.auto_delay ? " \xC2\xB7 AUTO " : " \xC2\xB7 DELAY ") + std::to_string(s.delay);
                return t;
            };
            // (rollback: how often each other player's inputs were guessed wrong here in the last 10 s)
            const uint64_t frame_now = shared.inputs ? shared.inputs->next(shared.local) : 0;
            const uint64_t lately = frame_now > 600 ? frame_now - 600 : 0;
            if (netgame) {
                const auto seats = netgame->session().seats();
                if (!netgame->running) {
                    std::string code;
                    {
                        std::lock_guard guard(netgame->lock);
                        code = netgame->code;
                    }
                    const bool in = std::any_of(seats.begin(), seats.end(), [&](const auto& v) { return v.state == State::me; });
                    net_header = "ROOM " + (code.empty() ? std::string() : code + "  ") +
                                 (netgame->host ? "(HOSTING)" : netgame->spectator ? "(WATCHING)" : in ? "(JOINED)" : "(JOINING...)");
                } else if (settings.show_net) { // (playing: the game's name and its room; each player's delay in its badges)
                    std::string code;
                    {
                        std::lock_guard guard(netgame->lock);
                        code = netgame->code;
                    }
                    // ("HOST DON · ROOM ABCD": who hosts now (host migration: not the game's own name then), YOU if
                    // this machine; a game on the LAN has no room code)
                    const uint8_t host = netgame->session().host_seat();
                    const std::string host_name = netgame->session().hosting() ? std::string("YOU")
                                                  : host < seats.size() && !seats[host].name.empty() ? tools::clean_name(seats[host].name)
                                                  : tools::clean_name(netgame->session().game_name());
                    net_header = "HOST " + host_name + (code.empty() ? std::string(" \xC2\xB7 LAN") : " \xC2\xB7 ROOM " + code);
                    if (shared.spectating) net_header = "WATCHING \xC2\xB7 " + net_header;
                }
                const bool hosting = netgame->session().hosting();
                // (a joiner too slow to meet the room, watching it, its seat kept: told on screen to the host and the
                // room as it starts and as it takes the seat, and to that player itself (the owner's rule, 2026-11-23;
                // docs/slow-players.md, step 4))
                {
                    using Joining = net::Session::SeatView::Joining;
                    static std::array<bool, net::kMaxSeats> watched{};
                    for (std::size_t s = 0; s < seats.size() && s < watched.size(); ++s) {
                        const auto& v = seats[s];
                        const bool now_watching = v.state == State::joining && v.joining == Joining::watching;
                        const std::string who = v.name.empty() ? std::to_string(s + 1) + "P" : tools::clean_name(v.name);
                        if (now_watching && !watched[s]) shared.say(who + " IS WATCHING UNTIL THEIR PC KEEPS UP", 6);
                        else if (watched[s] && v.state == State::playing) shared.say(who + " TOOK THEIR SEAT", 4);
                        if (now_watching) watched[s] = true;
                        else if (v.state != State::joining) watched[s] = false;
                    }
                    static bool me_watched = false;
                    if (shared.watching && !me_watched)
                        shared.say(netgame->session().stepped_aside() // (step 7: a player stepped aside in play)
                                       ? "WATCHING: THIS PC CAN'T KEEP UP \xC2\xB7 YOUR SEAT IS KEPT, BACK WHEN IT CAN"
                                       : "WATCHING: THIS PC CAN'T KEEP UP WITH THE ROOM YET \xC2\xB7 YOU'LL JOIN WHEN IT CAN",
                                   10);
                    else if (me_watched && !shared.catching_up)
                        shared.say("YOUR PC KEEPS UP NOW: TAKING YOUR SEAT", 4);
                    if (shared.watching) me_watched = true;
                    else if (!shared.catching_up) me_watched = false;
                }
                for (std::size_t s = 0; s < seats.size(); ++s) {
                    const auto& v = seats[s];
                    if (v.state == State::none) continue;
                    const State was = seat_was[s];
                    if (was != State::none && was != v.state &&
                        (v.state == State::playing || v.state == State::gone)) // (news: joined, left)
                        seat_news[s] = now + std::chrono::seconds(4);
                    seat_was[s] = v.state;
                    const bool news = now < seat_news[s];
                    ui::NetRow r;
                    r.seat = std::to_string(s + 1) + "P";
                    r.name = tools::clean_name(v.name); // (as ours: what the menu's font has)
                    r.country = v.country;
                    // (tests: SPIKEOUT_TEST_FLAGS=gb,jp,... each seat's flag as if the lobby had said its country: a LAN
                    // game's list seen as an internet one's)
                    if (static const char* flags = std::getenv("SPIKEOUT_TEST_FLAGS"); flags && std::strlen(flags) >= 3 * s + 2)
                        r.country = std::string(flags + 3 * s, 2);
                    if (v.state == State::me || v.state == State::playing || v.state == State::joining)
                        r.platform = platform_icon(v.status), r.mode = mode_tag(v.status);
                    // (how this machine reaches each other player, first in its tag: the owner's ask, 2026-11-05)
                    using Link = net::Session::SeatView::Link;
                    // (ours to tell: shown too when that machine has said nothing of itself yet (an older build, a test's
                    // gamerun), alone then)
                    if (v.link != Link::none) {
                        const std::string kind = v.link == Link::lan ? "LAN" : v.link == Link::relay ? "RELAY" : "DIRECT";
                        r.mode = r.mode.empty() ? kind : kind + " \xC2\xB7 " + r.mode;
                    }
                    if (v.state == State::playing && shared.rollback && shared.inputs && netgame->running)
                        r.rollbacks = static_cast<int>(shared.inputs->wrongs_since(s, lately));
                    switch (v.state) {
                    case State::me: r.name = "YOU", r.look = ui::NetRow::Look::you; break;
                    case State::open: r.status = hosting ? "WAITING" : "OPEN", r.look = ui::NetRow::Look::dim; break;
                    case State::joining: // (as far as the host knows it: its state received, then its catching up)
                        using Joining = net::Session::SeatView::Joining;
                        r.status = v.joining == Joining::receiving     ? "RECEIVING " + std::to_string(v.progress) + "%"
                                   : v.joining == Joining::catching_up ? "CATCHING UP " + std::to_string(v.progress) + "%"
                                   : v.joining == Joining::watching    ? std::string("WATCHING")
                                                                       : std::string("JOINING");
                        if (v.joining != Joining::none && v.joining != Joining::watching) r.progress = v.progress;
                        r.look = ui::NetRow::Look::fresh;
                        break;
                    case State::gone:
                        r.status = !v.left ? "IDLE" : news ? "LEFT" : hosting ? "WAITING" : "OPEN";
                        if (v.left && !news) r.name.clear();
                        r.look = ui::NetRow::Look::dim;
                        break;
                    case State::playing:
                        if (news) {
                            r.status = "JOINED", r.look = ui::NetRow::Look::fresh;
                        } else {
                            const int ms = v.round_trip;
                            r.ms = ms;
                            r.bars = ms < 0 ? 0 : ms < 40 ? 4 : ms < 80 ? 3 : ms < 140 ? 2 : 1;
                        }
                        break;
                    default: break;
                    }
                    if (shared.spectating && netgame->running && s == shared.local) r.look = ui::NetRow::Look::you; // (the one watched)
                    if (v.state != State::open && !(v.state == State::gone && v.left)) { // (team voice: its microphone after the name)
                        r.mic = static_cast<int>(voice_chat.mic(static_cast<uint8_t>(s), settings.voice_chat));
                        r.talking = v.state == State::me && voice_chat.talking();
                    }
                    net_rows.push_back(std::move(r));
                }
                // (spectators: an eye and how many after the header, in the room and in the game: the owner's choice)
                net_pills.watchers = static_cast<int>(netgame->session().watching());
                // (the room's difficulty, a coloured pill after the room line: playing, or a host waiting to start)
                if (netgame->running || netgame->host) net_pills.difficulty = static_cast<int>(shared.room_difficulty.load()) - 1;
                // (a spectator: whom it watches and how to change it, at the bottom for 5 s once its game shows and
                // after each change: the owner's choice)
                static bool banner_started = false;
                if (!shared.spectating || !netgame->running) banner_started = false;
                else if (!shared.catching_up && !banner_started && shown_number[shared.local] >= 600) // (past the boot's screens)
                    banner_started = true, watch_banner_until = now + std::chrono::seconds(5);
                const auto who_at = [&](std::size_t s) {
                    const std::string seat = std::to_string(s + 1) + "P";
                    return seats[s].name.empty() ? seat : tools::clean_name(seats[s].name) + " (" + seat + ")";
                };
                // (on one board, a switch under way: its board made whole from its backup first; then the banner again)
                static bool was_switching = false;
                static std::chrono::steady_clock::time_point switch_asked{};
                const std::size_t switching = shared.switch_to;
                if (was_switching && switching == ~std::size_t{0}) watch_banner_until = now + std::chrono::seconds(5);
                if (!was_switching && switching != ~std::size_t{0}) switch_asked = now;
                was_switching = switching != ~std::size_t{0};
                // (one taking over half a second: the game dimmed under the new player's name, still running behind it:
                // the owner's choice)
                const bool covered = shared.spectating && was_switching && switching < seats.size() &&
                                     now - switch_asked > std::chrono::milliseconds(500);
                // The game dimmed with a line over it, the game going on behind it (step 7, the owner's list, 2026-11-26),
                // only once the player's buttons have done nothing for half a second (no flash at a short hitch):
                // watching, too slow for the room (stepped aside, or a joiner watching); the room held for a player
                // (its inputs not here: "WAITING FOR"), or nobody heard at all ("CONNECTION LOST"); put back in step.
                std::string cover = covered ? "SWITCHING TO " + who_at(switching) : std::string();
                if (cover.empty() && !shared.spectating && !lost_stood) { // (held, everyone lost: the lost screen says it)
                    const auto& session = netgame->session();
                    const int64_t wait_from = shared.input_wait_from;
                    const bool held = wait_from != 0 && now.time_since_epoch().count() - wait_from >
                                                            std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(500)).count();
                    if (shared.watching) {
                        cover = session.stepped_aside() ? "WATCHING \xC2\xB7 THIS PC CAN'T KEEP UP \xC2\xB7 YOUR SEAT IS KEPT"
                                                        : "WATCHING \xC2\xB7 THIS PC CAN'T KEEP UP WITH THE ROOM YET";
                    } else if (shared.netplay && (shared.netplay->resync_pending() || session.state_asked())) {
                        // (from the ask on: the game here runs on wrong until the host's state comes. Only once it had
                        // come, the cover was up for the instant of loading it: never seen, net-window-cases w4p, 2026-11-29)
                        cover = "GETTING BACK IN STEP...";
                    } else if (held && !shared.catching_up) {
                        const auto timing = session.timing();
                        std::size_t holder = ~std::size_t{0};
                        uint64_t least = ~0ull;
                        bool anyone = false;
                        for (std::size_t s = 0; s < seats.size() && s < timing.size(); ++s) {
                            if (s == shared.local || seats[s].state == State::open || seats[s].state == State::none) continue;
                            if (timing[s].quiet_ms >= 0 && timing[s].quiet_ms < 1000) anyone = true;
                            const uint64_t known = session.inputs_known(static_cast<uint8_t>(s));
                            if (known < least) least = known, holder = s;
                        }
                        cover = !anyone && holder != ~std::size_t{0} ? "CONNECTION LOST \xC2\xB7 RECONNECTING..."
                                : holder != ~std::size_t{0}          ? "WAITING FOR " + who_at(holder) + "..."
                                                                      : std::string("WAITING FOR THE OTHERS...");
                    }
                }
                static std::string cover_was; // (in the log as it changes: what the player saw, for reports and tests)
                if (cover != cover_was) std::printf("cover: %s\n", cover.empty() ? "(none)" : cover.c_str()), cover_was = cover;
                menu.set_switch_cover(cover);
                if (covered) {
                    menu.set_watch_banner(""); // (the cover says it)
                } else if (shared.spectating && netgame->running && was_switching && switching < seats.size()) {
                    menu.set_watch_banner({}, "SWITCHING TO " + who_at(switching) + "...");
                } else if (shared.spectating && netgame->running && !shared.catching_up && now < watch_banner_until) {
                    menu.set_watch_banner(who_at(shared.local));
                } else {
                    menu.set_watch_banner("");
                }
            } else {
                seat_was.fill(State::none);
                menu.set_watch_banner(""), menu.set_switch_cover("");
                seat_news.fill({});
            }
            { // (a save state's notice, at the bottom a few seconds: over a spectator's banner)
                std::lock_guard<std::mutex> guard(shared.lock);
                if (now < shared.notice_until) menu.set_watch_banner({}, shared.notice);
                else if (!netgame) menu.set_watch_banner("");
            }
            // (a game joined in progress: a loading screen through each step, the game's picture not real until the
            // cabinet is ours: receiving every board's state, catching up with the others, taking the cabinet; the
            // owner's design, 2026-11-05. A spectator's: catching up only, as before)
            // (a spectator too: its game coming shown, as a joiner's; it waited on nothing at all before, issue #9)
            const auto join = netgame ? netgame->session().join_progress() : net::Session::JoinProgress{};
            const bool watcher = shared.spectating || (netgame && netgame->spectator);
            using Stage = net::Session::JoinProgress::Stage;
            const bool catching = netgame && netgame->running && shared.catching_up && !shared.watching; // (watching: the game shown)
            const bool to_seat = netgame && netgame->running && !watcher && shared.to_seat; // ("Taking your cabinet" on to its frame)
            // (seating while watching: the game shown, the watching cover over it. A player stepped aside, or a joiner not
            // gaining, is a joiner of its seat with no cabinet yet (Stage::seating) all the while it watches: the
            // joining screen hid the game it was meant to show, the owner's step 7 test, 2026-12-05)
            const bool seating = join.stage == Stage::seating && !shared.watching;
            // (the joining screen's comings and goings in the log, with why: tests see what a player sees)
            {
                static const char* joining_said = nullptr;
                const char* now_why = join.stage == Stage::receiving ? "receiving" : seating ? "seating" : catching ? "catching up" : to_seat ? "to our cabinet" : nullptr;
                if (now_why != joining_said) {
                    if (now_why) std::printf("spikeout: the joining screen shown (%s)%s\n", now_why, shared.watching ? ", watching" : "");
                    else if (joining_said) std::printf("spikeout: the joining screen off (the game shown)\n");
                    joining_said = now_why;
                }
            }
            if (join.stage == Stage::receiving || seating || catching || to_seat) {
                if (join.stage == Stage::receiving && !join_shown) { // (once: the room page closed for the screen)
                    join_shown = true;
                    if (menu_ready && menu.is_open()) menu.close();
                }
                std::string code;
                {
                    std::lock_guard guard(netgame->lock);
                    code = netgame->code;
                }
                const auto seats = netgame->session().seats();
                const uint8_t host = netgame->session().host_seat();
                std::size_t players = 0;
                for (const auto& v : seats) players += v.state == State::me || v.state == State::playing || v.state == State::joining;
                std::string sub;
                if (host < seats.size() && !seats[host].name.empty()) sub = "HOST " + tools::clean_name(seats[host].name) + " \xC2\xB7 ";
                if (players) sub += std::to_string(players) + " PLAYERS"; // (a spectator not told the seats yet: none said)
                else if (sub.size() >= 4) sub.resize(sub.size() - 4);   // (the host's name alone: its " · " off)
                if (host < seats.size()) {
                    using Link = net::Session::SeatView::Link;
                    const Link l = seats[host].link;
                    if (l != Link::none) sub += l == Link::relay ? " \xC2\xB7 THROUGH THE RELAY" : l == Link::lan ? " \xC2\xB7 ON THIS NETWORK" : " \xC2\xB7 DIRECT";
                }
                const std::string title = watcher ? "WATCHING THE GAME" : code.empty() ? "JOINING THE GAME" : "JOINING ROOM " + code;
                static const std::vector<std::string> kSteps = {"JOINED", "RECEIVING THE GAME", "CATCHING UP", "YOUR CABINET"};
                const auto mb = [](std::size_t b) {
                    char t[16];
                    std::snprintf(t, sizeof t, "%.1f", static_cast<double>(b) / (1024.0 * 1024.0));
                    return std::string(t);
                };
                if (catching) {
                    // (the bar: how much of the gap there was as catching up started has been closed)
                    const uint64_t behind = shared.catch_up_behind, start = shared.catch_up_start;
                    const int percent = start && behind <= start ? static_cast<int>(100 * (start - behind) / start) : 0;
                    menu.set_loading(title, percent, "Catching up with the others", sub, watcher ? std::vector<std::string>{} : kSteps, 2);
                } else if (join.stage == Stage::receiving) {
                    const int percent = join.total ? static_cast<int>(100 * join.bytes / join.total) : -1;
                    // (nothing more of it for 30 s: said plainly why, the owner's wording; issue #9's spectator waited
                    // on a still screen and gave up)
                    static std::size_t bytes_seen = 0;
                    static auto grew_at = now, drawn_at = now;
                    if (join.bytes != bytes_seen || now - drawn_at > std::chrono::seconds(2)) // (grew, or a new wait)
                        bytes_seen = join.bytes, grew_at = now;
                    drawn_at = now;
                    const bool stuck = now - grew_at > std::chrono::seconds(30);
                    std::string detail = join.total   ? "Receiving the game: " + mb(join.bytes) + " of " + mb(join.total) + " MB"
                                         : join.bytes ? "Receiving the game: " + mb(join.bytes) + " MB so far"
                                                      : std::string("Waiting for the game...");
                    if (stuck) detail = "The host's connection is too slow or busy to send the game";
                    // (a spectator: how to give up, as it can't be seen here: the menu over this screen, Your room, Stop watching)
                    std::string hint = sub;
                    if (watcher) hint += std::string(hint.empty() ? "" : " \xC2\xB7 ") + "ESC: THE MENU, TO STOP WATCHING";
                    menu.set_loading(title, percent, detail, hint, watcher ? std::vector<std::string>{} : kSteps, 1);
                } else {
                    menu.set_loading(title, 100, "Taking your cabinet", sub, kSteps, 3);
                }
            } else {
                menu.set_loading("");
                if (!netgame) join_shown = false;
            }
            // (an arcade link game (docs/direct-connect.md; the owner's choices, 2026-11-17): the room's line, each seat
            // with its link's time and bars, and under them the game's speed: one glossy bar, green at the arcade's
            // speed, yellow below 98% (naming the player waited for most), red below 80%, or, a player's data not come
            // for over a second, red and counting down to the room's end)
            if (direct_room && direct_running) {
                const net::DirectRoom::View v = direct_room->view();
                net_header = "ARCADE LINK" + (direct_lobby && !direct_lobby->code.empty() ? " \xC2\xB7 " + direct_lobby->code : std::string(" \xC2\xB7 LAN"));
                net_pills = ui::NetPills{};
                auto upper = [](std::string s) {
                    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    return s;
                };
                const auto [waiting_seat, waiting_ms] = direct_room->waiting();
                for (uint8_t s = 0; s < v.seats; ++s) {
                    ui::NetRow r;
                    r.seat = std::to_string(s + 1) + "P";
                    r.name = s == v.my_seat ? "YOU" : upper(v.seat[s].name);
                    if (s == v.my_seat) {
                        r.look = ui::NetRow::Look::you;
                    } else if (waiting_seat == s && waiting_ms > 1000) {
                        r.look = ui::NetRow::Look::dim, r.status = "WAITING";
                    } else {
                        const auto& l = v.links[v.my_seat][s];
                        r.ms = l.one_way_ms >= 0 ? std::max(1, static_cast<int>(std::lround(l.one_way_ms))) : -1;
                        r.bars = std::max(1, tools::link_bars(l)); // (as the room's rows: tools::link_bars)
                    }
                    r.mic = static_cast<int>(voice_chat.mic(s, settings.voice_chat)); // (team voice)
                    r.talking = s == v.my_seat && voice_chat.talking();
                    net_rows.push_back(std::move(r));
                }
                // (the speed: frames and waits over the last 3 s)
                static auto speed_at = now;
                static uint64_t frames_at = 0;
                static std::array<double, net::kDirectSeats> waited_at{};
                static int shown_pct = 100;
                static uint8_t slowest = 0xFF;
                const auto c = direct_room->counters();
                if (c.gathers < frames_at) frames_at = 0; // (another room's game)
                if (frames_at == 0 && c.gathers > 0) // (the cabinets just linked: measured from here)
                    speed_at = now, frames_at = c.gathers, waited_at = c.waited_by, shown_pct = 100;
                if (c.gathers > 0 && now - speed_at >= std::chrono::seconds(3)) {
                    const double secs = std::chrono::duration<double>(now - speed_at).count();
                    const uint64_t frames = c.gathers - std::min(c.gathers, frames_at);
                    shown_pct = std::clamp(static_cast<int>(std::lround(100.0 * static_cast<double>(frames) / (secs * 57.524))), 0, 100);
                    double most = 0, all = 0;
                    slowest = 0xFF;
                    for (std::size_t s = 0; s < net::kDirectSeats; ++s) {
                        const double w = c.waited_by[s] - waited_at[s];
                        all += w;
                        if (w > most) most = w, slowest = static_cast<uint8_t>(s);
                    }
                    if (most < all / 2) slowest = 0xFF; // (nobody most of it: the network as a whole)
                    speed_at = now, frames_at = c.gathers, waited_at = c.waited_by;
                }
                if (c.gathers == 0 && !(waiting_seat < v.seats && waiting_ms > 1000)) {
                    net_pills.speed_text = "LINKING THE CABINETS", net_pills.speed_look = 'y'; // (power-on: the boards' own link test)
                } else if (waiting_seat < v.seats && waiting_ms > 1000) {
                    const int left = std::max(0, 10 - waiting_ms / 1000);
                    net_pills.speed_text = "WAITING FOR " + upper(v.seat[waiting_seat].name) + " \xC2\xB7 " + std::to_string(left) + " S LEFT";
                    net_pills.speed_pct = std::clamp((10000 - waiting_ms) / 100, 0, 100), net_pills.speed_look = 'r';
                } else if (shown_pct >= 98) {
                    net_pills.speed_text = "ARCADE SPEED", net_pills.speed_pct = 100, net_pills.speed_look = 'g';
                } else {
                    net_pills.speed_text = std::to_string(shown_pct) + "% SPEED \xC2\xB7 " +
                                           (slowest < v.seats && slowest != v.my_seat ? upper(v.seat[slowest].name) + "'S LINK" : std::string("THE NETWORK"));
                    net_pills.speed_pct = shown_pct, net_pills.speed_look = shown_pct >= 80 ? 'y' : 'r';
                }
            }
            // (Network status off: the seats left out, the room's line still shown)
            menu.set_net(settings.show_net ? net_rows : std::vector<ui::NetRow>(), net_header,
                         settings.show_net ? net_pills : ui::NetPills{});
            // (tests: SPIKEOUT_TEST_BARS=PERCENT shows the joining screen's bar at that share with no network game,
            // PERCENT,seat a joining seat's in the seat list: their look checked)
            if (test_bars >= 0 && !netgame) {
                if (!test_bars_seat) {
                    menu.set_loading("JOINING ROOM TEST", test_bars, "Receiving the game: 3.1 of 7.8 MB", "HOST TEST",
                                     {"JOINED", "RECEIVING THE GAME", "CATCHING UP", "YOUR CABINET"}, 1);
                } else {
                    ui::NetRow you, joining;
                    you.seat = "1P", you.name = "YOU", you.look = ui::NetRow::Look::you;
                    joining.seat = "2P", joining.name = "KAI", joining.status = "RECEIVING", joining.progress = test_bars;
                    joining.look = ui::NetRow::Look::fresh;
                    menu.set_net({you, joining}, "HOST TEST \xC2\xB7 ROOM TEST");
                }
            }
        }
        if (menu_open && now - net_refreshed > std::chrono::milliseconds(250)) {
            net_refreshed = now;
            if (netgame) menu.refresh();
        }
#endif
        {
            std::lock_guard<std::mutex> guard(shared.lock);
            for (std::size_t b = 0; b < boards; ++b) {
                if (shared.netplay && b != shared.local) continue; // (network play: only this player's board shows)
                Screen& s = shared.screens[b];
                if (s.frame_number != shown_number[b]) {
                    place(shared.netplay ? 0 : b, s.frame);
                    if (b == (shared.netplay ? shared.local : 0)) {
                        fps_frames += s.frame_number - shown_number[b];
                        ++frames_shown, ++shown_in_all;
                        if (!first_picture) { // (the start's end: the watchdog's start steps over)
                            first_picture = true;
                            std::printf("start: the first picture shown\n");
                            watchdog.set_step(nullptr);
                            watchdog.arm(false);
                        }
                    }
                    shown_number[b] = s.frame_number;
                }
                if (!s.stopped.empty() && !(reported & (1u << b))) {
                    std::printf("spikeout: board %zu stopped at frame %llu: %s\n", b,
                                static_cast<unsigned long long>(shown_number[b]), s.stopped.c_str());
                    SDL_SetWindowTitle(window, ("Spikeout: stopped (" + s.stopped + ")").c_str());
                    reported |= 1u << b;
                }
            }
#ifdef SPIKEOUT_GPU
            // A newer frame for the GPU to draw (the swap leaves the older one
            // in its place, for the game thread to fill next).
            lap("events, screens");
            const bool remade = shared.gpu_frame.number == gpu_frame.number && shared.gpu_frame.version > gpu_frame.version;
            if (shared.gpu_3d && (shared.gpu_frame.number > gpu_frame.number || remade)) {
                if (remade) drawn_number = 0; // (its 3D drawn again)
                const bool keep = settings.smooth_motion && !remade;
                static const bool guess = std::getenv("SPIKEOUT_SMOOTH_GUESS") != nullptr; // (the old matching: below)
                if (keep) { // kept, to draw between it and the newest
                    if (guess) smooth.before = gpu_frame.scene; // (else the matching thread keeps it)
                    smooth.before_number = gpu_frame.number;
                    smooth.before_bottom = gpu_frame.bottom;
                    smooth.arrived = now;
                }
                const uint32_t sky_before = gpu_frame.tile_scroll[3];
                std::swap(gpu_frame, shared.gpu_frame);
                if (settings.smooth_motion && !guess) { // to the matching thread (SPIKEOUT_SMOOTH_CAMERA_ONLY=1: the
                    static const bool camera_only = std::getenv("SPIKEOUT_SMOOTH_CAMERA_ONLY") != nullptr; // camera only)
                    if (!smooth.matcher) smooth.matcher = std::make_unique<SmoothMatcher>();
                    smooth.matcher->submit(gpu_frame.scene, gpu_frame.number, gpu_frame.version, !camera_only);
                }
                // The sky's move: layer 3 below the 3D, its scroll the register's (not a value a line).
                smooth.move_x = smooth.move_y = 0;
                const uint32_t sky = gpu_frame.tile_scroll[3];
                if (keep && smooth.before_number + 1 == gpu_frame.number && (sky & 0x80000000u) && !(sky & 0x8000) &&
                    !(gpu_frame.tile_control & 0x800))
                    m3::TilegenRenderer::find_move(smooth.before_bottom, gpu_frame.bottom, sky_before, sky, smooth.move_x,
                                                   smooth.move_y);
                for (const auto& r : shared.texture_rows) { // into the copy, and for the GPU
                    std::copy(r.texels.begin(), r.texels.end(),
                              texture_copy.begin() + static_cast<std::ptrdiff_t>(size_t{r.first} * m3::Real3d::kTextureWidth));
                    if (real3d_gpu) real3d_gpu->textures_changed(r.first, r.count);
                    textures = true;
                }
                shared.texture_rows.clear();
            }
            lap("new frame taken");
#endif
            const bool all_reported = shared.netplay ? (reported & (1u << shared.local)) != 0 : reported == (1u << boards) - 1;
            if (max_frames && all_reported) { // a test run: keep the last frames and close
                for (std::size_t b = 0; b < boards; ++b)
                    if (!shared.netplay || b == shared.local) place(shared.netplay ? 0 : b, shared.screens[b].frame);
                int shot_width = width;
#ifdef SPIKEOUT_GPU
                if (shared.gpu_3d) shown = capture(shot_width);
#endif
                const std::string path = shared.shots_dir + "spikeout-" + std::to_string(shown_number[shared.netplay ? shared.local : 0]) + ".png";
                if (tools::write_png(path, shown, shot_width, height)) std::printf("screenshot: %s\n", path.c_str());
                running = false;
            }
        }
        if (!reported && now - fps_start >= std::chrono::seconds(1)) {
            const double secs = std::chrono::duration<double>(now - fps_start).count();
            char title[96];
            std::snprintf(title, sizeof title, "Spikeout: Final Edition  (%.1f fps)", static_cast<double>(fps_frames) / secs);
            static const bool shown_debug = std::getenv("SPIKEOUT_NET_DEBUG") != nullptr; // (tests: frames run and shown a second)
            if (shown_debug) {
                std::printf("spikeout: %.1f frames run, %.1f shown a second\n", static_cast<double>(fps_frames) / secs,
                            static_cast<double>(frames_shown) / secs);
                std::fflush(stdout);
            }
            SDL_SetWindowTitle(window, title);
            const int missed = smooth.missed; // (smooth motion's refreshes missed in this second)
            smooth.missed = 0;
#ifdef SPIKEOUT_GPU
            // Show FPS: the frames the window showed (the title: the frames the game ran).
            // With smooth motion: the pictures, each between two frames.
            if (menu_ready) {
                char shown_rate[32] = "";
                const uint64_t shown_count = smoothing ? pictures_shown : frames_shown;
                if (settings.show_fps)
                    std::snprintf(shown_rate, sizeof shown_rate, "%.1f FPS%s", static_cast<double>(shown_count) / secs,
                                  shared.frame_skip ? "  FRAME SKIP" : "");
                else if (shared.frame_skip) // (frame skip: said even with the FPS off; tools/frame_skip.hpp)
                    std::snprintf(shown_rate, sizeof shown_rate, "FRAME SKIP");
                menu.set_fps(shown_rate);
            }
            // The display's refresh (it may have moved to another): smooth
            // motion's pictures, one a refresh, whatever the rate (no cap of
            // our own: a cap that isn't a whole part of the rate shows some
            // pictures twice; docs/smooth-motion.md "No frame limit setting").
            // Tests: SPIKEOUT_SMOOTH_HZ=N draws N a second.
            static const double forced_hz = [] {
                const char* v = std::getenv("SPIKEOUT_SMOOTH_HZ");
                return v ? std::atof(v) : 0.0;
            }();
            if (forced_hz > 0) smooth.picture_seconds = 1.0 / std::clamp(forced_hz, 30.0, 1000.0);
            else if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(game_window())))
                smooth.picture_seconds =
                    1.0 / std::max(mode->refresh_rate > 0 ? static_cast<double>(mode->refresh_rate) : 60.0, 30.0);
            // Half the rate when the pictures can't keep up (Smooth::halved), full again after a while.
            if (!smoothing) smooth.halved = false, smooth.missing_seconds = 0;
            else if (!smooth.halved) {
                static const bool always_full = std::getenv("SPIKEOUT_SMOOTH_FULL") != nullptr; // (tests: never halved)
                const bool may_halve = smooth.picture_seconds <= 1.0 / 119 && !always_full;
                if (may_halve && missed * 100 > 5 * static_cast<int>(std::max<uint64_t>(pictures_shown, 1))) {
                    if (++smooth.missing_seconds >= 2) {
                        if (smooth.full_since != std::chrono::steady_clock::time_point{} &&
                            now - smooth.full_since < std::chrono::seconds(60))
                            smooth.back_off = std::min(smooth.back_off * 2, 160.0); // (halved again soon after)
                        else smooth.back_off = 10;
                        smooth.halved = true;
                        smooth.missing_seconds = 0;
                        smooth.full_again = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                      std::chrono::duration<double>(smooth.back_off));
                        std::printf("smooth motion: half the display's rate (%.0f pictures a second): %d refreshes missed "
                                    "in a second; full again in %.0f s\n", 0.5 / smooth.picture_seconds, missed, smooth.back_off);
                        std::fflush(stdout);
                    }
                } else smooth.missing_seconds = 0;
            } else if (now >= smooth.full_again) {
                smooth.halved = false;
                smooth.full_since = now;
                std::printf("smooth motion: the display's full rate again (%.0f pictures a second)\n", 1.0 / smooth.picture_seconds);
                std::fflush(stdout);
            }
#endif
            if (smooth_log && smoothing && smooth_log_n > 1) {
                const double mean = smooth_log_sum / static_cast<double>(smooth_log_n);
                const double spread = std::sqrt(std::max(0.0, smooth_log_sq / static_cast<double>(smooth_log_n) - mean * mean));
                const double pictures = static_cast<double>(std::max<uint64_t>(pictures_shown, 1));
                uint64_t pairs = 0;
                const double match_seconds = smooth.matcher ? smooth.matcher->take_seconds(pairs) : 0;
                std::fprintf(smooth_log_file, "smooth motion: %llu pictures (%llu between frames, %llu of them the frame before: their match not ready) a "
                            "second%s; refreshes missed %d; the clock %.3f frames a picture, spread %.3f; a picture %.2f ms "
                            "drawing the 3D (%.2f blending), %.2f presenting, %.1f apart at most; matching (its own thread) "
                            "%.2f ms a frame; the display %.1f Hz; frames %llu; %zu polygons, render scale %d\n",
                            static_cast<unsigned long long>(pictures_shown), static_cast<unsigned long long>(smooth_log_between),
                            static_cast<unsigned long long>(smooth_log_unmatched), smooth.halved ? " (half rate)" : "", missed,
                            mean, spread, 1000.0 * smooth_log_draw / pictures, 1000.0 * smooth_log_blend / pictures,
                            1000.0 * smooth_log_present / pictures, 1000.0 * smooth_log_longest,
                            pairs ? 1000.0 * match_seconds / static_cast<double>(pairs) : 0.0, 1.0 / smooth.picture_seconds,
                            static_cast<unsigned long long>(fps_frames), gpu_frame.scene.polygons.size(), draw_scale);
                std::fflush(smooth_log_file);
            }
            smooth_log_sum = smooth_log_sq = smooth_log_draw = smooth_log_present = smooth_log_longest = 0;
            smooth_log_blend = 0;
            smooth_log_unmatched = 0;
            smooth_log_n = smooth_log_between = 0;
            fps_start = now;
            fps_frames = 0;
            frames_shown = 0;
            pictures_shown = 0;
        }
#ifdef SPIKEOUT_GPU
        if (on_gpu && shared.gpu_3d && real3d_gpu) {
            if (textures && !gpu_frame.bottom.empty()) {
                bool between = false;
                float sky_shift_x = 0, sky_shift_y = 0;
                if (smoothing) {
                    // The display clock: the pictures' average time apart on
                    // (an even step: each picture's own time would carry its
                    // wake-up's wobble), pulled a tenth of the way to where the
                    // newest frame says it is (it shows, as it comes, the frame
                    // before; a frame on, itself). Off by more than 2 frames (a
                    // pause, a stall): taken whole.
                    const auto at = std::chrono::steady_clock::now();
                    constexpr double kFrame = 1.0 / recomp::FrameTiming::kRefreshHz;
                    const double newest = static_cast<double>(gpu_frame.number);
                    const double target = newest - 1 + std::chrono::duration<double>(at - smooth.arrived).count() / kFrame;
                    const double apart = std::chrono::duration<double>(at - smooth.last_picture).count();
                    if (smooth_log && apart < 1) smooth_log_longest = std::max(smooth_log_longest, apart);
                    if (apart < 3 * smooth.period()) smooth.picture_average += 0.05 * (apart - smooth.picture_average);
                    if (apart > 1.5 * smooth.period() && apart < 0.25) ++smooth.missed; // (a refresh missed; not a pause)
                    smooth.clock += smooth.picture_average / kFrame;
                    smooth.clock = std::fabs(smooth.clock - target) > 2 ? target : smooth.clock + 0.1 * (target - smooth.clock);
                    smooth.last_picture = at;
                    const double t = smooth.clock - (newest - 1);
                    if (smooth_log) { // tests: how evenly the clock went, picture to picture
                        const double step = smooth.clock - smooth_log_clock;
                        smooth_log_clock = smooth.clock;
                        if (step > 0 && step < 2) {
                            smooth_log_sum += step;
                            smooth_log_sq += step * step;
                            ++smooth_log_n;
                        }
                    }
                    if (smooth.before_number + 1 == gpu_frame.number && t < 1 && !gpu_frame.covered) {
                        // (the game's camera blended, the rest as in the newer frame; SPIKEOUT_SMOOTH_GUESS=1:
                        // the models matched between frames, the old way)
                        // SPIKEOUT_SMOOTH_CAMERA_ONLY=1: the camera only, every model where it is in the newer frame)
                        static const bool guess = std::getenv("SPIKEOUT_SMOOTH_GUESS") != nullptr;
                        const float tf = static_cast<float>(std::max(t, 0.0));
                        const m3::Real3dScene* between_scene = &smooth.between; // (what's drawn, and where between)
                        double between_t = t;
                        if (guess) between = m3::interpolate(smooth.before, gpu_frame.scene, tf, smooth.between);
                        else if (smooth.matcher) {
                            // The matching thread's newest pair; blended only if it's these two frames (not yet:
                            // the newer frame as it is, as at a cut).
                            smooth.matcher->take(smooth.pair);
                            const auto blend_at = std::chrono::steady_clock::now();
                            const SmoothMatcher::Pair* p = smooth.pair.get();
                            between = p && p->on && p->before == smooth.before_number && p->number == gpu_frame.number &&
                                      p->version == gpu_frame.version;
                            if (between) p->blend.draw(tf, smooth.between);
                            else if (p && p->number == smooth.before_number && p->number + 1 == gpu_frame.number) {
                                // Its match not ready yet (just after a new frame, so near the frame before): the
                                // frame before, which the last pair holds whole, rather than a jump to the newer.
                                between_scene = &p->b;
                                between_t = 0;
                                between = true;
                                ++smooth_log_unmatched;
                            }
                            if (smooth_log)
                                smooth_log_blend += std::chrono::duration<double>(std::chrono::steady_clock::now() - blend_at).count();
                        }
                        if (between) {
                            real3d_gpu->render(*between_scene, texture_copy, textures_version);
                            drawn_number = 0; // the frame itself drawn again when it's shown
                            ++smooth_log_between;
                            // the sky where it was then: now's, back by the rest of the move
                            const double back = 1 - std::max(between_t, 0.0);
                            sky_shift_x = static_cast<float>(back * smooth.move_x);
                            sky_shift_y = static_cast<float>(back * smooth.move_y);
                        }
                    }
                    ++pictures_shown, ++pictures_in_all;
                }
                static const bool split_on = std::getenv("SPIKEOUT_FRAME_SPLIT") != nullptr;
                const auto draw_from = std::chrono::steady_clock::now();
                const bool new_picture = !between && gpu_frame.number != drawn_number;
                if (new_picture) {
                    if (!gpu_frame.covered) real3d_gpu->render(gpu_frame.scene, texture_copy, textures_version);
                    drawn_number = gpu_frame.number;
                }
                const auto drawn_at = std::chrono::steady_clock::now();
                const auto split_us = [](auto from, auto to) {
                    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(to - from).count());
                };
                if (split_on && new_picture) shared.gpu_draw_us += split_us(draw_from, drawn_at), ++shared.gpu_pictures;
                lap("3D drawn");
                const int extend = real3d_gpu->extend();
                const bool wide = extend > 0 && extend == gpu_frame.extend &&
                                  gpu_frame.bottom_wide.size() == static_cast<std::size_t>(kWidth + 2 * extend) * kHeight;
                if (wide)
                    presenter->present_layers(gpu_frame.bottom_wide, gpu_frame.top_wide, real3d_gpu->display_image(), kWidth,
                                              kHeight, extend, sky_shift_x, sky_shift_y);
                else
                    presenter->present_layers(gpu_frame.bottom, gpu_frame.top, real3d_gpu->display_image(), kWidth, kHeight, 0,
                                              sky_shift_x, sky_shift_y);
                if (split_on && new_picture) shared.gpu_show_us += split_us(drawn_at, std::chrono::steady_clock::now());
                if (smooth_log && smoothing) {
                    const auto presented_at = std::chrono::steady_clock::now();
                    lap("presented");
                    // (SPIKEOUT_SMOOTH_SLOW_MS=N: a pass over N ms printed, 100 if not given)
                    static const double slow_ms = std::getenv("SPIKEOUT_SMOOTH_SLOW_MS") ? std::atof(std::getenv("SPIKEOUT_SMOOTH_SLOW_MS")) : 100;
                    if (std::chrono::duration<double, std::milli>(presented_at - loop_laps.front().second).count() > slow_ms) {
                        std::string steps;
                        char ms[32];
                        for (size_t k = 1; k < loop_laps.size(); ++k) {
                            std::snprintf(ms, sizeof ms, " +%.1f ms", std::chrono::duration<double, std::milli>(
                                                                          loop_laps[k].second - loop_laps[k - 1].second).count());
                            steps += std::string(k > 1 ? ", " : "") + loop_laps[k].first + ms;
                        }
                        std::fprintf(smooth_log_file, "smooth motion: a slow pass (frame %llu): %s\n",
                                     static_cast<unsigned long long>(gpu_frame.number), steps.c_str());
                    }
                    smooth_log_draw += std::chrono::duration<double>(drawn_at - smooth.last_picture).count();
                    smooth_log_present += std::chrono::duration<double>(presented_at - drawn_at).count();
                }
            } else {
                presenter->present(shown, width, height);
            }
            continue;
        }
        if (on_gpu) {
            presenter->present(shown, width, height); // waits for the display (vsync)
            continue;
        }
#endif
        SDL_UpdateTexture(texture, nullptr, shown.data(), width * 4);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        SDL_RenderTexture(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
    }

#ifdef SPIKEOUT_GPU
    if ((settings_changed || window_moved) && !test_run) tools::save_settings(settings_path, settings);
#else
    (void)menu_ready, (void)window_moved;
#endif
    shared.paused = false;
    watchdog.arm(false); // (closing: the boards stop and frames end; not a hang)
    // (an upload going on stopped at once: closing never waits for one; what it was sending stays to go next time.
    // Tests sending at the end, SPIKEOUT_TEST_REPORTS: let finish)
    if (!report_test) net::report::cancel_uploads();
    // (closed in a network game: its numbers and inputs kept to send at the next start, if the player said yes)
    const bool keep_reports = netgame && netgame->running && settings.send_reports >= 1 && (!test_run || report_test);
    if (netgame && netgame->running) tools::history::History::get().game_ended("closed the game");
    if (keep_reports) keep_game_reports();
    if (netgame) parting(), netgame->session().leave();
    stop_games();
    // (still in an arcade link room (not started: a started game asks "Leave the game?" first, direct_end): left as the
    // window closes, the others told at once; its lobby thread joined first. In 0.2.0-alpha it wasn't: that thread, done
    // but never joined, ended the program as it was destroyed (std::terminate), every such close reported as a crash)
    if (direct_worker.joinable()) direct_worker.join(); // (its lobby answer first, some seconds at most)
    direct_lobby.reset();
    if (direct_room) direct_room->leave();
    shared.direct = nullptr;
    direct_room.reset();
    if (keep_reports) {
        shared.net_rec.close();
        std::lock_guard guard(shared.recordings_lock);
        for (const std::string& r : shared.game_recordings) tools::problems::keep_inputs(report_folder, r);
        if (report_test) report_sender.send(report_folder, [](const std::string& what, const std::string& body, const std::string& type) {
            const net::report::Sent s = net::report::upload(what, body, type, net::kVersion);
            std::printf("reports: %s %s\n", what.c_str(), s.ok ? "sent" : s.error.c_str());
            return s.ok;
        }); // (tests: sent before the window closes; the sender's thread joined as it goes)
    }
    if (!shared.spectating) keep_seat(); // (a network game: only this player's board is ours to keep; a spectator's: none)
    if (!test_run && !shared.netplay) save_nvram(data_folder, shared, boards); // (a network game's boards aren't ours to keep)
    netgame.reset();
    browser.reset();
    direct_browser.reset(); // (the arcade link rooms' list: as network play's, open until the window closes)
    sound.reset();
    mic_test.release(), voice_chat.release(), voice_tap.release(); // (their streams, before SDL_Quit frees them itself)
    for (SDL_Gamepad* pad : gamepads) SDL_CloseGamepad(pad);
#ifdef SPIKEOUT_GPU
    if (presenter) presenter->overlay = nullptr, presenter->presented = nullptr; // (none without a GPU: SDL's renderer)
    menu.shutdown();
    real3d_gpu.reset(); // before the device, and all before the window
    presenter.reset();
    gpu_device.reset();
    external.close();
#endif
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    std::printf("spikeout: closed normally\n");
    // The in-game update: started again as the downloaded version (it waited for; any failure put back, and this
    // version started again saying so), or as the version before.
    if (install_place && update_exit == UpdateExit::restart && update_download.stage() == net::install::Download::Stage::ready) {
        std::printf("spikeout: restarting as version %s\n", update_download.release().version.c_str());
        tools::report::end_log(); // (the new version's log is spikeout.log; a failure is said in this version's next log)
        const std::string why = net::install::restart_into(*install_place, update_download.staged(), net::kVersion,
                                                           update_download.release().version, pass_on);
        std::printf(why.empty() ? "spikeout: version %s started\n" : "spikeout: version %s didn't start\n",
                    update_download.release().version.c_str());
    } else if (install_place && update_exit == UpdateExit::go_back) {
        std::printf("spikeout: going back to the version before\n");
        tools::report::end_log();
        if (const std::string why = net::install::go_back(*install_place, pass_on); !why.empty())
            std::printf("spikeout: couldn't go back: %s\n", why.c_str());
    } else {
        start_went_well();
    }
    std::fflush(stdout);
    return 0;
}
