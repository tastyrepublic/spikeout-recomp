#include "net/lobby.hpp"
#include "net/ca_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <curl/curl.h>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <poll.h>
#endif

namespace net {

namespace {

constexpr auto kKeepAlive = std::chrono::seconds(30);

struct CurlGlobal {
    CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
    ~CurlGlobal() { curl_global_cleanup(); }
};

// (asked of a connection being made: given up as the client goes, LobbyClient's own thread joined at once then, not
// after the connection's 10 s)
int making(void* stop, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic<bool>*>(stop)->load() ? 1 : 0;
}

// Tests: SPIKEOUT_TEST_LOBBY_DOWN=FROM-TO, the way to the lobby dead from FROM to TO (seconds from this program's
// first lobby connection), as this computer's internet going: a connection made fails, one there says nothing.
bool test_down() {
    static const auto first = std::chrono::steady_clock::now();
    static const auto span = [] {
        std::pair<double, double> s{0, 0};
        if (const char* v = std::getenv("SPIKEOUT_TEST_LOBBY_DOWN")) std::sscanf(v, "%lf-%lf", &s.first, &s.second);
        return s;
    }();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - first).count();
    return t >= span.first && t < span.second;
}

// Until the socket has something to read, or `ms` milliseconds.
void wait_readable(curl_socket_t s, int ms) {
#ifdef _WIN32
    WSAPOLLFD p{s, POLLRDNORM, 0};
    WSAPoll(&p, 1, ms);
#else
    pollfd p{s, POLLIN, 0};
    ::poll(&p, 1, ms);
#endif
}

} // namespace

bool LobbyClient::available() { return true; }

LobbyClient::LobbyClient() { static CurlGlobal global; }

LobbyClient::~LobbyClient() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

std::string LobbyClient::error() const {
    std::lock_guard guard(lock_);
    return error_;
}

namespace {
std::atomic<bool> country_hidden{false};
}
void LobbyClient::hide_country(bool hide) { country_hidden = hide; }

void LobbyClient::connect(const std::string& build, const std::string& name, const std::string& url, const std::string& kind) {
    if (thread_.joinable()) return;
    Json hello = Json::object();
    // (tests: SPIKEOUT_TEST_LOBBY=URL, the window's too: a lobby run on this machine, lobby/'s `npm run dev`)
    const char* test = std::getenv("SPIKEOUT_TEST_LOBBY");
    hello.set("t", "hello"), hello.set("build", build), hello.set("name", name), hello.set("version", SPIKEOUT_VERSION);
    hello.set("names", true); // (this version tells its player when a name is refused: take_name_refused)
    if (country_hidden) hello.set("hide_country", true);
    if (!kind.empty()) hello.set("kind", kind);
    open(test && *test ? test : url, hello.dump(), 20);
}

void LobbyClient::open(const std::string& url, const std::string& first, int poll) {
    if (thread_.joinable()) return;
    thread_ = std::thread([this, url, first, poll] { run(url, first, poll); });
}

namespace {
std::atomic<bool> name_refused{false};
}
bool LobbyClient::take_name_refused() { return name_refused.exchange(false); }

LobbyClient::Refused LobbyClient::refused() const {
    std::lock_guard guard(lock_);
    return refused_;
}

void LobbyClient::send(const Json& message) {
    std::lock_guard guard(lock_);
    out_.push_back(message.dump());
}

void LobbyClient::ping() {
    std::lock_guard guard(lock_);
    out_.push_back("ping");
}

std::optional<Json> LobbyClient::next(int ms) {
    std::unique_lock guard(lock_);
    // (ms 0: a look, no wait. A condition variable's wait_for of 0 ms still slept to Windows' next timer tick (~15 ms,
    // MinGW's winpthreads): the window's pass for an internet room's host asks every picture, and smooth motion's
    // pictures were held to ~64 a second on the owner's 100 Hz screen, 2026-11-28)
    if (ms > 0) changed_.wait_for(guard, std::chrono::milliseconds(ms), [&] { return !in_.empty() || failed_; });
    if (in_.empty()) return std::nullopt;
    Json m = std::move(in_.front());
    in_.pop_front();
    return m;
}

std::optional<Json> LobbyClient::wait_for(const std::string& t, int ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    std::unique_lock guard(lock_);
    for (;;) {
        for (auto it = in_.begin(); it != in_.end(); ++it)
            if ((*it)["t"].as_string() == t || (*it)["t"].as_string() == "error") {
                Json m = std::move(*it);
                in_.erase(it);
                return m;
            }
        if (failed_ || changed_.wait_until(guard, until) == std::cv_status::timeout) return std::nullopt;
    }
}

void LobbyClient::run(std::string url, std::string hello, int poll) {
    auto fail = [this](const std::string& why) {
        {
            std::lock_guard guard(lock_);
            error_ = why;
        }
        connected_ = false;
        failed_ = true;
        changed_.notify_all();
    };
    if (test_down()) return fail("the lobby: no connection (a test)");
    CURL* c = curl_easy_init();
    if (!c) return fail("can't start libcurl");
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 2L); // (a WebSocket, sent and received by hand)
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT | CURLSSLOPT_NATIVE_CA));
    set_ca_file(c);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, making);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &stop_);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "spikeout-recomp");
    if (const CURLcode r = curl_easy_perform(c); r != CURLE_OK) {
        Refused why;
        curl_off_t wait = 0;
        if (curl_easy_getinfo(c, CURLINFO_RETRY_AFTER, &wait) == CURLE_OK) why.retry_after = static_cast<int>(std::min<curl_off_t>(wait, 86400));
        if (curl_header* h = nullptr; curl_easy_header(c, "X-Friends", 0, CURLH_HEADER, -1, &h) == CURLHE_OK) why.said = h->value;
        {
            std::lock_guard guard(lock_);
            refused_ = std::move(why);
        }
        curl_easy_cleanup(c);
        return fail(std::string("the lobby: ") + curl_easy_strerror(r));
    }
    curl_socket_t socket = CURL_SOCKET_BAD;
    curl_easy_getinfo(c, CURLINFO_ACTIVESOCKET, &socket);
    connected_ = true;
    {
        std::lock_guard guard(lock_);
        out_.push_front(hello);
    }
    auto last_sent = std::chrono::steady_clock::now();
    std::string frame;
    std::vector<char> buffer(16384);
    static const bool test_dead = std::getenv("SPIKEOUT_TEST_LOBBY_DEAD") != nullptr; // (tests: a connection cut never works again, the lobby not told)
    bool dead = false;
    while (!stop_) {
        if (test_down() || dead) {
            dead = test_dead;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        // Out: what's queued (and now and then a ping, answered by the lobby itself).
        std::deque<std::string> out;
        {
            std::lock_guard guard(lock_);
            out.swap(out_);
        }
        if (out.empty() && std::chrono::steady_clock::now() - last_sent > kKeepAlive) out.push_back("ping");
        for (const std::string& m : out) {
            std::size_t sent = 0;
            const CURLcode r = curl_ws_send(c, m.data(), m.size(), &sent, 0, CURLWS_TEXT);
            if (r != CURLE_OK && r != CURLE_AGAIN) {
                curl_easy_cleanup(c);
                return fail(std::string("the lobby: ") + curl_easy_strerror(r));
            }
            last_sent = std::chrono::steady_clock::now();
        }
        // In: whole text frames, as JSON.
        for (;;) {
            std::size_t got = 0;
            const struct curl_ws_frame* meta = nullptr;
            const CURLcode r = curl_ws_recv(c, buffer.data(), buffer.size(), &got, &meta);
            if (r == CURLE_AGAIN) break;
            if (r != CURLE_OK) {
                curl_easy_cleanup(c);
                return fail(std::string("the lobby: ") + curl_easy_strerror(r));
            }
            if (meta && (meta->flags & CURLWS_CLOSE)) {
                curl_easy_cleanup(c);
                return fail("the lobby closed the connection");
            }
            heard_ = std::chrono::steady_clock::now().time_since_epoch().count();
            frame.append(buffer.data(), got);
            if (!meta || meta->bytesleft > 0 || (meta->flags & CURLWS_CONT)) continue;
            if (meta->flags & CURLWS_TEXT) {
                if (frame == "pong") {
                } else if (auto j = Json::parse(frame)) {
                    if ((*j)["t"].as_string() == "welcome" && (*j)["name_ok"].kind() == Json::Kind::Bool && !(*j)["name_ok"].as_bool()) name_refused = true;
                    std::lock_guard guard(lock_);
                    in_.push_back(std::move(*j));
                    changed_.notify_all();
                }
            }
            frame.clear();
        }
        wait_readable(socket, poll);
    }
    std::size_t ignored = 0;
    curl_ws_send(c, "", 0, &ignored, 0, CURLWS_CLOSE);
    curl_easy_cleanup(c);
    connected_ = false;
}

} // namespace net
