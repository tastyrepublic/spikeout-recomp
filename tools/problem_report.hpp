// Problems noticed by the game itself (the owner's choice, 2026-11-11: "auto collect their network play data to improve
// and find bugs"), part 1: when something goes wrong in network play, what is needed to find out why is saved there and
// then, locked to the project owner's key (tools/report_lock.hpp), in the data folder's saves/:
//   problem-<time>-<kind>.zip.locked   (gamerun --unlock FILE --report-key KEY gives the zip back)
// Kinds: desync (this machine's boards differ from another's), node (a made packet differs from its real one: one board a
// PC), hang (the game stood still kHangSeconds), stall (a frame over kStallMs late), crash (the run before crashed),
// startup (the start stood still: Watchdog::set_step), hang-alone (a hang in a game alone, no network game), join (a
// joiner or spectator still catching up after 20 s: tools/net_frame.hpp CatchUp::on_stuck, what holds it), slow (a minute
// under 90% of the arcade's speed), watching (this PC put out of play, too slow for the room), watching-stuck (still so
// 30 s on).
// In the zip: problem.txt (what, when, the counts), the log's last lines, the newest network game's recording
// (saves/net-game-*.inputs and .state), and for a hang every thread's stack (hang-stacks.txt; Windows: hang.dmp too).
// Report a problem takes the newest few in (tools::report::make_report); part 2 sends them by itself if the player
// allows it.
//
// Never on the game thread's time: note() only queues (a lock and a push); a thread of its own packs, locks and writes.
// How many: tools/problem_limits.hpp; the newest kKeep kept. In each too: history.txt, the game every ten seconds and every
// change of how it ran (tools/game_history.hpp).
#pragma once

#include "game_history.hpp"
#include "net/event_log.hpp"
#include "player_report.hpp"
#include "problem_limits.hpp"
#include "report_lock.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h> // (every thread listed, for a hang's stacks)
#else
#include <csignal>
#include <cstdlib>
#include <execinfo.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tools::problems {

constexpr int kHangSeconds = 10;
constexpr int64_t kStallMs = 1000;
constexpr std::size_t kKeep = 12;
constexpr std::size_t kMostSent = 24u << 20; // (a bundle the lobby takes: lobby/src/index.js LOCKED)

// What problem.txt says besides the kind: a line each.
struct Note {
    std::string kind, detail;
    uint64_t frame = 0;
    std::string stacks;                  // (a hang: every thread's, or the stuck one's)
    std::vector<uint8_t> dump;           // (a hang on Windows: a minidump)
    std::vector<std::pair<std::string, std::string>> files; // (more, already read: a crash's report)
};

// The newest "every board's state" of a join in this game (the host's, packed as it sends it a joiner; a joiner's, as it
// came), kept in memory (~10 MB) for the bundles: a replay starts there (gamerun --load-state with the recording's
// inputs), seconds before a problem instead of at the game's frame 3. Empty frame/bytes: forgotten (the game left).
namespace detail {
struct KeptState {
    std::mutex lock;
    uint64_t frame = 0;
    std::string packed;
};
inline KeptState& kept_state() {
    static KeptState* k = new KeptState; // (never destroyed: written from network threads)
    return *k;
}
} // namespace detail
inline void keep_join_state(uint64_t frame, std::span<const uint8_t> packed) {
    detail::KeptState& k = detail::kept_state();
    std::string bytes(packed.begin(), packed.end());
    std::lock_guard guard(k.lock);
    k.frame = frame, k.packed = std::move(bytes);
}

// The kind in a bundle's name, "problem-<date>-<time>-<kind>.zip.locked" (a "-after" as its kind).
inline std::string kind_of(const std::string& name) {
    std::string kind = name.substr(0, name.find(".zip"));
    for (int dashes = 0; dashes < 3; ++dashes) {
        const auto at = kind.find('-');
        if (at == std::string::npos) return {};
        kind.erase(0, at + 1);
    }
    if (kind.ends_with("-after")) kind.resize(kind.size() - 6);
    return kind;
}

class Saver {
public:
    // `folder`: the data folder (with its slash); `about`: the version and what the window knows; `counts`: the game's
    // counts now (rollbacks, delay, ...), asked for on the saving thread.
    void start(const std::string& folder, std::string about, std::function<std::string()> counts) {
        folder_ = folder, about_ = std::move(about), counts_ = std::move(counts);
        if (!lock::owner_key()) return; // (no key built in: nothing could be locked, so nothing is kept)
        thread_ = std::thread([this] {
            report::name_thread("the problem saver");
            run();
        });
    }
    ~Saver() {
        {
            std::lock_guard guard(lock_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    // From any thread, cheap: a problem to save (dropped past the Limits).
    void note(Note n) {
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard guard(lock_);
            if (!thread_.joinable() || !limits_.take(n.kind, now)) return;
            queue_.push_back(std::move(n));
        }
        wake_.notify_all();
    }
    void note(const std::string& kind, const std::string& detail, uint64_t frame = 0) { note(Note{kind, detail, frame, {}, {}, {}}); }
    // The game left (or the program ending): the bundles waiting to be saved again after a problem (kAfter) saved now,
    // the recording then complete.
    void game_over() {
        {
            std::lock_guard guard(lock_);
            for (auto& [due, n] : later_) queue_.push_back(std::move(n));
            later_.clear();
        }
        wake_.notify_all();
    }
    // How many of each kind were noticed this run (the stats line, part 2).
    std::map<std::string, int> counts_by_kind() const {
        std::lock_guard guard(lock_);
        return seen_;
    }
    // Noticed and not saved (the Limits), by kind.
    std::map<std::string, int> dropped_by_kind() const {
        std::lock_guard guard(lock_);
        return limits_.dropped();
    }

private:
    // A room standing still, out of step or showing the game's error: the bundle saved again kAfter later (or when the
    // game is left first), "<kind>-after", with the recording and timeline since, to see how the room went on (issue
    // 22's: every PC's bundle ended mid-freeze).
    static constexpr int kAfter = 60;
    static bool saved_again(const std::string& kind) {
        return kind == "hang" || kind == "hang-alone" || kind == "stall" || kind == "desync" || kind == "comm-error";
    }
    void run() {
        for (;;) {
            Note n;
            {
                std::unique_lock guard(lock_);
                for (;;) {
                    if (stop_) // (the program ending: what waits saved now)
                        for (auto& [due, l] : later_) queue_.push_back(std::move(l));
                    if (stop_) later_.clear();
                    const auto now = std::chrono::steady_clock::now();
                    for (auto it = later_.begin(); it != later_.end();)
                        if (it->first <= now) queue_.push_back(std::move(it->second)), it = later_.erase(it);
                        else ++it;
                    if (stop_ || !queue_.empty()) break;
                    if (later_.empty()) wake_.wait(guard);
                    else wake_.wait_until(guard, std::min_element(later_.begin(), later_.end(), [](const auto& a, const auto& b) { return a.first < b.first; })->first);
                }
                if (queue_.empty()) return;
                n = std::move(queue_.front());
                queue_.pop_front();
                ++seen_[n.kind];
                if (saved_again(n.kind) &&
                    std::none_of(later_.begin(), later_.end(), [&](const auto& l) { return l.second.kind == n.kind + "-after"; }))
                    later_.push_back({std::chrono::steady_clock::now() + std::chrono::seconds(kAfter),
                                      Note{n.kind + "-after", "the " + n.kind + " at frame " + std::to_string(n.frame) +
                                                                  ": the game's recording and timeline since (" + n.detail + ")",
                                           n.frame, {}, {}, {}}});
            }
            save(n);
        }
    }
    void save(const Note& n) {
        namespace fs = std::filesystem;
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(200)); // (the log's thread: the lines up to now in)
        std::string text = "Spikeout problem: " + n.kind + "\n" + n.detail + "\nframe " + std::to_string(n.frame) + "\nat " +
                           report::detail::clock_text() + "\n\n" + about_;
        // (the graphics card: known only once the window has opened it, after `about` was made)
        if (about_.find("system: GPU ") == std::string::npos) text += report::gpu_line();
        if (counts_) text += "\n" + counts_();
        std::vector<std::pair<std::string, std::string>> files;
        files.push_back({"problem.txt", report::detail::scrubbed(text)});
        std::string lines;
        for (const std::string& line : report::last_lines()) lines += line + "\n";
        files.push_back({"log-last-lines.txt", report::detail::scrubbed(lines)});
        if (!n.stacks.empty()) files.push_back({"hang-stacks.txt", n.stacks});
        if (const std::string h = history::History::get().text(); !h.empty()) files.push_back({"history.txt", report::detail::scrubbed(h)});
        // (the network's last minutes, when each player's inputs came: net/event_log.hpp; gamerun --net-arrivals)
        if (const std::string ev = net::events::text(); !ev.empty()) files.push_back({"net-events.txt", report::detail::scrubbed(ev)});
        if (!n.dump.empty()) files.push_back({"hang.dmp", std::string(n.dump.begin(), n.dump.end())});
        for (const auto& f : n.files) files.push_back(f);
        // (the newest network game's recording: the state from its start, the inputs up to now)
        std::error_code ec;
        fs::path newest;
        for (const auto& f : fs::directory_iterator(report::detail::utf8(folder_ + "saves/"), ec)) {
            const std::string name = f.path().filename().string();
            if (name.rfind("net-game-", 0) == 0 && f.path().extension() == ".inputs" && (newest.empty() || name > newest.filename().string()))
                newest = f.path();
        }
        if (!newest.empty()) {
            fs::path state = newest, timeline = newest;
            state.replace_extension(".state");
            timeline.replace_extension(".events"); // (the whole game's network timeline, beside the last minutes' net-events.txt)
            std::fflush(nullptr);
            for (const fs::path& p : {newest, state, timeline})
                if (fs::exists(p, ec)) files.push_back({p.filename().string(), report::detail::read_all(p)});
        }
        { // (the newest join's state: a replay from there)
            detail::KeptState& k = detail::kept_state();
            std::lock_guard guard(k.lock);
            if (!k.packed.empty()) files.push_back({"join-state-" + std::to_string(k.frame) + ".state", k.packed});
        }
        fit(files, kMostSent - (256u << 10));
        // (zipped, then locked whole: the recording's state holds pieces of the ROM, the dump this computer's memory)
        const std::string base = "problem-" + report::detail::stamp() + "-" + n.kind;
        const fs::path zip = report::detail::utf8(folder_ + "saves/" + base + ".zip");
        fs::create_directories(zip.parent_path(), ec);
        if (!report::detail::write_zip(zip, files)) return;
        const std::string bytes = report::detail::read_all(zip);
        fs::remove(zip, ec);
        const auto owner = lock::owner_key();
        const std::vector<uint8_t> locked = owner ? lock::seal(std::vector<uint8_t>(bytes.begin(), bytes.end()), *owner) : std::vector<uint8_t>{};
        if (locked.empty()) return;
        const std::string path = folder_ + "saves/" + base + ".zip.locked";
        if (std::FILE* f = report::detail::open(path, "wb")) {
            std::fwrite(locked.data(), 1, locked.size(), f);
            std::fclose(f);
            std::printf("problem: %s saved (%s; %zu KB, locked: Report a problem takes it in)\n", base.c_str(), n.detail.c_str(),
                        locked.size() / 1024);
        }
        prune();
    }
    // (the newest kKeep; those sent already go first, then the kinds that say less)
    void prune() {
        namespace fs = std::filesystem;
        std::vector<fs::path> all;
        std::error_code ec;
        for (const auto& f : fs::directory_iterator(report::detail::utf8(folder_ + "saves/"), ec))
            if (f.path().filename().string().rfind("problem-", 0) == 0) all.push_back(f.path());
        const std::string sent = report::detail::read_all(report::detail::utf8(folder_ + "saves/sent.txt"));
        auto rank = [&](const fs::path& f) {
            const std::string name = f.filename().string();
            return sent.find(name + "\n") != std::string::npos ? 0 : important(kind_of(name)) ? 2 : 1;
        };
        std::sort(all.begin(), all.end(), [&](const fs::path& a, const fs::path& b) { return std::pair(rank(a), a) < std::pair(rank(b), b); });
        while (all.size() > kKeep) fs::remove(all.front(), ec), all.erase(all.begin());
    }

    std::string folder_, about_;
    std::function<std::string()> counts_;
    mutable std::mutex lock_;
    std::condition_variable wake_;
    std::deque<Note> queue_;
    std::vector<std::pair<std::chrono::steady_clock::time_point, Note>> later_; // (saved again: kAfter)
    Limits limits_;
    std::map<std::string, int> seen_;
    bool stop_ = false;
    std::thread thread_;
};

// The newest problem bundles in the data folder's saves/ (Report a problem's zip takes these in).
inline std::vector<std::filesystem::path> newest(const std::string& folder, std::size_t most) {
    namespace fs = std::filesystem;
    std::vector<fs::path> all;
    std::error_code ec;
    for (const auto& f : fs::directory_iterator(report::detail::utf8(folder + "saves/"), ec)) {
        const std::string name = f.path().filename().string();
        if (name.rfind("problem-", 0) == 0 && name.size() > 11 && name.substr(name.size() - 11) == ".zip.locked") all.push_back(f.path());
    }
    std::sort(all.rbegin(), all.rend());
    if (all.size() > most) all.resize(most);
    return all;
}

// ---- A hang: the game standing still ----
// The game thread beats (each frame it finishes); a watchdog thread looks once a second while `armed` (a game going on,
// or the start), and when no beat came for its limit (kHangSeconds in a game), takes the stuck thread's stack, every
// other thread's (a hang is usually one thread waiting for another), and on Windows a minidump, and notes a hang. Once
// per hang: armed again when it beats again. During the start (set_step: what it is doing, the limit longer) the notes
// are "startup" ones instead (issue 16: a first start standing still, nothing kept to say where).
class Watchdog {
public:
    // On the game thread, each frame it finishes: a beat, and this thread the one to look at (the shown board's: it
    // changes when another board is watched).
    void beat_here() {
        if (std::this_thread::get_id() != watched_id_.load()) watch_this_thread();
        beat();
    }
    void watch_this_thread() {
        std::lock_guard guard(thread_lock_);
        watched_id_ = std::this_thread::get_id();
#ifdef _WIN32
        HANDLE h = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        if (thread_) CloseHandle(thread_);
        thread_ = h;
        thread_sys_ = GetCurrentThreadId();
#else
        thread_ = pthread_self();
        have_thread_ = true;
        thread_sys_ = report::detail::system_thread_id();
#endif
    }
    void beat() { beats_.fetch_add(1, std::memory_order_relaxed); }
    void arm(bool on) { armed_ = on; }
    // A game alone (no network game): its hangs noted as "hang-alone" (sent only with the player's yes to every problem).
    void set_alone(bool alone) { alone_ = alone; }
    // The start: what it is doing now (a literal; nullptr once the game runs) and how long it may stand still.
    void set_step(const char* step, int seconds = kHangSeconds) {
        step_ = step, limit_ = seconds;
        beat();
    }
    void start(Saver& saver, std::function<uint64_t()> frame) {
        saver_ = &saver, frame_ = std::move(frame);
#ifndef _WIN32
        struct sigaction sa {};
        sa.sa_handler = [](int) { // (on the thread asked: its stack's return addresses, read by the watchdog)
            caught().n = backtrace(caught().frames, 64);
            caught().done.store(true);
        };
        sa.sa_flags = SA_RESTART; // (a thread waiting in the system goes on waiting after it)
        sigemptyset(&sa.sa_mask);
        sigaction(SIGUSR2, &sa, nullptr);
        void* warm[2];
        backtrace(warm, 2); // (its first call loads what it needs: not in a signal handler)
#endif
        thread_run_ = std::thread([this] {
            report::name_thread("the hang watchdog");
            run();
        });
    }
    ~Watchdog() {
        stop_ = true;
        if (thread_run_.joinable()) thread_run_.join();
#ifdef _WIN32
        if (thread_) CloseHandle(thread_);
#endif
    }

private:
    static constexpr int kFrames = 48;
#ifndef _WIN32
    struct Caught {
        void* frames[64];
        int n = 0;
        std::atomic<bool> done{false};
    };
    static Caught& caught() {
        static Caught c;
        return c;
    }
#endif
    void run() {
        uint64_t last = beats_.load();
        int still = 0;
        bool told = false;
        while (!stop_) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const uint64_t now = beats_.load();
            if (now != last || !armed_) {
                last = now, still = 0, told = false;
                continue;
            }
            if (++still < limit_.load() || told) continue;
            told = true;
            Note n;
            const char* step = step_.load();
            const std::string what = step ? "the start stood still " + std::to_string(still) + " s: " + step
                                          : "the game stood still " + std::to_string(still) + " s (no frame finished)";
            n.kind = step ? "startup" : alone_ ? "hang-alone" : "hang";
            n.detail = what;
            n.frame = frame_ ? frame_() : 0;
            n.stacks = stuck_stack() + "\n\n" + other_stacks();
#ifdef _WIN32
            n.dump = minidump();
#endif
            std::printf("problem: %s\n", what.c_str());
            saver_->note(std::move(n));
        }
    }
    static std::string heading(const char* what, uint64_t id) {
        const std::string name = report::thread_name_of(id);
        return std::string(what) + " (thread " + std::to_string(id) + (name.empty() ? "" : ", " + name) + ")";
    }
#ifdef _WIN32
    // A thread's return addresses: stopped, its stack walked into `out` (nothing allocated meanwhile: it may hold the
    // heap's lock), let go. Returns how many, -1 if it couldn't be stopped.
    static int walk(HANDLE thread, DWORD64 (&out)[kFrames]) {
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) return -1;
        CONTEXT c{};
        c.ContextFlags = CONTEXT_FULL;
        int n = 0;
        if (GetThreadContext(thread, &c))
            while (n < kFrames && c.Rip) { // (as the crash report walks it)
                out[n++] = c.Rip;
                DWORD64 base = 0;
                PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
                if (!fn) { // (a leaf: its return address on top of the stack; read with care, it may be anything)
                    DWORD64 next = 0;
                    SIZE_T got = 0;
                    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(c.Rsp), &next, sizeof next, &got)) break;
                    c.Rip = next;
                    c.Rsp += 8;
                } else {
                    void* data = nullptr;
                    DWORD64 frame = 0;
                    RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &data, &frame, nullptr);
                }
            }
        ResumeThread(thread);
        return n;
    }
    static std::string lines(const DWORD64* frames, int n) {
        std::string out;
        for (int i = 0; i < n; ++i) out += "\n  " + report::detail::module_at(frames[i]);
        return out;
    }
    std::string stuck_stack() {
        std::lock_guard guard(thread_lock_);
        if (!thread_) return "(the game thread not known)";
        DWORD64 frames[kFrames];
        const int n = walk(thread_, frames);
        if (n < 0) return "(the game thread couldn't be stopped to look)";
        return heading(step_.load() ? "the stuck thread's stack" : "the game thread's stack", thread_sys_) + ":" + lines(frames, n);
    }
    // Every other thread's (not this one's, not the stuck one's again).
    std::string other_stacks() {
        std::vector<DWORD> ids;
        const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return "(the other threads couldn't be listed)";
        THREADENTRY32 te{};
        te.dwSize = sizeof te;
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == pid && te.th32ThreadID != me && te.th32ThreadID != thread_sys_) ids.push_back(te.th32ThreadID);
        CloseHandle(snap);
        std::string out = "the other threads (" + std::to_string(ids.size()) + "):";
        for (const DWORD id : ids) {
            const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
            if (!h) continue;
            DWORD64 frames[kFrames];
            const int n = walk(h, frames);
            CloseHandle(h);
            out += "\n\n" + heading("a thread", id) + ":" + (n < 0 ? std::string("\n  (couldn't be stopped to look)") : lines(frames, n));
        }
        return out;
    }
    static std::vector<uint8_t> minidump() { // (every thread's stack: through a temporary file)
        wchar_t dir[MAX_PATH], name[MAX_PATH];
        if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"spk", 0, name)) return {};
        std::vector<uint8_t> out;
        const HANDLE file = CreateFileW(name, GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            if (MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpWithThreadInfo, nullptr, nullptr, nullptr)) {
                const DWORD size = GetFileSize(file, nullptr);
                if (size != INVALID_FILE_SIZE && size < (64u << 20)) {
                    out.resize(size);
                    DWORD got = 0;
                    SetFilePointer(file, 0, nullptr, FILE_BEGIN);
                    if (!ReadFile(file, out.data(), size, &got, nullptr) || got != size) out.clear();
                }
            }
            CloseHandle(file);
        }
        DeleteFileW(name);
        return out;
    }
    HANDLE thread_ = nullptr;
    DWORD thread_sys_ = 0;
#else
    // A thread asked for its stack (SIGUSR2: the handler above takes it there, one thread at a time).
    template <class Send>
    static std::string ask(Send send) {
        caught().done = false;
        if (!send()) return "\n  (couldn't be asked)";
        for (int i = 0; i < 100 && !caught().done.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!caught().done.load()) return "\n  (didn't answer: stuck where signals wait)";
        std::string where;
        if (char** names = backtrace_symbols(caught().frames, caught().n)) {
            for (int i = 0; i < caught().n; ++i) where += std::string("\n  ") + names[i];
            std::free(names);
        }
        return where;
    }
    std::string stuck_stack() {
        std::lock_guard guard(thread_lock_);
        if (!have_thread_) return "(the game thread not known)";
        const pthread_t target = thread_;
        return heading(step_.load() ? "the stuck thread's stack" : "the game thread's stack", thread_sys_) + ":" +
               ask([target] { return pthread_kill(target, SIGUSR2) == 0; });
    }
    std::string other_stacks() {
#ifdef __linux__
        std::vector<uint64_t> ids;
        const uint64_t me = report::detail::system_thread_id();
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator("/proc/self/task", ec)) {
            const uint64_t id = std::strtoull(e.path().filename().string().c_str(), nullptr, 10);
            if (id && id != me && id != thread_sys_) ids.push_back(id);
        }
        std::string out = "the other threads (" + std::to_string(ids.size()) + "):";
        for (const uint64_t id : ids)
            out += "\n\n" + heading("a thread", id) + ":" +
                   ask([id] { return ::syscall(SYS_tgkill, ::getpid(), static_cast<pid_t>(id), SIGUSR2) == 0; });
        return out;
#else
        return "(the other threads: not on this system)";
#endif
    }
    pthread_t thread_{};
    bool have_thread_ = false;
    uint64_t thread_sys_ = 0;
#endif
    std::mutex thread_lock_;
    std::atomic<std::thread::id> watched_id_{};
    std::atomic<uint64_t> beats_{0};
    std::atomic<bool> armed_{false}, stop_{false}, alone_{false};
    std::atomic<const char*> step_{nullptr};
    std::atomic<int> limit_{kHangSeconds};
    Saver* saver_ = nullptr;
    std::function<uint64_t()> frame_;
    std::thread thread_run_;
};

// ---- Part 2: sent by the game itself, when the player allows it (settings.ini send_reports = 1) ----
// After each network game its numbers (a line of JSON, stats()) wait in saves/outbox/; send() takes them and the problem
// bundles not sent yet (saves/sent.txt lists those sent) to the lobby (net::report::upload), on a thread of its own, only
// between games (never while one runs: the game waits on nothing, the line holds only the game's datagrams).

// A string in JSON.
inline std::string json_text(const std::string& s) {
    std::string out = "\"";
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') out += '\\', out += ch;
        else if (c == '\n') out += "\\n";
        else if (c < 0x20) {
            char u[8];
            std::snprintf(u, sizeof u, "\\u%04x", c);
            out += u;
        } else out += ch;
    }
    return out + "\"";
}

// No more than 50 waiting in the outbox: the oldest go.
inline void trim_outbox(const std::string& folder) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> all;
    for (const auto& e : fs::directory_iterator(report::detail::utf8(folder + "saves/outbox/"), ec)) all.push_back(e.path());
    std::sort(all.begin(), all.end());
    while (all.size() > 50) fs::remove(all.front(), ec), all.erase(all.begin());
}

// A game's numbers kept to send: `json` an object's text (no addresses, no names: what the game measured).
inline void keep_stats(const std::string& folder, const std::string& json, const std::string& what = "stats") {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(report::detail::utf8(folder + "saves/outbox/"), ec);
    const std::string path = folder + "saves/outbox/" + what + "-" + report::detail::stamp() + ".json";
    if (std::FILE* f = report::detail::open(path, "wb")) {
        std::fwrite(json.data(), 1, json.size(), f);
        std::fclose(f);
    }
    trim_outbox(folder);
}

// A game played alone, its numbers so far (tools/solo_report.hpp): the same file written again as it goes on, put in
// place whole (the sender may be reading the outbox).
inline void keep_solo(const std::string& folder, const std::string& session, const std::string& json) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(report::detail::utf8(folder + "saves/outbox/"), ec);
    const std::string path = folder + "saves/outbox/solo-" + session + ".json", half = folder + "saves/solo.tmp";
    std::FILE* f = report::detail::open(half, "wb");
    if (!f) return;
    const bool whole = std::fwrite(json.data(), 1, json.size(), f) == json.size();
    if (std::fclose(f) == 0 && whole) fs::rename(report::detail::utf8(half), report::detail::utf8(path), ec);
    trim_outbox(folder);
}

// A game's inputs kept to send (the owner, 2026-11-11: real players' presses for smarter rollback guesses,
// tools/guess-study.cpp): `inputs_path` a recording's NAME.inputs (tools/net_record.hpp: every seat's buttons, frame by
// frame; no state, no names), locked to the owner's key, waiting in saves/outbox/ as inputs-<time>.locked. Only what
// its seats pressed: a few MB at most (4 bytes a seat a frame).
inline void keep_inputs(const std::string& folder, const std::string& inputs_path) {
    namespace fs = std::filesystem;
    const auto owner = lock::owner_key();
    if (!owner) return;
    const std::string bytes = report::detail::read_all(report::detail::utf8(inputs_path));
    if (bytes.size() < 32 || bytes.size() > (8u << 20)) return;
    const std::vector<uint8_t> locked = lock::seal(std::vector<uint8_t>(bytes.begin(), bytes.end()), *owner);
    if (locked.empty()) return;
    std::error_code ec;
    fs::create_directories(report::detail::utf8(folder + "saves/outbox/"), ec);
    const std::string name = fs::path(report::detail::utf8(inputs_path)).stem().string(); // (net-game-<time>)
    if (std::FILE* f = report::detail::open(folder + "saves/outbox/inputs-" + name + ".locked", "wb")) {
        std::fwrite(locked.data(), 1, locked.size(), f);
        std::fclose(f);
    }
}

// A pad's layout as its player set it (the window's pad_layout_json) kept to send, as a game's numbers are: in
// saves/outbox/pad-<guid>.json (the newest choice for that pad), once for each choice (saves/pads-sent.txt: each pad and
// its choice's hash, kept as it's queued).
inline void keep_pad(const std::string& folder, const std::string& guid, const std::string& json) {
    namespace fs = std::filesystem;
    uint64_t h = 1469598103934665603ull; // (FNV-1a)
    for (const char c : json) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    const std::string mark = guid + " " + std::to_string(h) + "\n";
    const std::string list = folder + "saves/pads-sent.txt";
    if (report::detail::read_all(report::detail::utf8(list)).find(mark) != std::string::npos) return;
    std::error_code ec;
    fs::create_directories(report::detail::utf8(folder + "saves/outbox/"), ec);
    if (std::FILE* f = report::detail::open(folder + "saves/outbox/pad-" + guid + ".json", "wb")) {
        std::fwrite(json.data(), 1, json.size(), f);
        std::fclose(f);
    }
    if (std::FILE* f = report::detail::open(list, "ab")) {
        std::fwrite(mark.data(), 1, mark.size(), f);
        std::fclose(f);
    }
}

class Sender {
public:
    // Sends what waits (`upload`: net::report::upload, or a test's), unless sending already; returns at once. `may_go`
    // asked before each file: false (a network game started meanwhile), the rest waits for the next time. `everything`:
    // the player said yes to any problem (settings send_reports 2 and 3); else network play's only (1: preview4's question), the
    // start's and a game alone's (kinds startup, hang-alone) kept here, for Report a problem.
    void send(const std::string& folder, std::function<bool(const std::string& what, const std::string& body, const std::string& type)> upload,
              std::function<bool()> may_go = {}, bool everything = true) {
        if (busy_.exchange(true)) return;
        if (thread_.joinable()) thread_.join();
        thread_ = std::thread([this, folder, upload = std::move(upload), may_go = std::move(may_go), everything] {
            report::name_thread("the report sender");
            run(folder, upload, may_go, everything);
            busy_ = false;
        });
    }
    ~Sender() {
        if (thread_.joinable()) thread_.join();
    }

private:
    static void run(const std::string& folder, const std::function<bool(const std::string&, const std::string&, const std::string&)>& upload,
                    const std::function<bool()>& may_go, bool everything) {
        auto go = [&] { return !may_go || may_go(); };
        namespace fs = std::filesystem;
        std::error_code ec;
        int stats = 0, inputs = 0, bundles = 0;
        std::vector<fs::path> waiting;
        for (const auto& e : fs::directory_iterator(report::detail::utf8(folder + "saves/outbox/"), ec)) waiting.push_back(e.path());
        std::sort(waiting.begin(), waiting.end());
        for (const fs::path& p : waiting) { // (stats-*.json a game's numbers, history-*.json its history, solo-*.json a game played alone, pad-*.json a pad's layout, inputs-*.locked its seats' presses)
            if (!go()) return;
            const bool presses = p.filename().string().rfind("inputs-", 0) == 0;
            if (!upload(presses ? "inputs" : "stats", report::detail::read_all(p), presses ? "application/octet-stream" : "application/json"))
                return; // (no connection: next time)
            fs::remove(p, ec), ++(presses ? inputs : stats);
        }
        const std::string list = folder + "saves/sent.txt";
        std::string sent = report::detail::read_all(report::detail::utf8(list));
        std::vector<fs::path> bundle = newest(folder, kKeep); // (the newest first, the kinds that say most before the rest)
        std::stable_partition(bundle.begin(), bundle.end(), [](const fs::path& p) { return important(kind_of(p.filename().string())); });
        for (const fs::path& p : bundle) {
            const std::string name = p.filename().string();
            if (sent.find(name + "\n") != std::string::npos) continue;
            if (!everything && (name.find("-startup.") != std::string::npos || name.find("-hang-alone.") != std::string::npos)) continue;
            if (!go()) break;
            // (one saved before they were cut to fit: locked, so it can't be now; said once a run, never read again)
            if (const auto size = fs::file_size(p, ec); !ec && size > kMostSent) {
                static std::set<std::string> told; // (the sender's thread alone: one at a time, busy_)
                if (told.insert(name).second) std::printf("reports: %s not sent: too big (%llu KB)\n", name.c_str(), static_cast<unsigned long long>(size / 1024));
                continue;
            }
            const std::string bytes = report::detail::read_all(p);
            if (bytes.empty()) {
                std::printf("reports: %s not sent: it can't be read\n", name.c_str());
                continue;
            }
            if (!upload("problem", bytes, "application/octet-stream")) break;
            sent += name + "\n", ++bundles;
            if (std::FILE* f = report::detail::open(list, "ab")) {
                std::fprintf(f, "%s\n", name.c_str());
                std::fclose(f);
            }
        }
        if (stats || inputs || bundles)
            std::printf("reports: sent %d games' numbers, %d games' inputs and %d problem bundles to the project\n", stats, inputs, bundles);
    }
    std::atomic<bool> busy_{false};
    std::thread thread_;
};

} // namespace tools::problems
