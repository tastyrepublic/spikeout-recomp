// UDP sockets for network play: Winsock on Windows, BSD sockets elsewhere.
// IPv4 for now. Non-blocking: receive() returns at once, wait() sleeps
// until a datagram comes in or the time is up.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace net {

// An IPv4 address and port (host byte order).
struct Address {
    uint32_t ip = 0;
    uint16_t port = 0;
    bool relayed = false; // reached through our TURN relay (net::TurnClient)
    bool operator==(const Address&) const = default;
    bool same_place(const Address& o) const { return ip == o.ip && port == o.port; }
    std::string str() const; // "192.168.1.5:47000"
    bool loopback() const { return (ip >> 24) == 127; }
};

// The broadcast address of each network this machine is on (a LAN, a
// hotspot it made or joined), and 255.255.255.255 (not on iOS): a datagram sent to each
// reaches every machine on them. Loopback included (games on this machine).
std::vector<Address> broadcast_addresses(uint16_t port);

// Whether a room's beacons get out: none did for a few rounds (no network; an iPad's Local Network permission off), so
// no one on this network can find it and its host is told. One address of several failing is no trouble.
class Announcing {
public:
    void sent(const Address& to, bool ok) { // (loopback: this machine only, not counted)
        if (!to.loopback()) tried_ = true, out_ = out_ || ok;
    }
    // A round's end; `network`: it had an address beyond this machine. (Nothing tried, a test's line holding it: as before.)
    void round(bool network) {
        if (out_) failed_ = 0;
        else if (tried_ || !network) ++failed_;
        tried_ = out_ = false;
    }
    bool failing() const { return failed_ >= 3; }

private:
    bool tried_ = false, out_ = false;
    int failed_ = 0;
};

// This machine's own addresses on those networks (loopback first).
std::vector<uint32_t> local_addresses();

// A host name's IPv4 address (DNS), or a dotted address as it is.
std::optional<uint32_t> resolve(const std::string& host);
// "1.2.3.4:5678" to an address.
std::optional<Address> parse_address(const std::string& s);

class UdpSocket {
public:
    UdpSocket();
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // Bound to `port` on every interface (0: any free port). `shared`: other
    // sockets (other programs on this machine) may bind the same port, as
    // every listener for discovery broadcasts does. Broadcasts allowed.
    bool open(uint16_t port, bool shared = false);
    void close();
    bool is_open() const;
    uint16_t port() const { return port_; }
    const std::string& error() const { return error_; }

    bool send_to(const Address& to, std::span<const uint8_t> data);
    // Tests: SPIKEOUT_TEST_NO_BROADCAST=1, as a machine whose beacons reach no one.
    static bool test_no_broadcast();
    // (the system's error code of the last send that failed: WSAGetLastError on Windows, errno elsewhere; 0 cut short)
    int last_send_error() const { return last_send_error_; }
    struct Datagram {
        Address from;
        std::vector<uint8_t> data;
    };
    std::optional<Datagram> receive();
    // Until a datagram is waiting (true) or `ms` milliseconds have passed.
    bool wait(int ms);

private:
    intptr_t fd_;
    uint16_t port_ = 0;
    std::string error_;
    std::vector<uint8_t> buffer_;
    int last_send_error_ = 0;
};

// While one lives, the system's timer at 1 ms (Windows: timeBeginPeriod; elsewhere nothing, timers are fine already): a
// wait of 1 ms is ~1 ms, not Windows' default 15.6. A session's thread and a direct room's wait 1 ms at a time.
struct FineTimer {
    FineTimer();
    ~FineTimer();
    FineTimer(const FineTimer&) = delete;
    FineTimer& operator=(const FineTimer&) = delete;
};

} // namespace net
