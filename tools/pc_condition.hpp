// How this PC is doing, for a network game's history (tools/game_history.hpp): how busy its processor is (all programs
// together, and this one), how fast it runs, power saving. Numbers only: no program is named or looked at. Asked every
// ten seconds on the history's own thread; whatever a system doesn't say stays -1.
#pragma once

#include "game_history.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <pdh.h> // (after windows.h)
#else
#include <sys/resource.h>
#include <sys/time.h>
#ifdef __APPLE__
#include <dlfcn.h>
#include <mach/mach.h>
#include <notify.h>
#else
#include <fstream>
#include <sstream>
#endif
#endif

namespace tools {

class PcWatch {
public:
    PcWatch() {
#ifdef _WIN32
        // (pdh.dll loaded by hand: no library to link for every target)
        if (HMODULE pdh = LoadLibraryW(L"pdh.dll")) {
            open_ = proc<Open>(pdh, "PdhOpenQueryW"), add_ = proc<Add>(pdh, "PdhAddEnglishCounterW");
            collect_ = proc<Collect>(pdh, "PdhCollectQueryData"), value_ = proc<Value>(pdh, "PdhGetFormattedCounterValue");
            close_ = proc<Collect>(pdh, "PdhCloseQuery");
            if (open_ && add_ && collect_ && value_ && open_(nullptr, 0, &query_) == 0 &&
                add_(query_, L"\\Processor Information(_Total)\\% Processor Performance", 0, &counter_) == 0)
                collect_(query_), counting_ = true;
        }
#endif
        sample(); // (the first: what the next is measured from)
    }
    ~PcWatch() {
#ifdef _WIN32
        if (query_ && close_) close_(query_);
#endif
    }
    PcWatch(const PcWatch&) = delete;
    PcWatch& operator=(const PcWatch&) = delete;

    // Since the last one asked for.
    PcCondition sample() {
        PcCondition c;
        double busy = 0, all = 0, own = 0;
        if (system_times(busy, all)) {
            if (had_ && all > all_) c.cpu = percent((busy - busy_) / (all - all_));
            busy_ = busy, all_ = all;
        }
        own_time(own);
        const auto now = std::chrono::steady_clock::now();
        const unsigned threads = std::thread::hardware_concurrency();
        const double secs = std::chrono::duration<double>(now - at_).count();
        if (had_ && threads && secs > 0) c.own = percent((own - own_) / secs / threads);
        own_ = own, at_ = now;
        system_state(c);
        had_ = true;
        return c;
    }

private:
    static int percent(double part) { return part < 0 ? 0 : static_cast<int>(part * 100 + 0.5); }
#ifdef _WIN32
    static double seconds(const FILETIME& t) { return static_cast<double>((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 1e-7; }
    static bool system_times(double& busy, double& all) {
        FILETIME idle, kernel, user; // (the kernel's holds the idle's)
        if (!GetSystemTimes(&idle, &kernel, &user)) return false;
        all = seconds(kernel) + seconds(user), busy = all - seconds(idle);
        return true;
    }
    static void own_time(double& s) {
        FILETIME a, b, kernel, user;
        if (GetProcessTimes(GetCurrentProcess(), &a, &b, &kernel, &user)) s = seconds(kernel) + seconds(user);
    }
    void system_state(PcCondition& c) {
        SYSTEM_POWER_STATUS p{};
        if (GetSystemPowerStatus(&p)) c.saving = p.SystemStatusFlag == 1 ? 1 : 0; // (Windows' battery saver)
        PDH_FMT_COUNTERVALUE v{};
        if (counting_ && collect_(query_) == 0 && value_(counter_, PDH_FMT_DOUBLE, nullptr, &v) == 0 && v.doubleValue > 0)
            c.clock = percent(v.doubleValue / 100);
    }
    using Open = LONG(WINAPI*)(LPCWSTR, DWORD_PTR, PDH_HQUERY*);
    using Add = LONG(WINAPI*)(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*);
    using Collect = LONG(WINAPI*)(PDH_HQUERY);
    using Value = LONG(WINAPI*)(PDH_HCOUNTER, DWORD, LPDWORD, PDH_FMT_COUNTERVALUE*);
    template <class F>
    static F proc(HMODULE m, const char* name) {
        return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name)));
    }
    Open open_ = nullptr;
    Add add_ = nullptr;
    Collect collect_ = nullptr, close_ = nullptr;
    Value value_ = nullptr;
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER counter_ = nullptr;
    bool counting_ = false;
#else
    static void own_time(double& s) {
        rusage u{};
        if (getrusage(RUSAGE_SELF, &u) == 0)
            s = static_cast<double>(u.ru_utime.tv_sec + u.ru_stime.tv_sec) + static_cast<double>(u.ru_utime.tv_usec + u.ru_stime.tv_usec) * 1e-6;
    }
#ifdef __APPLE__
    static bool system_times(double& busy, double& all) {
        host_cpu_load_info_data_t info{};
        mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
        const host_t host = mach_host_self();
        const bool ok = host_statistics(host, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&info), &n) == KERN_SUCCESS;
        mach_port_deallocate(mach_task_self(), host);
        if (!ok) return false;
        busy = 0;
        for (const int i : {CPU_STATE_USER, CPU_STATE_SYSTEM, CPU_STATE_NICE}) busy += static_cast<double>(info.cpu_ticks[i]);
        all = busy + static_cast<double>(info.cpu_ticks[CPU_STATE_IDLE]);
        return true;
    }
    static void system_state(PcCondition& c) {
        // (heat: the system's own notice of it, 0 none)
        static const int token = [] {
            int t = NOTIFY_TOKEN_INVALID;
            return notify_register_check("com.apple.system.thermalpressurelevel", &t) == NOTIFY_STATUS_OK ? t : NOTIFY_TOKEN_INVALID;
        }();
        uint64_t level = 0;
        if (token != NOTIFY_TOKEN_INVALID && notify_get_state(token, &level) == NOTIFY_STATUS_OK) c.heat = static_cast<int>(level);
        // (Low Power Mode: NSProcessInfo's, through the Objective-C runtime SDL brings in; macOS 12 on)
        using Named = void* (*)(const char*);
        using Send = void* (*)(void*, void*);
        using Ask = bool (*)(void*, void*, void*);
        using Is = bool (*)(void*, void*);
        const auto cls = reinterpret_cast<Named>(dlsym(RTLD_DEFAULT, "objc_getClass"));
        const auto sel = reinterpret_cast<Named>(dlsym(RTLD_DEFAULT, "sel_registerName"));
        void* const send = dlsym(RTLD_DEFAULT, "objc_msgSend");
        void* const info = cls && sel && send ? cls("NSProcessInfo") : nullptr;
        if (!info) return;
        void* const me = reinterpret_cast<Send>(send)(info, sel("processInfo"));
        void* const low = sel("isLowPowerModeEnabled");
        if (me && reinterpret_cast<Ask>(send)(me, sel("respondsToSelector:"), low)) c.saving = reinterpret_cast<Is>(send)(me, low) ? 1 : 0;
    }
#else
    static bool system_times(double& busy, double& all) {
        std::ifstream in("/proc/stat");
        std::string line, word;
        if (!std::getline(in, line)) return false;
        std::istringstream s(line);
        s >> word; // ("cpu": user nice system idle iowait irq softirq steal)
        double v = 0, idle = 0;
        all = 0;
        for (int i = 0; i < 8 && s >> v; ++i) {
            all += v;
            if (i == 3 || i == 4) idle += v;
        }
        busy = all - idle;
        return all > 0;
    }
    static void system_state(PcCondition& c) {
        double sum = 0;
        int n = 0;
        for (unsigned i = 0; i < std::thread::hardware_concurrency() && i < 64; ++i) {
            const std::string at = "/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/";
            std::ifstream a(at + "scaling_cur_freq"), b(at + "cpuinfo_max_freq");
            double now = 0, top = 0;
            if (a >> now && b >> top && top > 0) sum += now / top, ++n;
        }
        if (n) c.clock = percent(sum / n);
        std::ifstream p("/sys/firmware/acpi/platform_profile");
        std::string profile;
        if (p >> profile) c.saving = profile == "low-power" || profile == "quiet" ? 1 : 0;
    }
#endif
#endif
    bool had_ = false;
    double busy_ = 0, all_ = 0, own_ = 0;
    std::chrono::steady_clock::time_point at_ = std::chrono::steady_clock::now();
};

} // namespace tools
