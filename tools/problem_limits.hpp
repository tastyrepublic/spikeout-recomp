// How many problem bundles a run keeps (tools/problem_report.hpp): a few of each kind, and places kept for the ones that
// say most. Ten in all, whatever their kind, before: a long run's first ten (packet checks, slow minutes) used them up,
// and a player's game going slow and stepping aside an hour in saved nothing (a 0.2.0-alpha report, 2026-12-10).
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace tools::problems {

constexpr int kSpacing = 60;    // (seconds between two of a kind)
constexpr int kMaxRun = 14;     // (a run, each ~10-20 MB)
constexpr int kMaxOrdinary = 7; // (of those, the kinds that aren't important())

// A game that stopped, went out of step or put its player out of play: the rest of the places are theirs.
inline bool important(const std::string& kind) {
    return kind == "hang" || kind == "hang-alone" || kind == "desync" || kind == "comm-error" || kind == "crash" || kind == "startup" ||
           kind == "watching" || kind == "watching-stuck";
}
inline int most_of(const std::string& kind) { return important(kind) && kind.rfind("watching", 0) != 0 ? 3 : 2; }

class Limits {
public:
    using Time = std::chrono::steady_clock::time_point;
    // Whether one of this kind is kept now (and counted, if so).
    bool take(const std::string& kind, Time now) {
        Kind& k = kinds_[kind];
        if ((k.count && now - k.last < std::chrono::seconds(kSpacing)) || k.count >= most_of(kind) || all_ >= kMaxRun ||
            (!important(kind) && ordinary_ >= kMaxOrdinary)) {
            ++k.dropped;
            return false;
        }
        k.last = now, ++k.count, ++all_;
        if (!important(kind)) ++ordinary_;
        return true;
    }
    // (noticed and not kept, by kind)
    std::map<std::string, int> dropped() const {
        std::map<std::string, int> out;
        for (const auto& [name, k] : kinds_)
            if (k.dropped) out[name] = k.dropped;
        return out;
    }

private:
    struct Kind {
        Time last{};
        int count = 0, dropped = 0;
    };
    std::map<std::string, Kind> kinds_;
    int all_ = 0, ordinary_ = 0;
};

// A bundle's files within `room` bytes: a long game's network timeline (NAME.events, over 1 MB a minute) cut to its start
// and its end. A bundle over what the lobby takes was never sent, and a long game's all were, nobody told.
inline void fit(std::vector<std::pair<std::string, std::string>>& files, std::size_t room, std::size_t start = 512u << 10, std::size_t least = 2u << 20) {
    std::size_t all = 0;
    for (const auto& f : files) all += f.first.size() * 2 + f.second.size() + 128;
    if (all <= room) return;
    for (auto& [name, data] : files) {
        if (!name.ends_with(".events") || data.size() <= least + start) continue;
        const std::size_t cut = all - room + start + 200, keep = std::max(least, data.size() > cut ? data.size() - cut : 0);
        const std::size_t head = data.rfind('\n', start), tail = data.find('\n', data.size() - keep);
        if (head == std::string::npos || tail == std::string::npos || tail <= head) continue;
        data = data.substr(0, head + 1) + "# (the middle left out: too long to send)\n" + data.substr(tail + 1);
    }
    // Still over (a bundle saved by 0.2.1 was, 2026-12-11): the largest extras left out one by one, the saved states, the
    // dump, the timeline; then, if it must be, anything but the first file, which says what went.
    const auto size = [&] {
        std::size_t sum = 0;
        for (const auto& f : files) sum += f.first.size() * 2 + f.second.size() + 128;
        return sum;
    };
    const auto kept = [](const std::string& name) { return name.ends_with(".txt") || name.ends_with(".inputs"); };
    while (files.size() > 1 && size() > room) {
        auto most = files.end();
        for (const bool any : {false, true}) {
            for (auto f = files.begin() + 1; f != files.end(); ++f)
                if ((any || !kept(f->first)) && (most == files.end() || f->second.size() > most->second.size())) most = f;
            if (most != files.end()) break;
        }
        files.front().second += "\nleft out, too big to send: " + most->first + " (" + std::to_string(most->second.size() / 1024) + " KB)";
        files.erase(most);
    }
}

} // namespace tools::problems
