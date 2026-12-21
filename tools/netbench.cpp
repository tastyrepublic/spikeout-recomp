// netbench: the network sessions alone, several in this one process, each machine on its own simulated line
// (src/net/test_line.hpp), to judge sending by what players would feel (docs/sending.md, "How to test it"): how much
// later than the line's own distance each machine's buttons arrive at the others while big transfers go (backups, a
// board's state), and how much of the line those transfers get. No game: each "machine" sends a frame's buttons every
// 1/60 s, as a game would, and the transfers as the one-board code sends them.
//
//   netbench [--seats N] [--seconds S] [--line SEAT:SPEC]... [--backups SEAT:KB[@FRAMES]]... [--board SEAT:KB@S]...
//            [--name TEXT] [--quiet]
//
// --line SEAT:SPEC   that seat's line (SEAT a number from 1, or "all"), SPEC as SPIKEOUT_TEST_LINE's: up=KB/s,
//                    upqueue=MS, upsteps=KB@S;KB@S, cross=KB/s, greedy=MS, down=KB/s, downqueue=MS, downsteps=..., out=MS, outsteps=MS@S;MS@S,
//                    in=MS, jitter=MS, spike=MS@S, loss=%, burst=%@N, bunch=MS. Later ones add to earlier ones.
// --backups SEAT:KB  that seat sends a backup of KB to every other seat whenever the last is through (one board's
//                    steady upload), at most every FRAMES frames (default 1).
// --board SEAT:KB@S  at S seconds that seat sends a board's state of KB to every other seat (a step aside, a leave).
//
// --sent             prints what every machine together sent each second (KB), and the backups come in it.
// --sent-most KB@FROM-TO  fails if more than KB a second was sent in any of those seconds (a way gone dead, the line's
//                    cut= or mtu=: src/net/test_line.hpp; nothing that comes, so it must slow down).
// --back SEAT@S:MS   fails unless a backup from that seat reached every other within MS of second S (the way back).
// --only-sent        judges these alone (with a way cut the buttons go around through another seat, later).
//
// Judged (docs/sending.md): each seat's buttons at each other seat no more than a frame later than their quickest
// at the 99th percentile and two frames at most, and a seat's transfers given at least 70% of its upload's speed
// (when one is set and they're sending all the time). Prints one line per pair, then PASS or FAIL; the exit code 0 or 1.
#include "net/event_log.hpp"
#include "net/session.hpp"
#include "net/test_line.hpp"
#include "net/udp.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
constexpr double kFrameMs = 1000.0 / 60;

struct BulkPlan {
    double kb = 0;
    int every = 1;
};
struct BoardPlan {
    int seat = 0;
    double kb = 0, at_s = 0;
};

struct Machine;

// What every machine saw, under one lock (the sessions' threads call in).
struct Book {
    std::mutex lock;
    // [sender][frame]: when its buttons were set
    std::vector<std::vector<Clock::time_point>> sent;
    // [sender][receiver]: each frame's time from set to arrival (ms)
    std::vector<std::vector<std::vector<double>>> trip;
    // [sender][receiver]: backup bytes come, and when the first was sent / the last came
    std::vector<std::vector<uint64_t>> backup_bytes;
    std::vector<std::vector<Clock::time_point>> backup_last;
    std::vector<Clock::time_point> backup_first;
    struct Come { int from, at; Clock::time_point when; std::size_t bytes; };
    std::vector<Come> backup_come;
    std::vector<std::vector<double>> backup_s; // [sender]: each backup's time from sent to come (s)
    // boards: (sender, receiver) -> ms from sent to come
    std::map<std::pair<int, int>, double> board_ms;
    std::vector<Clock::time_point> board_sent;
};

struct Machine {
    int seat = 0;
    std::unique_ptr<net::Session> session;
    std::atomic<bool> started{false};
};

std::vector<uint8_t> random_bytes(std::size_t n, uint32_t seed) {
    std::vector<uint8_t> out(n);
    std::minstd_rand r(seed);
    for (auto& b : out) b = static_cast<uint8_t>(r() >> 7);
    return out;
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const std::size_t i = std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
    return v[i];
}

} // namespace

int main(int argc, char** argv) {
    int seats = 2;
    double seconds = 20;
    std::vector<net::TestLine> lines(4);
    std::vector<BulkPlan> bulk(4);
    std::vector<BoardPlan> boards;
    std::string name;
    bool quiet = false;
    double late_p99 = -1, late_most = -1; // (--late: ms allowed; default a frame and two, plus the lines' own jitter)
    double backup_slack = 1; // (--backup-slack F: a backup may take F times its ideal)
    bool sent_shown = false, only_sent = false;
    struct SentMost { double kb, from, to; };
    std::vector<SentMost> sent_most;
    struct Back { int seat; double at, ms; };
    std::vector<Back> backs;
    double board_slack = 1; // (--board-slack F: a board may take F times its limit)
    const auto seat_of = [](const std::string& s) { return s == "all" ? -1 : std::atoi(s.c_str()) - 1; };
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "netbench: %s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--seats") seats = std::clamp(std::atoi(next().c_str()), 2, 4);
        else if (a == "--seconds") seconds = std::atof(next().c_str());
        else if (a == "--name") name = next();
        else if (a == "--quiet") quiet = true;
        else if (a == "--sent") sent_shown = true;
        else if (a == "--only-sent") only_sent = true;
        else if (a == "--sent-most") {
            SentMost m{0, 0, 1e9};
            std::sscanf(next().c_str(), "%lf@%lf-%lf", &m.kb, &m.from, &m.to), sent_most.push_back(m);
        } else if (a == "--back") {
            Back b{1, 0, 0};
            std::sscanf(next().c_str(), "%d@%lf:%lf", &b.seat, &b.at, &b.ms), --b.seat, backs.push_back(b);
        }
        else if (a == "--late") std::sscanf(next().c_str(), "%lf,%lf", &late_p99, &late_most);
        else if (a == "--backup-slack") backup_slack = std::atof(next().c_str());
        else if (a == "--board-slack") board_slack = std::atof(next().c_str());
        else if (a == "--line") {
            const std::string v = next();
            const std::size_t colon = v.find(':');
            if (colon == std::string::npos) return std::fprintf(stderr, "netbench: --line SEAT:SPEC\n"), 2;
            const int s = seat_of(v.substr(0, colon));
            for (int k = 0; k < 4; ++k)
                if (s < 0 || s == k) {
                    std::string bad;
                    if (!lines[k].parse(v.substr(colon + 1), &bad)) return std::fprintf(stderr, "netbench: no line key %s\n", bad.c_str()), 2;
                }
        } else if (a == "--backups") {
            const std::string v = next();
            const int s = seat_of(v.substr(0, v.find(':')));
            BulkPlan p;
            std::sscanf(v.c_str() + v.find(':') + 1, "%lf@%d", &p.kb, &p.every);
            p.every = std::max(1, p.every);
            for (int k = 0; k < 4; ++k)
                if (s < 0 || s == k) bulk[k] = p;
        } else if (a == "--board") {
            const std::string v = next();
            BoardPlan p;
            p.seat = seat_of(v.substr(0, v.find(':')));
            std::sscanf(v.c_str() + v.find(':') + 1, "%lf@%lf", &p.kb, &p.at_s);
            boards.push_back(p);
        } else {
            std::fprintf(stderr, "netbench: what is %s? (see the file's header)\n", a.c_str());
            return 2;
        }
    }

    net::FineTimer fine_timer; // (this thread's frame steps: 1 ms, not 15.6)
    const uint64_t frames = static_cast<uint64_t>(seconds * 60);
    Book book;
    book.sent.assign(seats, std::vector<Clock::time_point>(frames + 2));
    book.trip.assign(seats, std::vector<std::vector<double>>(seats));
    book.backup_bytes.assign(seats, std::vector<uint64_t>(seats));
    book.backup_last.assign(seats, std::vector<Clock::time_point>(seats));
    book.backup_first.assign(seats, Clock::time_point{});
    book.backup_s.assign(seats, {});
    book.board_sent.assign(seats, Clock::time_point{});

    std::vector<std::unique_ptr<Machine>> machines;
    for (int s = 0; s < seats; ++s) {
        auto m = std::make_unique<Machine>();
        m->seat = s;
        net::Session::Callbacks cb;
        Machine* me = m.get();
        cb.started = [me](const net::StartInfo&) { me->started = true; };
        cb.input = [&book, me](uint8_t from, uint64_t frame, const net::InputBytes&) {
            if (from == me->seat || frame == 0) return;
            const auto now = Clock::now();
            std::lock_guard g(book.lock);
            if (from >= book.sent.size() || frame >= book.sent[from].size() || book.sent[from][frame] == Clock::time_point{}) return;
            book.trip[from][me->seat].push_back(std::chrono::duration<double, std::milli>(now - book.sent[from][frame]).count());
        };
        cb.backup = [&book, me](uint8_t from, uint64_t frame, std::vector<uint8_t> data) {
            std::lock_guard g(book.lock);
            if (from >= book.backup_bytes.size()) return;
            if (frame < book.sent[from].size() && book.sent[from][frame] != Clock::time_point{})
                book.backup_s[from].push_back(std::chrono::duration<double>(Clock::now() - book.sent[from][frame]).count());
            book.backup_bytes[from][me->seat] += data.size();
            book.backup_last[from][me->seat] = Clock::now();
            book.backup_come.push_back({from, me->seat, Clock::now(), data.size()});
        };
        cb.board = [&book, me](uint8_t from, uint64_t, std::vector<uint8_t>) {
            std::lock_guard g(book.lock);
            if (from >= book.board_sent.size()) return;
            book.board_ms[{from, me->seat}] = std::chrono::duration<double, std::milli>(Clock::now() - book.board_sent[from]).count();
        };
        cb.log = [quiet, s](const std::string& text) {
            if (!quiet) std::printf("  [%d] %s\n", s + 1, text.c_str());
        };
        cb.detail = [quiet, s](const std::string& text) { // (the log file's lines too: a route lost, a pace stuck)
            if (!quiet) std::printf("  [%d] %s\n", s + 1, text.c_str());
        };
        m->session = std::make_unique<net::Session>(std::move(cb), 0x6E657462656E6368ull);
        m->session->set_test_line(lines[s]);
        machines.push_back(std::move(m));
    }

    if (!machines[0]->session->host("bench", static_cast<uint8_t>(seats)))
        return std::fprintf(stderr, "netbench: can't host: %s\n", machines[0]->session->error().c_str()), 1;
    net::GameInfo game{machines[0]->session->session_id(), 0x6E657462656E6368ull, "bench", static_cast<uint8_t>(seats), 1, false,
                       net::Address{0x7F000001u, machines[0]->session->port()}, {}};
    for (int s = 1; s < seats; ++s) {
        if (!machines[s]->session->join(game, "seat" + std::to_string(s + 1)))
            return std::fprintf(stderr, "netbench: seat %d can't join: %s\n", s + 1, machines[s]->session->error().c_str()), 1;
        for (int i = 0; i < 1000 && machines[0]->session->ready_players() < static_cast<std::size_t>(s + 1); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!machines[0]->session->all_seats_taken()) return std::fprintf(stderr, "netbench: the seats weren't all taken\n"), 1;
    net::StartInfo info;
    info.internet = true;
    machines[0]->session->start(info);
    for (int i = 0; i < 1000; ++i) {
        bool all = true;
        for (auto& m : machines) all = all && m->started;
        if (all) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // The frames: each machine's buttons, its transfers, at 60 a second.
    const auto begin = Clock::now();
    std::vector<int> since_backup(seats, 0);
    std::vector<bool> board_done(boards.size(), false);
    std::vector<uint64_t> sent_at{net::traffic::sent.load()}; // (what all had sent at each second)
    for (uint64_t f = 1; f <= frames; ++f) {
        std::this_thread::sleep_until(begin + std::chrono::microseconds(static_cast<int64_t>(static_cast<double>(f) * kFrameMs * 1000)));
        const auto now = Clock::now();
        if (f % 60 == 0) sent_at.push_back(net::traffic::sent.load());
        for (int s = 0; s < seats; ++s) {
            {
                std::lock_guard g(book.lock);
                book.sent[s][f] = now;
            }
            machines[s]->session->local_input(f, {static_cast<uint8_t>(f), static_cast<uint8_t>(s), 0xFF, 0xFF});
        }
        for (int s = 0; s < seats; ++s) {
            if (bulk[s].kb <= 0 || ++since_backup[s] < bulk[s].every) continue;
            bool through = true;
            for (int r = 0; r < seats; ++r)
                if (r != s) through = through && machines[s]->session->backup_through(static_cast<uint8_t>(r));
            if (!through) continue;
            since_backup[s] = 0;
            {
                std::lock_guard g(book.lock);
                if (book.backup_first[s] == Clock::time_point{}) book.backup_first[s] = now;
            }
            for (int r = 0; r < seats; ++r)
                if (r != s)
                    machines[s]->session->send_backup(static_cast<uint8_t>(r), f,
                                                     random_bytes(static_cast<std::size_t>(bulk[s].kb * 1024), static_cast<uint32_t>(f * 4 + r)));
        }
        for (std::size_t b = 0; b < boards.size(); ++b) {
            const BoardPlan& p = boards[b];
            if (board_done[b] || p.seat < 0 || p.seat >= seats || std::chrono::duration<double>(now - begin).count() < p.at_s) continue;
            board_done[b] = true;
            {
                std::lock_guard g(book.lock);
                book.board_sent[p.seat] = now;
            }
            for (int r = 0; r < seats; ++r) // (each other machine waiting for it, as at a step aside or a leave)
                if (r != p.seat) machines[r]->session->want_board(static_cast<uint8_t>(p.seat), f);
            for (int r = 0; r < seats; ++r)
                if (r != p.seat)
                    machines[p.seat]->session->send_board(static_cast<uint8_t>(r), f,
                                                         random_bytes(static_cast<std::size_t>(p.kb * 1024), static_cast<uint32_t>(b * 7 + r)));
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500)); // (the last frames' way)
    const auto end = Clock::now();
    for (auto& m : machines) m->session->leave();

    // Judged.
    bool pass = true;
    std::lock_guard g(book.lock);
    std::printf("%s%s%d seats, %.0f s\n", name.c_str(), name.empty() ? "" : ": ", seats, seconds);
    for (int s = 0; s < seats; ++s)
        for (int r = 0; r < seats; ++r) {
            if (r == s) continue;
            const std::vector<double>& t = book.trip[s][r];
            if (t.empty()) {
                std::printf("  %d -> %d: no buttons came  FAIL\n", s + 1, r + 1);
                pass = false;
                continue;
            }
            // (the extra: past the quickest, which is the line's own distance; the first 2 s left out, the start's)
            std::vector<double> later(t.begin() + std::min<std::size_t>(t.size(), 120), t.end());
            if (later.empty()) later = t;
            const double base = *std::min_element(later.begin(), later.end());
            for (double& v : later) v -= base;
            const double p50 = percentile(later, 0.5), p99 = percentile(later, 0.99), worst = *std::max_element(later.begin(), later.end());
            // (the lines' own jitter and bunching aren't the sending's: allowed on top)
            // (and their spikes: every datagram held that long now and then, whoever sends it)
            const double own = lines[s].jitter_ms + lines[s].bunch_ms + lines[r].jitter_ms + lines[r].bunch_ms + lines[s].spike_ms + lines[r].spike_ms;
            const double p99_ok = late_p99 >= 0 ? late_p99 : kFrameMs + own, most_ok = late_most >= 0 ? late_most : 2 * kFrameMs + own;
            const bool ok = p99 <= p99_ok && worst <= most_ok && t.size() + 60 >= frames;
            pass = pass && ok;
            std::printf("  %d -> %d buttons: %zu of %llu, way %.1f ms, later p50 %.1f p99 %.1f max %.1f ms%s\n", s + 1, r + 1, t.size(),
                        static_cast<unsigned long long>(frames), base, p50, p99, worst, ok ? "" : "  FAIL");
        }
    for (int s = 0; s < seats; ++s) {
        if (bulk[s].kb <= 0) continue;
        uint64_t bytes = 0;
        Clock::time_point last{};
        for (int r = 0; r < seats; ++r) bytes += book.backup_bytes[s][r], last = std::max(last, book.backup_last[s][r]);
        const double span = std::chrono::duration<double>((last == Clock::time_point{} ? end : last) - book.backup_first[s]).count();
        const double rate = span > 0 ? static_cast<double>(bytes) / span : 0;
        const double up = lines[s].up_rate;
        // (a backup waits for the last to have come, as the game's do, so they can't fill the line: each one's time
        // judged, its sending at 70% of the sender's share of its upload, a round trip to know it came, and a frame)
        double mean = 0;
        for (double v : book.backup_s[s]) mean += v;
        mean = book.backup_s[s].empty() ? 0 : mean / static_cast<double>(book.backup_s[s].size());
        double way = 0;
        for (int r = 0; r < seats; ++r)
            if (r != s && !book.trip[s][r].empty()) way = std::max(way, *std::min_element(book.trip[s][r].begin(), book.trip[s][r].end()));
        const double share = std::max(up * 0.05, up - lines[s].up_cross) / (seats - 1);
        const double ideal = up > 0 && lines[s].up_steps.empty() ? bulk[s].kb * 1024 / (0.7 * share) + 2 * way / 1000 + kFrameMs / 1000 : 0;
        const bool ok = ideal <= 0 || (mean > 0 && mean <= backup_slack * ideal);
        pass = pass && ok;
        std::printf("  %d's backups: %.0f KB at %.0f KB/s%s, each %.0f ms%s%s\n", s + 1, static_cast<double>(bytes) / 1024.0, rate / 1024,
                    up > 0 ? (" (" + std::to_string(static_cast<int>(100 * rate / std::max(1.0, up - lines[s].up_cross))) + "% of its line)").c_str() : "",
                    1000 * mean, ideal > 0 ? (" (" + std::to_string(static_cast<int>(1000 * ideal)) + " at most)").c_str() : "", ok ? "" : "  FAIL");
    }
    for (const BoardPlan& p : boards)
        for (int r = 0; r < seats; ++r) {
            if (r == p.seat) continue;
            const auto it = book.board_ms.find({p.seat, r});
            if (it == book.board_ms.end()) {
                std::printf("  %d's board of %.0f KB at %d: never came  FAIL\n", p.seat + 1, p.kb, r + 1);
                pass = false;
            } else {
                // (in its size over 70% of the narrowest part, the sender's upload or the receiver's download, and 0.5 s; one
                // sent to several at once shares the upload)
                const int others = seats - 1;
                double narrow = 0;
                const net::TestLine& a = lines[p.seat];
                const net::TestLine& b = lines[r];
                if (a.up_rate > 0 && a.up_steps.empty()) narrow = std::max(a.up_rate * 0.05, a.up_rate - a.up_cross) / others;
                if (b.down_rate > 0 && b.down_steps.empty()) narrow = narrow > 0 ? std::min(narrow, b.down_rate) : b.down_rate;
                const double most = narrow > 0 ? board_slack * (p.kb * 1024 / (0.7 * narrow) + 0.5) : 0;
                const bool ok = most <= 0 || it->second / 1000 <= most;
                pass = pass && ok;
                std::printf("  %d's board of %.0f KB at %d: %.2f s", p.seat + 1, p.kb, r + 1, it->second / 1000);
                if (most > 0) std::printf(" (%.2f s at most)%s", most, ok ? "" : "  FAIL");
                std::printf("\n");
            }
        }
    if (only_sent) pass = true;
    for (std::size_t i = 1; i < sent_at.size(); ++i) {
        const double kb = static_cast<double>(sent_at[i] - sent_at[i - 1]) / 1024, t = static_cast<double>(i);
        double come = 0;
        for (const auto& c : book.backup_come) {
            const double at = std::chrono::duration<double>(c.when - begin).count();
            if (at >= t - 1 && at < t) come += static_cast<double>(c.bytes) / 1024;
        }
        bool over = false;
        for (const SentMost& m : sent_most) over = over || (t - 1 >= m.from && t <= m.to && kb > m.kb);
        pass = pass && !over;
        if (sent_shown || over) std::printf("  second %2.0f: %.0f KB sent, %.0f KB of backups come%s\n", t, kb, come, over ? "  FAIL" : "");
    }
    for (const Back& b : backs)
        for (int r = 0; r < seats; ++r) {
            if (r == b.seat) continue;
            double ms = -1;
            for (const auto& c : book.backup_come) {
                const double at = std::chrono::duration<double>(c.when - begin).count();
                if (c.from == b.seat && c.at == r && at >= b.at && (ms < 0 || (at - b.at) * 1000 < ms)) ms = (at - b.at) * 1000;
            }
            const bool ok = ms >= 0 && ms <= b.ms;
            pass = pass && ok;
            std::printf("  %d's backups back at %d %.0f ms after second %.0f%s\n", b.seat + 1, r + 1, ms, b.at, ok ? "" : "  FAIL");
        }
    std::printf("%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
