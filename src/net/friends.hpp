// The friends list's client (docs/friends-lobby.md; the lobby's part and its messages: lobby/src/friends.js): this
// device's account, its friends, requests both ways, who is online. One connection of its own, on threads of its own,
// open for as long as the program runs, and only once there is an account: without one nothing is ever sent.
//
// The game's thread only looks (view, next_answer, next_notice) and asks (the actions): none of it waits.
#pragma once

#include "net/browser_back.hpp"
#include "net/json.hpp"
#include "net/lobby.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace net {

// ---- What the lobby has said so far (no network in here: tests/test_friends.cpp) ----

struct FriendsList {
    using Clock = std::chrono::steady_clock;

    struct Me {
        std::string id, name, code, country; // (code: the friend code, 8 letters)
        int pic = 0, devices = 0;
        bool show_country = true, online = true, join = true; // (the switches)
        bool recovery = false, discord = false;               // (ways back in there are)
        bool renamed = false;                                 // (the name put back to PLAYER by the owner)
    };
    struct Friend {
        std::string id, name, nick, tail, country, kind; // (kind: "", "alone", "room" or "direct"; tail: of the friend code)
        int pic = 0, stage = 0;
        bool online = false;
        int taken = 0, seats = 0;         // (the room they are in, waiting or `started`)
        bool started = false, lan = false; // (lan: on their own network only)
        bool join = false, watch = false; // (whether this player may now)
        int ms = -1;                      // (to them, estimated by the lobby; -1: not known)
        bool seen_known = false;
        Clock::time_point seen{}; // (last seen, when not online)
        bool invited = false;     // (by this device, to its room: until invited_until, whether they said no or nothing)
        Clock::time_point invited_until{};
        const std::string& shown() const { return nick.empty() ? name : nick; }
    };
    struct Request { // (one waiting, to this player or by it)
        std::string id, name;
        int pic = 0;
        Clock::time_point at{};
    };
    struct Invite { // (a friend's, to the room they are in)
        std::string id, kind; // (kind: "room" or "direct")
        int taken = 0, seats = 0;
        bool started = false;
        Clock::time_point until{};
    };
    struct Notice {
        enum class Kind { new_friend, request, invite } kind; // (a request of ours accepted; one come to us; a friend's invite)
        std::string id, name;
    };

    Me me;
    std::vector<Friend> friends;
    std::vector<Request> requests, sent;
    std::vector<Invite> invites; // (the newest first)

    // Invites whose time is up let go, both ways; all of them with no connection (the lobby lets them go with it). True: some were.
    bool expire(Clock::time_point now, bool all = false);
    // One message taken in. True: something shown has changed.
    bool apply(const Json& m, Clock::time_point now, std::vector<Notice>& notices);
};

// ---- The connection ----

class FriendsClient {
public:
    using Clock = std::chrono::steady_clock;

    enum class State {
        no_account, // (nothing connected; create or enter)
        connecting,
        online,
        waiting,    // no connection: tried again by itself (View::again)
        resting,    // the lobby's day is full: again at View::again
        turned_off, // by the owner; asked again now and then
    };
    // An account logged out here (leave): its key is still on this device, one press from back in.
    struct Saved {
        std::string id{}, name{};
        int pic = 0;
    };
    // A login with Discord on its way (discord()): asked of the lobby; the player at Discord's page (View::page); back
    // from it; nobody's account, waiting for create(.., true).
    enum class Discord { none, starting, browser, finding, nobody };
    struct View {
        State state = State::no_account;
        std::vector<Saved> saved; // (the last one logged out first)
        std::string logged_out; // why there is no account now: "deleted", "others" or "key" (removed elsewhere), else ""
        Clock::time_point again{};
        bool known = false; // the list has been told once (kept while not connected)
        FriendsList list;
        Discord discord = Discord::none;
        std::string page; // (Discord's, to be opened in the browser)
        uint64_t version = 0; // (another with each change)
    };
    // An action's end: `to` its name ("create", "ask" ...), why "" if done, else the lobby's word (friends.js) or
    // "connection". wait: seconds, with why "wait".
    struct Answer {
        std::string to{}, why{};
        int wait = 0;
        std::string code{}, name{}; // (found: whose code it is; recovery: the new recovery code; join, answer: the room's)
        std::string kind{};         // (join, answer: "room" or "direct"; none: an invite declined)
        bool watch = false;
        int pic = 0;
        std::vector<FriendsList::Request> players{}; // (blocked)
    };

    struct Options {
        std::string key_file{}; // (UTF-8; account.dat in the data folder)
        std::string url{};      // (empty: beside the build's lobby, or beside SPIKEOUT_TEST_LOBBY)
        double wait_scale = 1; // (tests: the waits between tries shorter)
    };
    explicit FriendsClient(Options options);
    ~FriendsClient();
    static bool available() { return LobbyClient::available(); }
    std::string privacy_page() const; // (the lobby's page about what is kept)

    View view() const;
    uint64_t version() const { return version_; } // (view()'s, without the copy)
    std::optional<Answer> next_answer();
    std::optional<FriendsList::Notice> next_notice();

    // Getting an account, or back into one. One at a time; answered as the others.
    // (with_discord: with the Discord just found to be nobody's; "ended" if that is over)
    void create(const std::string& name, int pic, bool with_discord = false);
    void enter(const std::string& recovery_code);
    // By Discord: logs in where there is no account here, else makes that Discord a way into this account. The game opens
    // View::page once it is there. Answered "discord": "" done; "none": it is nobody's (create, or stop); "taken": another
    // account's; "cancelled", "ended", "fault", "later" (not on yet), or as the others.
    void discord();
    void stop_discord(); // (not answered)
    void unlink_discord() { act("unlink"); }
    // Logged out on this device only, the key kept beside the key file (KEY_FILE.saved); and back in. Answered "leave", "back".
    void leave();
    void back(const std::string& id);
    // Tried at once if it was waiting for a connection (the panel opened). Never while the lobby rests.
    void try_now();

    void find(const std::string& code) { act("find", "code", code); }
    void ask(const std::string& code) { act("ask", "code", code); }
    void accept(const std::string& id) { act("accept", "id", id); }
    void decline(const std::string& id) { act("decline", "id", id); }
    void cancel(const std::string& id) { act("cancel", "id", id); }
    void remove(const std::string& id) { act("remove", "id", id); }
    void block(const std::string& id) { act("block", "id", id); }
    void unblock(const std::string& id) { act("unblock", "id", id); }
    void blocked() { act("blocked"); }
    void nick(const std::string& id, const std::string& name);
    void report(const std::string& id, int why, bool block);
    // A friend's room asked for: answered "join" with its code, or "gone".
    void join(const std::string& id, bool watch);
    // A friend asked into the room this device is in (doing: the lobby must know it), and the invite taken back.
    void invite(const std::string& id) { act("invite", "id", id); }
    void uninvite(const std::string& id) { act("uninvite", "id", id); }
    // A friend's invite: yes is answered "answer" with the room's code.
    void answer_invite(const std::string& id, bool yes);
    // name, pic, show_country, online, join: any of them
    void set(Json changes) { act("set", std::move(changes)); }
    void recovery() { act("recovery"); }
    void log_out_others() { act("others"); }
    void forget_device() { act("forget"); }
    void delete_account() { act("delete"); }
    // What this device plays: kept, and told again after each connection. Not answered.
    struct Doing {
        std::string kind{}; // ("", "alone", "room" or "direct")
        int stage = 0;
        std::string room{}; // (the internet room's code: friends never see it, only its way in)
        int taken = 0, seats = 0;
        bool started = false;
        bool lan = false; // (a room on this network only: friends are told so, there is no way in)
        bool operator==(const Doing&) const = default;
    };
    void doing(const Doing& d);

private:
    // The key file: the device's key, and whether its account is only on the way (the answer not come yet).
    struct Key {
        std::string hex, pending; // (pending: "", "create" or "enter")
    };
    struct Kept { // (a line of the saved file)
        std::string hex{};
        Saved who{};
    };
    struct Asked {
        std::string to;
        Clock::time_point at;
    };
    struct Entry { // (create or enter, waiting for its answer)
        std::string kind, name, code;
        int pic = 0;
        bool with_discord = false;
    };

    bool ask_discord(Json& m);               // (locked)
    void discord_over();                     // (locked)
    void discord_failed(const std::string& why, int wait = 0); // (locked)
    bool browser(const std::shared_ptr<LobbyClient>& link, Clock::time_point now); // (locked)
    Json entry_message() const;              // (locked)
    void act(const std::string& what, Json m = Json::object());
    void act(const std::string& what, const std::string& field, const std::string& value);
    void send_doing();                      // (locked)
    void answer(Answer a);                  // (locked)
    void changed(State s);                  // (locked)
    void give_up_asked();                   // (locked)
    void log_out(const std::string& why, bool keep); // (locked)

    void run();
    // One connection from its start to its end; the wait before the next.
    std::chrono::duration<double> connection();
    bool message(const Json& m, const std::shared_ptr<LobbyClient>& link);
    std::chrono::duration<double> pause(double from, double to);

    Key read_key() const;
    bool write_key(const Key& k);
    bool new_key(const std::string& pending);
    void drop_key(bool keep);
    void read_saved();
    bool write_saved(const std::vector<Kept>& all); // (locked; taken over only once written)

    const Options options_;
    mutable std::mutex lock_;
    std::condition_variable wake_;
    bool stop_ = false, hurry_ = false; // (locked)
    std::atomic<uint64_t> version_{1};
    View view_;
    Key key_;
    std::string run_; // (this program's run, told at each login: the lobby lets its connection before go)
    std::vector<Kept> saved_;
    std::optional<Entry> entry_;
    BrowserBack back_;
    Clock::time_point discord_until_{};
    Clock::time_point entered_{}; // (when the entry was last sent)
    std::shared_ptr<LobbyClient> link_;
    std::vector<Asked> asked_;
    std::deque<Answer> answers_;
    std::deque<FriendsList::Notice> notices_;
    Doing doing_;
    int failures_ = 0; // (the thread's own)
    bool made_before_ = false; // (the key being entered with had an account already)
    std::thread thread_;
};

} // namespace net
