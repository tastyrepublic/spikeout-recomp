#include "ui/friends_panel.hpp"

#include "net/names.hpp"
#include "ui/assets.hpp"
#include "ui/signal_bars.hpp"
#include "ui/switch_motion.hpp"

#include <RmlUi/Core.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string_view>

namespace ui {

namespace {

using State = net::FriendsClient::State;
using Seconds = std::chrono::duration<double>;

constexpr const char* kCodeLetters = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"; // (as the lobby's: no 0, 1, I, O)
constexpr std::size_t kFriendCode = 8, kRecoveryCode = 16;
constexpr float kMotion = 0.2f; // s
constexpr double kHoldToDelete = 2; // s
constexpr float kHoldWidth = 296, kHoldRound = 19; // dp: the button to hold, inside its border, and its round ends

// A switch, the menu's own (Menu::rebuild): a groove with its top's shadow, a glossy knob.
std::string switch_rml(bool on) {
    return "<div class=\"switch" + std::string(on ? " on" : "") +
           "\"><div class=\"unlit\"></div><div class=\"lit\"></div><div class=\"shade\"></div><div class=\"knob\"><div class=\"gt\"></div><div class=\"gb\"></div></div></div>";
}

std::string escape(const std::string& s) {
    std::string o;
    for (const char c : s) {
        if (c == '&') o += "&amp;";
        else if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '"') o += "&quot;";
        else o += c;
    }
    return o;
}

std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string icon(const std::string& name, const char* cls = "") { return "<img class=\"ic" + std::string(cls) + "\" sprite=\"icon-" + name + "\"/>"; }
bool have_faces = false; // (else a question mark drawn by the menu, for everyone)

// A player's picture; one this version doesn't know (a later version's) is the question mark. `off`: grey.
std::string face(int pic, const std::string& cls = "", bool off = false) {
    if (!have_faces) return "<div class=\"face " + cls + "\">?</div>";
    const std::string shape = cls == "round" ? "-round" : cls == "saved" ? "-large" : "";
    return "<div class=\"face " + cls + "\" style=\"decorator: image(face-" + std::to_string(pic > 0 && pic < kFaces ? pic : 0) + shape + (off && shape != "-large" ? "-off" : "") +
           " cover);\"></div>";
}

std::string label(const std::string& name, const std::string& detail = {}, const std::string& tag = {}, const std::string& flag = {}) {
    return "<div class=\"label\"><div class=\"nm\">" + escape(name) + flag + (tag.empty() ? "" : "<span class=\"tg\"> &nbsp;" + escape(tag) + "</span>") +
           "</div>" + (detail.empty() ? "" : "<div class=\"detail\">" + escape(detail) + "</div>") + "</div>";
}

int64_t since(FriendsPanel::Clock::time_point t) { return std::chrono::duration_cast<std::chrono::seconds>(FriendsPanel::Clock::now() - t).count(); }

std::string playing_text(const net::FriendsList::Friend& f) {
    const std::string stage = f.stage > 0 ? "stage " + std::to_string(f.stage) : "";
    const bool direct = f.kind == "direct";
    if ((direct || f.kind == "room") && !f.started && f.seats > 0) return (direct ? f.lan ? "Arcade link on LAN, " : "Arcade link room, " : f.lan ? "In a LAN room, " : "In a room, ") + std::to_string(f.taken) + "/" + std::to_string(f.seats);
    if (f.kind == "room" && f.lan) return stage.empty() ? "In a LAN game" : "LAN game, " + stage;
    if (f.kind == "room") return stage.empty() ? "In a network game" : "Network game, " + stage;
    if (f.kind == "direct") return stage.empty() ? "In an arcade link" : "Arcade link, " + stage;
    if (f.kind == "alone") return stage.empty() ? "Playing alone" : "Playing alone, " + stage;
    return "Online";
}

std::string invite_text(const net::FriendsList::Invite& i) {
    return std::string(i.kind == "direct" ? "Arcade link with you, " : "Invites you, ") + std::to_string(i.taken) + "/" + std::to_string(i.seats);
}

std::string sent_text(int64_t s) {
    const int64_t days = s / 86400;
    return s < 3600 ? "Sent just now" : days < 1 ? "Sent today" : days == 1 ? "Sent yesterday" : "Sent " + std::to_string(days) + " days ago";
}

// The time of day `seconds` from now, by this computer's clock.
std::string clock_in(double seconds) {
    const std::time_t at = std::time(nullptr) + static_cast<std::time_t>(std::max(0.0, seconds)) + 59; // (never a minute early)
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &at);
#else
    localtime_r(&at, &local);
#endif
    char text[8];
    std::snprintf(text, sizeof text, "%02d:%02d", local.tm_hour % 24, local.tm_min % 60);
    return text;
}

std::string wait_text(int seconds) {
    if (seconds >= 3600) return "Too many tries. Again in " + std::to_string((seconds + 3599) / 3600) + " h.";
    return "Too many tries. Again in " + std::to_string(std::max(1, (seconds + 59) / 60)) + " min.";
}

} // namespace

std::string last_seen_text(int64_t s) {
    const int64_t min = s / 60, hours = s / 3600, days = s / 86400;
    if (min < 2) return "Last seen just now";
    if (hours < 1) return "Last seen " + std::to_string(min) + " min ago";
    if (hours < 24) return "Last seen " + std::to_string(hours) + (hours == 1 ? " hour ago" : " hours ago");
    if (days == 1) return "Last seen yesterday";
    if (days <= 30) return "Last seen " + std::to_string(days) + " days ago";
    return "Last seen over a month ago";
}

// ---- The document ----

FriendsPanel::FriendsPanel(net::FriendsClient& client, FriendsHost host) : client_(client), host_(std::move(host)), switches_(std::make_unique<SwitchMotion>()) {}

FriendsPanel::~FriendsPanel() = default;

bool FriendsPanel::init(Rml::Context* context, SDL_Window* window, const std::set<std::string>& flags) {
    ctx_ = context, window_ = window, flags_ = &flags;
    assets::faces_bmp = {host_.faces.bmp.data(), host_.faces.bmp.size()};
    std::string page(assets::friends_rml.text());
    if (const auto head = page.find("</head>"); head != std::string::npos)
        page.insert(head, "<style>" + std::string(assets::friends_rcss.text()) + std::string(assets::icons_rcss.text()) +
                              std::string(assets::flags_rcss.text()) + host_.faces.rcss + "</style>");
    doc_ = ctx_->LoadDocumentFromMemory(page);
    have_faces = !host_.faces.bmp.empty();
    way_ = host_.chinese_way ? host_.chinese_way() : -1;
    const int simplified = host_.chinese_simplified ? host_.chinese_simplified() : -1;
    simplified_ = simplified < 0 ? region() != Region::taiwan && region() != Region::hong_kong : simplified == 1;
    if (way_ < 0 || way_ >= kChineseWays) // (what most there use)
        way_ = static_cast<int>(region() == Region::taiwan ? ChineseWay::bopomofo : region() == Region::hong_kong ? ChineseWay::quick : ChineseWay::pinyin);
    if (doc_) doc_->SetClass("gone", true);
    room_was_ = in_room();
    return doc_ != nullptr;
}

Rml::Element* FriendsPanel::el(const std::string& id) const { return doc_ ? doc_->GetElementById(id) : nullptr; }

void FriendsPanel::menu_opened() {
    if (!doc_ || menu_) return;
    menu_ = true, dirty_ = true;
    doc_->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    doc_->SetClass("menu", true), doc_->SetClass("play", false);
    if (Rml::Element* b = in_game_ ? nullptr : el("fw")) { // (there already in the game: it only gets clearer)
        const Rml::Property from(0.0f, Rml::Unit::NUMBER);
        b->Animate("opacity", Rml::Property(1.0f, Rml::Unit::NUMBER), kMotion, Rml::Tween(Rml::Tween::Cubic, Rml::Tween::Out), 1, false, 0, &from);
    }
    // An invite come since: answered at once.
    const std::string id = std::exchange(invite_new_, "");
    const auto v = client_.view();
    if (id.empty() || in_room() != FriendsHost::Room::none || std::none_of(v.list.invites.begin(), v.list.invites.end(), [&](const auto& i) { return i.id == id; })) return;
    view_ = v;
    set_open(true, true), home(0), go({.page = Page::invite, .id = id});
}

void FriendsPanel::menu_closed() {
    if (!doc_ || !menu_) return;
    menu_ = open_ = focus_ = false;
    pages_.clear(), leave_ = Leave::stay;
    pointer_down_ = dragging_ = false;
    hold(false);
    doc_->SetClass("menu", false), doc_->SetClass("open", false), doc_->SetClass("gone", true);
    if (in_game_) doc_->SetClass("play", true), dirty_ = true;
    else doc_->Hide();
}

void FriendsPanel::in_game(bool shown) {
    if (!doc_ || shown == in_game_) return;
    in_game_ = shown, dirty_ = true;
    if (menu_) return;
    doc_->SetClass("play", shown);
    if (shown) doc_->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    else doc_->Hide();
}

bool FriendsPanel::button_at(float x, float y) const {
    Rml::Element* b = el("fw");
    if (!b || !(menu_ || in_game_)) return false;
    const Rml::Vector2f at = b->GetAbsoluteOffset(Rml::BoxArea::Border);
    return x >= at.x && y >= at.y && x < at.x + b->GetOffsetWidth() && y < at.y + b->GetOffsetHeight();
}

void FriendsPanel::point_at_button(bool on, bool touch) {
    if (Rml::Element* b = el("fw")) b->SetClass("at", on && !touch);
    if (const Device d = touch ? Device::touch : Device::keys; d != device_) device_ = d, dirty_ = true;
}

float FriendsPanel::room() const {
    Rml::Element* b = el("fw");
    return (square_ ? 24.0f : 48.0f) + (b ? b->GetOffsetWidth() / ratio_ : 0);
}

void FriendsPanel::set_open(bool open, bool focused) {
    if (open == open_) return focus(focused);
    open_ = open;
    if (open) {
        if (view_.state == State::waiting) client_.try_now();
        doc_->SetClass("gone", false);
        rml_.clear(), was_.clear(), page_.clear(); // (nothing slides from where it was before)
    } else {
        pages_.clear(), leave_ = Leave::stay, gone_at_ = Clock::now() + std::chrono::milliseconds(250);
        hold(false);
    }
    doc_->SetClass("open", open);
    dirty_ = true;
    focus(open && focused);
    if (focus_changed) focus_changed(); // (what the panel lies over goes or comes back)
}

void FriendsPanel::focus(bool on) {
    if (focus_ == on) return;
    focus_ = on;
    if (!on) hold(false), field_tapped_ = false;
    show_chosen(false);
    dirty_ = true; // (a field's cursor)
    if (focus_changed) focus_changed();
}

void FriendsPanel::unfocus() { focus(false); }

// ---- What is on it ----

std::string FriendsPanel::page_id() const {
    if (!pages_.empty()) return "p" + std::to_string(static_cast<int>(pages_.back().page)) + pages_.back().id + (pages_.back().page == Page::letters ? "l" + std::to_string(pages_.back().letters) : "");
    if (view_.state == State::no_account) return view_.saved.empty() ? "welcome" : "saved";
    if (view_.state == State::resting || view_.state == State::turned_off) return "rest";
    return "l" + std::to_string(tab_);
}

std::size_t FriendsPanel::spot(const std::string& key, std::function<void()> press) {
    std::string k = key;
    for (int n = 2; std::any_of(spots_.begin(), spots_.end(), [&](const Spot& s) { return s.key == k; }); ++n) k = key + "#" + std::to_string(n);
    spots_.push_back({k, std::move(press)});
    return spots_.size() - 1;
}

void FriendsPanel::row(const std::string& key, const std::string& cls, const std::string& inside, std::function<void()> press,
                       std::vector<std::pair<std::string, std::function<void()>>> buttons) {
    const std::size_t i = spot(key, std::move(press));
    const std::string id = "s" + std::to_string(i);
    rml_ += "<div class=\"row " + cls + "\" id=\"" + id + "\">" + inside;
    for (std::size_t b = 0; b < buttons.size(); ++b) {
        rml_ += "<div class=\"ib" + std::string(buttons[b].first == "check" ? " yes" : buttons[b].first == "wait" ? " wait" : "") + "\" id=\"b" + std::to_string(i) + "_" + std::to_string(b) +
                "\">" + icon(buttons[b].first) + "</div>";
        spots_[i].parts.push_back(std::move(buttons[b].second));
    }
    rml_ += "</div>";
    parts_shown_.push_back({id, spots_[i].key});
}

void FriendsPanel::act(const char* name, const std::string& text, std::function<void()> press, const std::string& value, const std::string& detail) {
    row(text, detail.empty() ? "a" : "", icon(name, name == std::string("discord") ? " own" : "") + label(text, detail) + (value.empty() ? "" : "<span class=\"val\">" + escape(value) + "</span>"), std::move(press));
}

void FriendsPanel::toggle(const char* name, const std::string& text, bool on, const char* what) {
    row(text, "a", icon(name) + label(text) + switch_rml(on), [this, on, what] {
        net::Json j = net::Json::object();
        j.set(what, !on);
        client_.set(std::move(j));
    });
    spots_.back().turned = on;
}

void FriendsPanel::section(const std::string& text) {
    const std::string id = "h" + std::to_string(parts_shown_.size());
    rml_ += "<div class=\"sec\" id=\"" + id + "\">" + escape(text) + "</div>";
    parts_shown_.push_back({id, "sec " + text.substr(0, text.find(','))}); // (the same one, whatever its count)
}

void FriendsPanel::words(const std::string& text, bool bad) {
    const std::string id = "h" + std::to_string(parts_shown_.size());
    rml_ += "<div class=\"pn" + std::string(bad ? " er" : "") + "\" id=\"" + id + "\">" + escape(text) + "</div>";
    parts_shown_.push_back({id, text});
}

std::string FriendsPanel::flag(const std::string& country) const {
    return flags_->count(country) ? "<img class=\"flag\" sprite=\"flag-" + country + "\"/>" : std::string();
}

void FriendsPanel::who(const std::string& name, int pic, const std::vector<std::string>& lines, const std::string& country) {
    rml_ += "<div class=\"who\">" + face(pic, "big") + "<div class=\"t\"><div class=\"n\"><span id=\"whon\">" + (name.empty() ? "&nbsp;" : escape(name)) + "</span>" +
            flag(country) + "</div>";
    for (const std::string& l : lines) rml_ += "<div class=\"d\">" + escape(l) + "</div>";
    rml_ += "</div></div>";
}

void FriendsPanel::centre(const char* name, const std::string& title, const std::string& text) {
    rml_ += "<div class=\"cen\">" + (*name ? icon(name, std::string_view(name) == "hourglass" ? " own" : "") : std::string()) + "<div class=\"wt\">" + escape(title) +
            "</div></div>";
    if (!text.empty()) rml_ += "<div class=\"pn\" style=\"text-align: center; padding-bottom: 16dp;\">" + escape(text) + "</div>";
}

void FriendsPanel::field(const std::string& title, const std::string& text, const std::string& hint) {
    section(text.empty() ? title : title + ", " + net::names::used_text(text));
    const std::size_t i = spot("field", [this] {
        if (device_ == Device::pad) {
            At letters{.page = Page::letters};
            letters.text = pages_.back().text;
            go(letters);
        } else if (device_ == Device::touch) {
            field_tapped_ = true, dirty_ = true;
        } else choose(static_cast<int>(spots_.size()) - 1); // (typed: on to the button)
    });
    spots_[i].field = true;
    const bool here = focus_ && chosen_ == static_cast<int>(i) && (device_ == Device::keys || field_tapped_);
    rml_ += "<div class=\"row fld\" id=\"s" + std::to_string(i) + "\"><div class=\"box\">" +
            (text.empty() && !here ? "<span class=\"hint\">" + escape(hint) + "</span>" : "<span>" + escape(text) + "</span>") +
            (here && !composing_.empty() ? "<span class=\"making\">" + escape(composing_) + "</span>" : "") +
            (here ? "<span class=\"cur\">|</span>" : "") + "</div></div>";
}

void FriendsPanel::slots(const std::string& text, int groups, bool bad) {
    rml_ += "<div class=\"slots" + std::string(groups == 2 ? " half" : "") + (bad ? " bad" : "") + "\" id=\"slots\">";
    for (std::size_t g = 0; g < static_cast<std::size_t>(groups); ++g) {
        rml_ += "<div class=\"four\">";
        for (std::size_t i = g * 4; i < g * 4 + 4; ++i)
            rml_ += "<div class=\"sl" + std::string(i == text.size() ? " now" : "") + "\">" + (i < text.size() ? std::string(1, text[i]) : "&nbsp;") + "</div>";
        rml_ += "</div>";
    }
    rml_ += "</div>";
}

void FriendsPanel::grid(const std::vector<std::string>& cells, std::function<void(const std::string&)> pick, const char* cls,
                        const std::string& key) {
    const std::size_t i = spot("grid " + (key.empty() ? cells.front() : key), {});
    spots_[i].grid = true;
    rml_ += "<div class=\"ky\" id=\"s" + std::to_string(i) + "\">";
    for (std::size_t c = 0; c < cells.size(); ++c) {
        const std::string& text = cells[c];
        spots_[i].empty.push_back(text.empty());
        spots_[i].parts.push_back([pick, text] { pick(text); });
        const char* pic = text == "Delete" ? "del" : text == "Paste" ? "copy" : "";
        rml_ += "<div class=\"k1" + std::string(cls) + (text.empty() ? " no" : "") + "\" id=\"c" + std::to_string(i) + "_" + std::to_string(c) + "\">" +
                (*pic ? icon(pic) : "") + "<span>" + escape(text) + "</span></div>";
    }
    rml_ += "</div>";
}

// The pictures to choose from, five a row, the chosen one ticked: moving only highlights, a press chooses.
void FriendsPanel::pictures(int chosen) {
    for (int first = 0; first < kFaces; first += 5) {
        const std::size_t i = spot("faces" + std::to_string(first), {});
        spots_[i].grid = true;
        rml_ += "<div class=\"fcs\" id=\"s" + std::to_string(i) + "\">";
        for (int n = first; n < std::min(first + 5, kFaces); ++n) {
            spots_[i].empty.push_back(false);
            spots_[i].parts.push_back([this, n] { pages_.back().pic = n; });
            rml_ += "<div class=\"av" + std::string(n == chosen ? " c" : "") + "\" id=\"c" + std::to_string(i) + "_" + std::to_string(n - first) + "\">" + face(n, "pick") +
                    (n == chosen ? "<div class=\"tick\">" + icon("check") + "</div>" : "") + "</div>";
        }
        rml_ += "</div>";
    }
}

// The letters of a code to pick (a controller, a mouse); on a touch screen the system's own keyboard types it.
void FriendsPanel::code_keys() {
    auto pick = [this](const std::string& c) { c == "Delete" ? rub_out() : c == "Paste" ? paste() : type(c); };
    if (!(device_ == Device::touch && SDL_HasScreenKeyboardSupport())) {
        for (int r = 0; r < 32; r += 8) {
            std::vector<std::string> cells;
            for (int c = 0; c < 8; ++c) cells.emplace_back(1, kCodeLetters[r + c]);
            grid(cells, pick);
        }
        grid({"Delete", "Paste"}, pick, " w");
    } else grid({"Paste"}, pick, " w");
}

void FriendsPanel::main_button(const char* name, const std::string& text, std::function<void()> press, bool held) {
    const std::size_t i = spot("main " + text, std::move(press));
    spots_[i].foot = true, spots_[i].hold = held;
    foot_ += "<div class=\"wide" + std::string(held ? " hd" : "") + (busy_.empty() ? "" : " busy") + "\" id=\"s" + std::to_string(i) + "\">" +
             (held ? "<div id=\"fhold\"></div>" : "") + (*name ? icon(name) : std::string()) + "<span class=\"over\">" + escape(text) + "</span></div>";
}

void FriendsPanel::quiet_button(const std::string& text, std::function<void()> press) {
    const std::size_t i = spot("main " + text, std::move(press));
    spots_[i].foot = true;
    foot_ += "<div class=\"quiet\" id=\"s" + std::to_string(i) + "\">" + escape(text) + "</div>";
}

void FriendsPanel::tab_friends(const net::FriendsClient::View& v) {
    const auto& l = v.list;
    const bool online = v.state == State::online;
    if (!online) {
        if (!v.known) {
            if (v.state == State::connecting) return centre("people", "Connecting", "");
            centre("warn", "No connection", "It tries again by itself.");
            return act("people", "Try now", [this] { client_.try_now(); });
        }
        words(v.state == State::connecting ? "Connecting..." : "No connection. It tries again by itself.");
        if (v.state == State::waiting) act("people", "Try now", [this] { client_.try_now(); });
    }
    auto friend_of = [&](const std::string& id) {
        const auto it = std::find_if(l.friends.begin(), l.friends.end(), [&](const auto& f) { return f.id == id; });
        return it == l.friends.end() ? nullptr : &*it;
    };
    if (!l.invites.empty()) section("Invites, " + std::to_string(l.invites.size()));
    for (const auto& i : l.invites)
        if (const auto* f = friend_of(i.id))
            row("i " + i.id, "", face(f->pic) + label(f->shown(), invite_text(i), "", flag(f->country)), [this, id = i.id] { go({.page = Page::invite, .id = id}); },
                {{"check", [this, id = i.id] { take_invite(id); }}, {"x", [this, id = i.id] { client_.answer_invite(id, false); }}});
    if (!l.requests.empty()) section("Friend requests, " + std::to_string(l.requests.size()));
    for (const auto& q : l.requests)
        row("q " + q.id, "", face(q.pic) + label(q.name, "Wants to be friends"), [this, q] { go({.page = Page::request, .id = q.id, .name = q.name, .pic = q.pic}); },
            {{"check", [this, id = q.id] { client_.accept(id); }}, {"x", [this, id = q.id] { client_.decline(id); }}});

    // (those online by name; the others by when they were seen last. With no connection nobody is known to be online)
    std::vector<const net::FriendsList::Friend*> on, off;
    for (const auto& f : l.friends) (online && f.online ? on : off).push_back(&f);
    std::sort(on.begin(), on.end(), [](const auto* a, const auto* b) { return a->shown() < b->shown(); });
    std::stable_sort(off.begin(), off.end(), [](const auto* a, const auto* b) {
        return std::pair(a->seen_known, a->seen) > std::pair(b->seen_known, b->seen);
    });
    for (const bool group : {true, false}) {
        const auto& list = group ? on : off;
        if (list.empty()) continue;
        section((group ? "Online, " : online ? "Offline, " : "Friends, ") + std::to_string(list.size()));
        for (const auto* f : list) {
            // (a nickname with their own name after it; two alike with none: the end of their friend codes)
            const bool twin = f->nick.empty() && std::any_of(l.friends.begin(), l.friends.end(), [&](const auto& o) { return &o != f && o.nick.empty() && o.name == f->name; });
            const std::string detail = group ? playing_text(*f) : !online && f->online ? "" : f->seen_known ? last_seen_text(since(f->seen)) : "Offline";
            // (one round button: what can be done with them now)
            std::vector<std::pair<std::string, std::function<void()>>> button;
            const auto what = group ? doable(*f) : Do::nothing;
            if (what == Do::cancel) button = {{"wait", [this, id = f->id] { ask_in(id); }}};
            else if (what == Do::join || what == Do::watch) button = {{what == Do::join ? "join" : "watch", [this, id = f->id, what] { busy_ = "join", client_.join(id, what == Do::watch); }}};
            else if (what == Do::invite) button = {{"plus", [this, id = f->id] { ask_in(id); }}};
            const std::string no_button = button.empty() ? "<div class=\"noib\"></div>" : ""; // (its place kept: the bars in one column)
            row("f " + f->id, group ? "" : "dim", face(f->pic, "", !group) + label(f->shown(), detail, !f->nick.empty() ? f->name : twin ? f->tail : "", flag(f->country)) + (group && f->ms >= 0 ? signal_bars_rml(signal_bars(f->ms), ratio_) + no_button : ""),
                [this, id = f->id] { go({.page = Page::friend_, .id = id}); }, std::move(button));
        }
    }
    if (l.friends.empty()) words("No friends yet.");
}

void FriendsPanel::tab_me(const net::FriendsClient::View& v) {
    const auto& me = v.list.me;
    if (!v.known) return tab_friends(v);
    who(me.name, me.pic, {v.state != State::online ? "No connection" : me.online ? "Online" : "Shown as offline"}, me.show_country ? me.country : "");
    if (me.renamed) words("Your name was taken away. Please choose another.", true);
    act("face", "Name and picture", [this] {
        At at{.page = Page::rename, .pic = view_.list.me.pic};
        at.text = view_.list.me.renamed ? "" : view_.list.me.name;
        go(at);
    }, "Change");
    toggle(me.online ? "eye" : "eye-off", "Show me as online", me.online, "online");
    if (!me.online) words("Friends see when you turned this off.");
    toggle("pin", "Show my country", me.show_country, "show_country");
    toggle("join", "Friends can join my game", me.join, "join");
    words(me.join ? "Private rooms too. Off: only by invite." : "Only friends you invite.");
    section("Your friend code");
    auto copy = [this, code = me.code] {
        SDL_SetClipboardText(code.c_str());
        host_.say("FRIEND CODE COPIED");
    };
    row("code", "a", label(me.code.substr(0, 4) + "-" + me.code.substr(std::min<std::size_t>(4, me.code.size()))) + icon("copy"), copy);
    words("Share it to add friends.");
    act("user", "Account", [this] { go({.page = Page::account}); }, me.recovery || me.discord ? ">" : "Add a login");
}

void FriendsPanel::no_account(const net::FriendsClient::View& v) {
    if (v.logged_out == "deleted") words("This account was deleted on another device.");
    else if (v.logged_out == "others") words("You were logged out from another device.");
    else if (v.logged_out == "key") words("This device is logged out of its account.");
    auto log_in = [this] { go({.page = Page::login}); };
    if (v.saved.empty()) {
        if (have_faces) { // (three of the fighters)
            rml_ += "<div class=\"trio\">";
            for (const auto& [pic, cls] : {std::pair{6, "side"}, std::pair{5, "mid"}, std::pair{7, "side"}})
                rml_ += "<div class=\"" + std::string(cls) + "\" style=\"decorator: image(face-" + std::to_string(pic) + "-large cover);\"></div>";
            rml_ += "</div><div class=\"wt\" style=\"text-align: center;\">Play with your friends</div>";
        } else centre("people", "Play with your friends", "");
        for (const auto& [i, t] : {std::pair{"people", "See who is online"}, std::pair{"plus", "Invite them to your game"}, std::pair{"join", "Join or watch theirs"}})
            rml_ += "<div class=\"wl\">" + icon(i) + "<span>" + t + "</span></div>";
        main_button("", "Create account", [this] {
            At at{.page = Page::create};
            at.text = host_.player_name ? net::names::clean(host_.player_name()) : "";
            go(at);
        });
        quiet_button("I have an account", log_in);
    } else if (v.saved.size() == 1) {
        const auto& s = v.saved.front();
        rml_ += "<div style=\"height: 34dp;\"></div>" + face(s.pic, "saved") + "<div class=\"wt\" style=\"text-align: center;\">" + escape(s.name) +
                "</div><div class=\"pn\" style=\"text-align: center;\">You are logged out. Friends see you as offline.</div>";
        main_button("", "Log back in", [this, id = s.id] { client_.back(id); });
        quiet_button("Use another account", log_in);
    } else {
        section("Log back in as");
        for (const auto& s : v.saved)
            row("saved " + s.id, "", face(s.pic) + label(s.name, "On this device") + "<span class=\"val\">&gt;</span>", [this, id = s.id] { client_.back(id); });
        main_button("", "Use another account", log_in);
    }
}

void FriendsPanel::page_body(const net::FriendsClient::View& v, At& at) {
    const auto& me = v.list.me;
    const auto& l = v.list;
    auto find = [](const auto& list, const std::string& id) {
        const auto it = std::find_if(list.begin(), list.end(), [&](const auto& x) { return x.id == id; });
        return it == list.end() ? nullptr : &*it;
    };
    switch (at.page) {
    case Page::friend_: {
        const auto* f = find(l.friends, at.id);
        if (!f) return;
        const bool on = v.state == State::online && f->online;
        std::vector<std::string> lines{on ? playing_text(*f) : v.state != State::online && f->online ? "No connection" : f->seen_known ? last_seen_text(since(f->seen)) : "Offline"};
        lines.push_back(f->nick.empty() ? "Friend code ends in " + f->tail : "Their name: " + f->name);
        if (on && f->ms >= 0) lines.push_back("About " + std::to_string(f->ms) + " ms from you");
        who(f->shown(), f->pic, lines, f->country);
        if (on) {
            const auto what = doable(*f);
            const bool here = in_room() != FriendsHost::Room::none;
            if (what == Do::cancel) act("x", "Cancel the invite", [this, id = f->id] { ask_in(id); });
            if (what == Do::invite) act("plus", here ? "Invite to your room" : "Invite to a game", [this, id = f->id] { ask_in(id); }, here ? "" : ">");
            if (f->join && can_enter(f->kind)) act("join", "Join their game", [this, id = f->id] { busy_ = "join", client_.join(id, false); });
            if (f->watch && can_enter(f->kind)) act("watch", "Watch their game", [this, id = f->id] { busy_ = "join", client_.join(id, true); });
        }
        act("tag", "Nickname", [this, id = f->id, nick = f->nick] { go({.page = Page::nick, .id = id, .text = nick}); }, f->nick.empty() ? "Add" : "Change");
        act("unfriend", "Remove friend", [this, id = f->id] { client_.remove(id); });
        act("ban", "Block", [this, id = f->id] { client_.block(id); });
        act("flag", "Report player", [this, id = f->id, name = f->shown(), pic = f->pic] { go({.page = Page::report, .id = id, .name = name, .pic = pic}); });
        break;
    }
    case Page::nick: {
        const auto* f = find(l.friends, at.id);
        if (!f) return;
        who(f->shown(), f->pic, {f->nick.empty() ? "Friend code ends in " + f->tail : "Their name: " + f->name}, f->country);
        field("Your nickname for them", at.text, "Type a nickname");
        words("Only you see it. Empty: their own name.");
        main_button("", "Save", [this, id = f->id] { busy_ = "nick", client_.nick(id, net::names::clean(pages_.back().text)); });
        break;
    }
    case Page::how: {
        const auto* f = find(l.friends, at.id);
        if (!f) return;
        who("Invite " + f->shown(), f->pic, {l.me.join ? "Opens a private room your friends can join" : "Opens a private room, only by invite"});
        if (host_.network_play) act("globe", "Network play", [this, id = f->id] { open_for(id, false); });
        act("cable", "Arcade link", [this, id = f->id] { open_for(id, true); });
        // (an Arcade link's reach: docs/direct-connect.md)
        const std::string far = "Arcade link: about " + std::to_string(f->ms) + " ms to them, ";
        words(f->ms < 0 ? "Arcade link is for friends very close." : f->ms < 10 ? "Arcade link: close enough." : far + (f->ms <= 20 ? "may be slow." : "too far."));
        break;
    }
    case Page::invite: {
        const auto* f = find(l.friends, at.id);
        const auto* i = find(l.invites, at.id);
        if (!f || !i) return;
        who(f->shown(), f->pic, {i->kind == "direct" ? "Invites you to an Arcade link" : "Invites you to a game", std::to_string(i->taken) + " of " + std::to_string(i->seats) + " players"}, f->country);
        act("check", "Join", [this, id = at.id] { take_invite(id); });
        act("x", "Not now", [this, id = at.id] { client_.answer_invite(id, false); });
        if (const std::string ends = host_.game_ends ? host_.game_ends() : ""; !ends.empty()) words(ends);
        words("They are not told if you say no.");
        break;
    }
    case Page::request: {
        who(at.name, at.pic, {"Wants to be your friend"});
        act("check", "Accept", [this, id = at.id] { client_.accept(id); });
        act("x", "Decline", [this, id = at.id] { client_.decline(id); });
        act("flag", "Report player", [this, id = at.id, name = at.name, pic = at.pic] { go({.page = Page::report, .id = id, .name = name, .pic = pic}); });
        words("They are not told if you decline.");
        break;
    }
    case Page::report: {
        who(at.name, at.pic, {"They are not told"});
        section("What is wrong?");
        const char* const kWhy[] = {"Bad name", "Rude or threatening", "Pretending to be someone else"};
        for (int i = 0; i < 3; ++i)
            row(kWhy[i], "a", label(kWhy[i]) + (at.reason == i ? icon("check") : ""), [this, i] { pages_.back().reason = i, dirty_ = true; });
        section("Also");
        row("block", "a", icon("ban") + label("Block " + at.name) + switch_rml(at.on),
            [this] { pages_.back().on = !pages_.back().on, dirty_ = true; });
        spots_.back().turned = at.on;
        words("We get their name and your reason.");
        main_button("", "Send report", [this] {
            const At& r = pages_.back();
            if (r.reason < 0) return host_.say("CHOOSE WHAT IS WRONG FIRST");
            busy_ = "report", client_.report(r.id, r.reason, r.on);
        });
        break;
    }
    case Page::account: {
        const int others = std::max(0, me.devices - 1);
        section("Log in on another device with");
        login_ways();
        if (!me.recovery && !me.discord) words("Set one up, or you lose this account with this device.");
        section("This device");
        act("out", "Log out", [this] { client_.leave(); });
        act("device-x", "Remove from this device", [this] { go({.page = Page::remove}); });
        section("Everywhere");
        act("devices", "Log out other devices", [this, others] { others ? go({.page = Page::others}) : host_.say("NO OTHER DEVICE IS LOGGED IN"); },
            others ? std::to_string(others) : "None");
        act("ban", "Blocked players", [this] { client_.blocked(); }, ">");
        act("trash", "Delete account", [this] { go({.page = Page::erase}); });
        break;
    }
    case Page::code_have:
        centre("key", "You have a code", "Lost it? Make a new one. The old one stops working.");
        act("key", "Make a new code", [this] { pages_.pop_back(), go({.page = Page::code_new}); }); // (in its place: Back goes to Account)
        break;
    case Page::code_new:
        if (at.code.empty()) {
            centre("key", "Making your code", "");
            break;
        }
        words("Save it now. It is shown only once.");
        rml_ += "<div class=\"big4\">";
        for (std::size_t i = 0; i < 16; i += 4)
            rml_ += (i == 8 ? "<br/><span>" : "<span>") + escape(at.code.substr(std::min(i, at.code.size()), 4)) + "</span>";
        rml_ += "</div>";
        act("copy", "Copy", [this, code = at.code] {
            SDL_SetClipboardText(code.c_str());
            host_.say("RECOVERY CODE COPIED");
        });
        act("save", "Save to a file", [this, code = at.code] {
            const std::string name = host_.save_code ? host_.save_code(code) : "";
            host_.say(name.empty() ? "THE FILE CAN'T BE WRITTEN" : "SAVED: " + name);
        });
        words("Never share it. Anyone with it can log in as you.");
        main_button("", "I saved it", [this] { back(); });
        break;
    case Page::remove:
        if (me.recovery || me.discord) {
            who(me.name, me.pic, {"Leaves this device only"});
            if (me.discord) words(std::string("Your account and friends are kept. Log back in with Discord") + (me.recovery ? " or your recovery code." : "."));
            else {
                words("Your account and friends are kept. You will need your recovery code to log back in. Do you have it?");
                act("key", "Make a new code", [this] { go({.page = Page::code_new}); });
            }
            main_button("", "Remove from this device", [this] { busy_ = "forget", client_.forget_device(); });
        } else {
            centre("warn", "You could not get back in", "This account has no way to log in yet. Set one up first, or " + me.name + " and your friends are lost for good.");
            login_ways();
        }
        break;
    case Page::others:
        who(me.name, me.pic, {"Logged in on " + std::to_string(std::max(0, me.devices - 1)) + " other device" + (me.devices == 2 ? "" : "s")});
        if (!me.recovery && !me.discord) words("They could not log back in: this account has no login set up yet.");
        else words(std::string("They need ") + (me.discord ? me.recovery ? "Discord or your recovery code" : "Discord" : "your recovery code") + " to log back in.");
        if (me.recovery) {
            words("Someone knows your code? Make a new one.");
            act("key", "Make a new code", [this] { go({.page = Page::code_new}); });
        }
        act("x", "Cancel", [this] { back(); });
        main_button("", "Log out other devices", [this] { busy_ = "others", client_.log_out_others(); });
        break;
    case Page::erase:
        who(me.name, me.pic, {"Deleted on every device"});
        words("Your name, friends and friend code are deleted for good. Nobody can bring them back.");
        act("check", "Keep my account", [this] { back(); });
        act("device-x", "Only remove from this device", [this] { pages_.back() = {.page = Page::remove}, dirty_ = true; });
        main_button("", "Hold to delete", {}, true);
        break;
    case Page::blocked:
        if (at.players.empty()) words("Nobody is blocked.");
        for (const auto& p : at.players)
            row("p " + p.id, "", face(p.pic) + label(p.name) + "<span class=\"val\">Unblock</span>", [this, id = p.id] { client_.unblock(id); });
        break;
    case Page::add:
        if (!me.code.empty()) words("Your code: " + me.code.substr(0, 4) + "-" + me.code.substr(std::min<std::size_t>(4, me.code.size())));
        act("keyboard", "Type a code", [this] { go({.page = Page::friend_code}); });
        act("copy", "Copy my code", [this] {
            SDL_SetClipboardText(view_.list.me.code.c_str());
            host_.say("FRIEND CODE COPIED");
        });
        if (!l.sent.empty()) {
            section("Sent, " + std::to_string(l.sent.size()));
            for (const auto& r : l.sent)
                row("r " + r.id, "", face(r.pic) + label(r.name, sent_text(since(r.at))), [this, r] { go({.page = Page::sent, .id = r.id, .name = r.name, .pic = r.pic}); },
                    {{"x", [this, id = r.id] { client_.cancel(id); }}});
            words("Requests end after 30 days.");
        }
        break;
    case Page::friend_code:
        slots(at.text, 2, !at.bad.empty());
        code_keys();
        words(at.bad.empty() ? "It is on your friend's profile." : at.bad, !at.bad.empty());
        main_button("", "Find player", [this] { send_code(); });
        break;
    case Page::found:
        who(at.name, at.pic, {"Is this your friend?"});
        act("keyboard", "Try another code", [this] { pages_.back() = {.page = Page::friend_code}, dirty_ = true; });
        main_button("", "Send request", [this] { busy_ = "ask", client_.ask(pages_.back().code); });
        break;
    case Page::sent: {
        const auto* r = find(l.sent, at.id);
        who(at.name, at.pic, {r ? sent_text(since(r->at)) : ""});
        act("x", "Cancel the request", [this, id = at.id] { client_.cancel(id); });
        break;
    }
    case Page::code_in:
        slots(at.text, 4, !at.bad.empty());
        code_keys();
        words(at.bad.empty() ? "It has no 0, 1, O or I." : at.bad, !at.bad.empty());
        main_button("", "Log in", [this] { send_code(); });
        break;
    case Page::create:
    case Page::rename: {
        const bool create = at.page == Page::create;
        who(at.text, at.pic, {"This is how friends see you"}, !create && me.show_country ? me.country : "");
        field("Your name", at.text, "Type a name");
        if (!at.bad.empty()) words(at.bad, true);
        if (have_faces) section("Your picture"), pictures(at.pic);
        main_button("", create ? "Create account" : "Save", [this] { send_name(); });
        break;
    }
    case Page::made:
        who(me.name, me.pic, {"You are online"}, me.show_country ? me.country : "");
        section("Your friend code");
        row("code", "a", label(me.code.substr(0, 4) + "-" + me.code.substr(std::min<std::size_t>(4, me.code.size()))) + icon("copy"), [this] {
            SDL_SetClipboardText(view_.list.me.code.c_str());
            host_.say("FRIEND CODE COPIED");
        });
        words("Share it to add friends.");
        section("Keep your account");
        login_ways();
        words("For a new or lost device. Or later, in Account.");
        main_button("", "Go to friends", [this] { home(0); });
        break;
    case Page::unsaved: {
        const At& form = pages_[pages_.size() - 2];
        const auto* f = find(l.friends, form.id);
        const std::string text = net::names::clean(form.text);
        who(!text.empty() ? text : f ? f->name : me.name, f ? f->pic : form.pic, {"Not saved yet"});
        act("x", "Don't save", [this] {
            pages_.pop_back();
            left();
        });
        words("Go back to keep editing.");
        main_button("", "Save", [this] {
            pages_.pop_back(), dirty_ = true;
            const At& p = pages_.back();
            if (p.page == Page::nick) busy_ = "nick", client_.nick(p.id, net::names::clean(p.text));
            else send_name();
            if (busy_.empty()) leave_ = Leave::stay; // (no name typed: back at its field)
        });
        break;
    }
    case Page::discord: {
        const bool in = at.name == "in";
        rml_ += "<div class=\"cen\">" + icon("discord", " own") + "<div class=\"wt\">Look at your browser</div><div class=\"pn\">" +
                (in ? "Log in on Discord's page." : "Say yes on Discord's page.") + "</div><div class=\"dts\"><div></div><div class=\"d1\"></div><div class=\"d2\"></div></div></div>";
        act("again", "Open the page again", [this] { if (!view_.page.empty() && host_.open_page) host_.open_page(view_.page); });
        act("x", "Cancel", [this] { back(); });
        if (!in) words("Only for login. Your Discord name stays private.");
        break;
    }
    case Page::linked:
        rml_ += "<div class=\"cen\">" + icon("discord", " own") + "<div class=\"wt\">Linked</div><div class=\"pn\">You can log in with Discord on any device.</div></div>";
        act("unlink", "Unlink", [this] { busy_ = "unlink", client_.unlink_discord(); });
        if (!me.recovery) words("This is your only way to log in on another device.");
        break;
    case Page::nobody:
        rml_ += "<div class=\"cen\">" + icon("discord", " own") + "<div class=\"wt\">No account found</div><div class=\"pn\">This Discord is not linked to an account here.</div></div>";
        act("discord", "Try another Discord", [this] { pages_.pop_back(), start_discord(); });
        act("key", "Use a recovery code", [this] { pages_.back() = {.page = Page::code_in}, dirty_ = true; });
        words("Made an account on another device? Link Discord there first, in Account.");
        main_button("", "Create account", [this] {
            At make{.page = Page::create, .id = "discord"};
            make.text = host_.player_name && view_.saved.empty() ? net::names::clean(host_.player_name()) : "";
            go(make);
        });
        break;
    case Page::login:
        section("Log in with");
        if (host_.discord) act("discord", "Discord", [this] { start_discord(); }, ">", "Opens your browser");
        act("key", "Recovery code", [this] { go({.page = Page::code_in}); }, ">", "16 letters and numbers");
        words("Set up first on your other device, in Account.");
        if (host_.discord) words("Discord is for ages 13 and up.");
        if (host_.open_page) act("shield", "Privacy", [this] { host_.open_page(client_.privacy_page()); });
        if (!view_.saved.empty()) {
            section("Or start again");
            act("user-plus", "Create a new account", [this] { go({.page = Page::create}); });
        }
        break;
    case Page::letters: {
        letter_page(at);
        main_button("", "OK", [this] { back(); }); // (B the same: nothing typed is lost)
        break;
    }
    }
}

// The ways back into this account from another device.
void FriendsPanel::login_ways() {
    const auto& me = view_.list.me;
    const bool discord = host_.discord || me.discord;
    if (discord)
        act("discord", "Discord", [this] {
            if (view_.list.me.discord) go({.page = Page::linked});
            else start_discord();
        }, me.discord ? "Linked" : "Link", "One press on a new device");
    act("key", "Recovery code", [this] { go({.page = view_.list.me.recovery ? Page::code_have : Page::code_new}); }, me.recovery ? "Made" : "Make",
        discord ? "Works without Discord" : "16 letters and numbers");
}

void FriendsPanel::start_discord() {
    go({.page = Page::discord, .name = view_.state == State::no_account ? "in" : ""});
    client_.discord();
}

// ---- The letter pages (a controller) ----

namespace {
// A row's letters, a space where it has none (UTF-8).
std::vector<std::string> cells_of(const char* row) {
    std::vector<std::string> cells;
    for (std::size_t at = 0; row[at];) {
        std::string c;
        net::names::put(c, net::names::next(row, at));
        cells.push_back(c == " " ? "" : c);
    }
    return cells;
}
constexpr const char* kLetterTabs[] = {"ABC", "あ", "ア", "中", "123"};
constexpr int kKana = 1, kKatakana = 2, kChinese = 3;
constexpr const char* kWays[kChineseWays] = {"拼音", "注音", "倉頡", "速成"};
constexpr const char *kTraditional = "繁體", *kSimplified = "简体"; // (the letters shown now; pressed: the other)
constexpr const char* kAdd = "+"; // (letter_key: "+陳" a letter, "=3" the picks' third, ">" more of them)
} // namespace

std::vector<Pick> FriendsPanel::picks(const At& at) const {
    if (at.letters == kChinese) return chinese_picks(static_cast<ChineseWay>(way_), at.keys, simplified_);
    return at.letters == kKana ? kanji_picks(at.text) : std::vector<Pick>{};
}

void FriendsPanel::letter_page(At& at) {
    const bool chinese = at.letters == kChinese, parts = chinese && way_ >= static_cast<int>(ChineseWay::cangjie);
    std::string keys = at.keys;
    if (parts) {
        keys.clear();
        for (const char k : at.keys) keys += cangjie_part(k);
    }
    rml_ += "<div class=\"nb\"><span>" + escape(at.text) + "</span>";
    if (!keys.empty() || !composing_.empty()) rml_ += "<span class=\"making\">" + escape(keys + composing_) + "</span>";
    rml_ += "<span class=\"cur\">|</span><div class=\"used\">" + net::names::used_text(at.text, at.letters >= kKana && at.letters <= kChinese) + "</div></div>";
    rml_ += "<div class=\"lt\"><div class=\"kc two\">LB</div>";
    for (int i = 0; i < 5; ++i) rml_ += "<div class=\"l1" + std::string(i == at.letters ? " c" : "") + "\" id=\"l" + std::to_string(i) + "\">" + kLetterTabs[i] + "</div>";
    rml_ += "<div class=\"kc two\">RB</div><div id=\"lbar\"></div></div>";
    if (chinese) {
        rml_ += "<div class=\"mt\"><div class=\"kc\">X</div>";
        for (int i = 0; i < kChineseWays; ++i) rml_ += "<div class=\"m1" + std::string(i == way_ ? " c" : "") + "\" id=\"m" + std::to_string(i) + "\">" + kWays[i] + "</div>";
        rml_ += "</div>";
    }
    auto grid_of = [this](const std::vector<std::string>& cells, const std::function<std::string(const std::string&)>& what, const char* cls, const std::string& key) {
        grid(cells, [this, what](const std::string& c) { letter_key(what(c)); }, cls, key);
    };
    auto add = [](const std::string& c) { return kAdd + c; };
    // What can be picked: ten, or nine and the way to the next nine.
    if (chinese || at.letters == kKana) {
        const std::vector<Pick> all = picks(at);
        if (all.empty()) {
            rml_ += "<div class=\"ph\"></div>"; // (their row kept: the keys stay where they are)
        } else {
            if (at.more >= all.size()) at.more = 0;
            const bool more = all.size() > 10;
            std::vector<std::string> cells;
            for (std::size_t i = 0; i < (more ? 9u : 10u); ++i) cells.push_back(at.more + i < all.size() ? all[at.more + i].letter : "");
            if (more) cells.push_back("›");
            grid_of(cells, [](const std::string& c) { return c == "›" ? ">" : "=" + c; }, " sg", "picks");
        }
    }
    static const std::vector<const char*> kRows[] = {{"ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ-_. "},
                                                     {"あかさたなはまやらわ", "いきしちにひみ り ", "うくすつぬふむゆるを", "えけせてねへめ れー", "おこそとのほもよろん"},
                                                     {"アカサタナハマヤラワ", "イキシチニヒミ リ ", "ウクスツヌフムユルヲ", "エケセテネヘメ レー", "オコソトノホモヨロン"},
                                                     {"ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ    "},
                                                     {"1234567890", "-_.       "}},
                                         kBopomofo{"ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎ", "ㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘ", "ㄙㄧㄨㄩㄚㄛㄜㄝㄞㄟ", "ㄠㄡㄢㄣㄤㄥㄦ   "},
                                         kCangjie{"手田水口廿卜山戈人心", "日尸木火土竹十大中 ", " 難金女月弓一   "}; // (as on a keyboard: Q W E ...)
    const auto& rows = !chinese ? kRows[at.letters] : way_ == static_cast<int>(ChineseWay::bopomofo) ? kBopomofo : parts ? kCangjie : kRows[kChinese];
    for (std::size_t i = 0; i < rows.size(); ++i) grid_of(cells_of(rows[i]), add, "", "row" + std::to_string(i));
    auto word = [](const std::string& c) { return c; };
    if (at.letters == kKana || at.letters == kKatakana) grid_of({"Delete", "゛゜小"}, word, " w", "words");
    else if (chinese) grid_of({"Delete", simplified_ ? kSimplified : kTraditional}, word, " w", "words");
    else grid_of({"Delete", "Space"}, word, " w", "words");
}

void FriendsPanel::letter_tab(int n) {
    At& at = pages_.back();
    letters_was_ = at.letters;
    at.letters = (n + 5) % 5, at.keys.clear(), at.more = 0;
    chosen_ = 0, cell_ = 0, at.chosen = 0, at.scroll = 0, dirty_ = true;
}

void FriendsPanel::chinese_way(int n) {
    way_ = (n + kChineseWays) % kChineseWays;
    pages_.back().keys.clear(), pages_.back().more = 0, dirty_ = true;
    if (host_.chose_chinese_way) host_.chose_chinese_way(way_);
}

// A key of the letter pages: "+" and a letter, "=" and one of the picks, ">" more of those, or Delete, Space, ゛゜小.
void FriendsPanel::letter_key(const std::string& what) {
    At& at = pages_.back();
    const std::string letter = what.substr(1);
    dirty_ = true;
    if (what == ">") {
        at.more += 9;
        return;
    }
    if (what[0] == '=') {
        const auto all = picks(at);
        const auto p = std::find_if(all.begin(), all.end(), [&](const Pick& x) { return x.letter == letter; });
        if (p == all.end()) return;
        std::string text = at.text;
        for (std::size_t i = 0; i < p->takes; ++i) net::names::rub_out(text);
        if (net::names::width(text) + 2 > net::names::kWidth) return host_.say("A NAME CAN'T BE LONGER");
        at.text = text + letter, at.keys.clear(), at.more = 0;
        return;
    }
    at.more = 0;
    if (what == "Delete") return rub_out();
    if (what == kTraditional || what == kSimplified) {
        simplified_ = !simplified_;
        if (picks(at).empty()) at.keys.clear(); // (typed for a letter the other hasn't)
        if (host_.chose_chinese_simplified) host_.chose_chinese_simplified(simplified_);
        return;
    }
    if (what == "Space") return type(" ");
    if (what == "゛゜小") {
        at.text = next_kana(at.text);
        return;
    }
    if (at.letters != kChinese) return type(letter);
    std::string key = letter;
    if (way_ == static_cast<int>(ChineseWay::pinyin)) key = std::string(1, static_cast<char>(letter[0] - 'A' + 'a'));
    if (way_ >= static_cast<int>(ChineseWay::cangjie))
        for (char k = 'A'; k <= 'Y'; ++k)
            if (cangjie_part(k) == letter) key = std::string(1, k);
    std::string keys = at.keys;
    if (way_ == static_cast<int>(ChineseWay::quick) && keys.size() == 2) keys.clear(); // (the next letter's)
    keys += key;
    if (chinese_picks(static_cast<ChineseWay>(way_), keys, simplified_).empty()) return host_.say("NO LETTER IS TYPED THAT WAY");
    at.keys = keys;
}

void FriendsPanel::body(const net::FriendsClient::View& v) {
    if (v.state == State::resting || v.state == State::turned_off) {
        const std::string at = clock_in(Seconds(v.again - Clock::now()).count());
        if (v.state == State::resting) centre("hourglass", "Back at " + at, "Today's limit is reached. It comes back by itself.");
        else centre("hourglass", "Friends are off for now", "It comes back by itself.");
        act("back", "Back to the menu", [this] { set_open(false, false); });
        return words("You can still play. Friends can join by room code.");
    }
    if (!pages_.empty()) return page_body(v, pages_.back());
    if (v.state == State::no_account) return no_account(v);
    if (tab_ == 0) tab_friends(v);
    else tab_me(v);
    if (v.known) main_button("add-player", "Add friend", [this] { go({.page = Page::add}); });
}

void FriendsPanel::header() {
    const auto s = view_.state;
    const bool tabs = pages_.empty() && s != State::no_account && s != State::resting && s != State::turned_off;
    static const std::string kTitles[] = {"", "Nickname", "Report player", "", "Account", "Recovery code", "Recovery code", "Recovery code", "Add friend", "Friend code",
                                          "Add friend", "Request sent", "Other devices", "Invite", "Invite", "Remove account", "Delete account", "Blocked players", "Name and picture", "Create account",
                                          "Account ready", "Name", "Unsaved changes", "Discord", "Discord", "Log in", "Log in"};
    const bool made = !pages_.empty() && pages_.back().page == Page::made;
    std::string id = tabs ? "tabs" : pages_.empty() ? "none" : "page" + std::to_string(static_cast<int>(pages_.back().page));
    const bool shown = view_.state == State::online && view_.list.me.online;
    id += std::to_string(static_cast<int>(device_)) + (tabs ? "f" + std::to_string(view_.list.me.pic) + (shown ? "+" : "-") : "");
    // (the line under the tabs: from where it is now, the header made again (another device's keys) or not)
    float line_left = -1, line_width = 0;
    if (Rml::Element* bar = el("fbar"); bar && !head_id_.empty()) line_left = bar->GetOffsetLeft(), line_width = bar->GetOffsetWidth();
    const bool again = id != head_id_;
    if (again) {
        head_id_ = id;
        const bool pad = device_ == Device::pad;
        std::string r;
        if (tabs)
            r = "<div class=\"kc" + std::string(pad ? " two" : "") + "\">" + (pad ? "LB" : "Q") + "</div><div class=\"pt\" id=\"t0\">" + icon("people") +
                "</div><div class=\"pt\" id=\"t1\"><div class=\"mine\">" + face(view_.list.me.pic, "round", !shown) + "<div class=\"fdot\" id=\"fdot\"></div></div></div><div class=\"kc" +
                (pad ? " two" : "") + "\">" + (pad ? "RB" : "E") + "</div><div id=\"fbar\"></div>";
        else if (pages_.empty() || made)
            r = "<div class=\"tt alone\">" + std::string(made ? "Account ready" : "Friends") + "</div>";
        else
            r = "<div id=\"fback\">" + (device_ == Device::touch ? icon("back") : std::string()) + "<div class=\"kc\">" + std::string(pad ? "B" : "Esc") + "</div><span>Back</span></div><div class=\"tt\">" +
                kTitles[static_cast<std::size_t>(pages_.back().page)] + "</div>";
        el("ft")->SetInnerRML(r);
    }
    if (tabs) {
        for (int i = 0; i < 2; ++i)
            if (Rml::Element* t = el("t" + std::to_string(i))) t->SetClass("c", i == tab_);
        if (Rml::Element* d = el("fdot")) d->SetClass("on", s == State::online && view_.list.me.online);
        doc_->UpdateDocument();
        if (Rml::Element *t = el("t" + std::to_string(tab_)), *bar = el("fbar"); t && bar) { // (as wide as its tab; it slides there from the last one)
            const Rml::Property left(t->GetOffsetLeft(), Rml::Unit::PX), width(t->GetOffsetWidth(), Rml::Unit::PX);
            if (line_left < 0) bar->SetProperty(Rml::PropertyId::Left, left), bar->SetProperty(Rml::PropertyId::Width, width);
            else if (again || line_tab_ != tab_) {
                const Rml::Property left_was(line_left, Rml::Unit::PX), width_was(line_width, Rml::Unit::PX);
                const Rml::Tween ease(Rml::Tween::Cubic, Rml::Tween::Out);
                bar->Animate("left", left, kMotion, ease, 1, false, 0, &left_was);
                bar->Animate("width", width, kMotion, ease, 1, false, 0, &width_was);
            }
            line_tab_ = tab_;
        }
    }
}

void FriendsPanel::build() {
    // (a page about someone who is gone: closed)
    auto listed = [](const auto& list, const std::string& id) { return std::any_of(list.begin(), list.end(), [&](const auto& x) { return x.id == id; }); };
    if (view_.known)
        for (std::size_t i = 0; i < pages_.size(); ++i) {
            const At& p = pages_[i];
            const bool about_friend = p.page == Page::friend_ || p.page == Page::nick || p.page == Page::how;
            if ((about_friend && !listed(view_.list.friends, p.id)) || (p.page == Page::request && !listed(view_.list.requests, p.id)) ||
                (p.page == Page::invite && !listed(view_.list.invites, p.id)) ||
                (p.page == Page::sent && !listed(view_.list.sent, p.id))) {
                pages_.resize(i);
                break;
            }
        }
    const bool out = view_.state == State::no_account;
    std::erase_if(pages_, [&](const At& p) { 
        const bool either = p.page == Page::letters || p.page == Page::discord;
        return !either && out != (p.page == Page::create || p.page == Page::code_in || p.page == Page::nobody || p.page == Page::login);
    });
    if (!pages_.empty() && pages_.front().page == Page::letters) pages_.clear();

    const std::string id = page_id();
    const bool same = id == page_;
    // The place on each page kept, by what is highlighted.
    const std::string had = same && chosen_ < static_cast<int>(spots_.size()) ? spots_[static_cast<std::size_t>(chosen_)].key : "";
    Rml::Element* list = el("pl");
    const float scroll = list->GetScrollTop();
    if (!same) chosen_ = pages_.empty() ? (id[0] == 'l' ? tab_chosen_[tab_] : 0) : pages_.back().chosen;

    const std::string rml_was = std::move(rml_), foot_was = std::move(foot_);
    rml_.clear(), foot_.clear();
    std::vector<std::pair<std::string, std::string>> parts_was = std::move(parts_shown_);
    parts_shown_.clear(), spots_.clear();
    body(view_);
    if (!had.empty() && !busy_.empty() && had.starts_with("main ")) chosen_ = static_cast<int>(spots_.size()) - 1;
    else if (!had.empty()) {
        const auto at = std::find_if(spots_.begin(), spots_.end(), [&](const Spot& s) { return s.key == had; });
        if (at != spots_.end()) chosen_ = static_cast<int>(at - spots_.begin());
        // (a friend's page, "Watch their game" gone as they quit: up to the first row, never down onto "Remove friend")
        else if (!pages_.empty() && pages_.back().page == Page::friend_) chosen_ = 0;
    }
    chosen_ = std::clamp(chosen_, 0, std::max(0, static_cast<int>(spots_.size()) - 1));

    header();
    doc_->SetClass("two", std::count_if(spots_.begin(), spots_.end(), [](const Spot& s) { return s.foot; }) > 1);
    doc_->SetClass("none", foot_.empty());
    // (the button at the bottom first: the old one could have the id of a new row, which was then measured there)
    if (foot_ != foot_was || !same) el("pm")->SetInnerRML(foot_);
    if (rml_ != rml_was || !same) {
        for (const std::string& m : moving_)
            if (Rml::Element* e = el(m)) e->RemoveProperty("top"), e->RemoveProperty("left"), e->RemoveProperty("opacity");
        moving_.clear();
        el("pi")->SetInnerRML(rml_);
        doc_->UpdateDocument();
        switches_->page(id);
        for (std::size_t i = 0; i < spots_.size(); ++i)
            if (spots_[i].turned) switches_->shown(el("s" + std::to_string(i)), spots_[i].key, *spots_[i].turned);
        list->SetScrollTop(same ? scroll : pages_.empty() ? (id[0] == 'l' ? tab_scroll_[tab_] : 0) : pages_.back().scroll);
        // Motion: what moved slides, what is new comes in; another page comes in whole; between the tabs nothing moves.
        std::vector<std::pair<std::string, float>> now;
        for (const auto& [e, key] : parts_shown_)
            if (Rml::Element* x = el(e)) now.push_back({key, x->GetOffsetTop()});
        const Rml::Tween ease(Rml::Tween::Cubic, Rml::Tween::Out);
        auto slide = [&](const std::string& e, const char* side, float from, bool fade) {
            Rml::Element* x = el(e);
            if (!x) return;
            const Rml::Property at(from, Rml::Unit::PX), none(0.0f, Rml::Unit::NUMBER);
            if (from != 0) x->Animate(side, Rml::Property(0.0f, Rml::Unit::PX), kMotion, ease, 1, false, 0, &at);
            if (fade) x->Animate("opacity", Rml::Property(1.0f, Rml::Unit::NUMBER), kMotion, ease, 1, false, 0, &none);
            moving_.push_back(e);
        };
        if (same) {
            for (std::size_t i = 0; i < parts_shown_.size() && i < now.size(); ++i) {
                const auto w = std::find_if(was_.begin(), was_.end(), [&](const auto& x) { return x.first == now[i].first; });
                if (w == was_.end()) slide(parts_shown_[i].first, "left", dp(20), true);
                else if (std::abs(w->second - now[i].second) > 0.5f) slide(parts_shown_[i].first, "top", w->second - now[i].second, false);
            }
        } else if (!page_.empty() && !(id[0] == 'l' && page_[0] == 'l') && !(el("lbar") && page_.starts_with(id.substr(0, id.size() - 1)))) slide("pi", "left", id[0] == 'l' ? dp(-18) : dp(18), true);
        moving_until_ = Clock::now() + std::chrono::milliseconds(static_cast<int>(kMotion * 1000) + 60);
        was_ = std::move(now);
    }
    // (the letter pages' line, as wide as its tab: it slides from the last one's)
    if (Rml::Element* bar = el("lbar")) {
        doc_->UpdateDocument();
        Rml::Element *to = el("l" + std::to_string(pages_.back().letters)), *from = el("l" + std::to_string(letters_was_));
        bar->SetProperty(Rml::PropertyId::Width, Rml::Property(to->GetOffsetWidth(), Rml::Unit::PX));
        const Rml::Property at(from->GetOffsetLeft(), Rml::Unit::PX), end(to->GetOffsetLeft(), Rml::Unit::PX);
        if (from != to) bar->Animate("left", end, kMotion, Rml::Tween(Rml::Tween::Cubic, Rml::Tween::Out), 1, false, 0, &at);
        else bar->SetProperty(Rml::PropertyId::Left, end);
        letters_was_ = pages_.back().letters;
    }
    page_ = id;
    show_chosen(!same || (chosen_ < static_cast<int>(spots_.size()) && spots_[static_cast<std::size_t>(chosen_)].key != had));
}

// The one highlight: on the chosen row or button, only while the panel has the keys.
void FriendsPanel::show_chosen(bool scroll) {
    if (!doc_) return;
    for (std::size_t i = 0; i < spots_.size(); ++i) {
        const Spot& s = spots_[i];
        const bool here = focus_ && static_cast<int>(i) == chosen_;
        if (s.grid) {
            int near = -1; // (a row may have fewer: the nearest one with something in it)
            for (int c = 0; c < static_cast<int>(s.parts.size()); ++c)
                if (!s.empty[static_cast<std::size_t>(c)] && (near < 0 || std::abs(c - cell_) < std::abs(near - cell_))) near = c;
            for (int c = 0; c < static_cast<int>(s.parts.size()); ++c)
                if (Rml::Element* e = el("c" + std::to_string(i) + "_" + std::to_string(c))) e->SetClass("at", here && c == near);
        } else if (Rml::Element* e = el("s" + std::to_string(i))) e->SetClass("sel", here);
    }
    if (!pages_.empty()) pages_.back().chosen = chosen_;
    else if (!page_.empty() && page_[0] == 'l') tab_chosen_[tab_] = chosen_;
    if (!scroll || !focus_ || chosen_ >= static_cast<int>(spots_.size()) || spots_[static_cast<std::size_t>(chosen_)].foot) return;
    Rml::Element *list = el("pl"), *e = el("s" + std::to_string(chosen_));
    if (!list || !e) return;
    doc_->UpdateDocument();
    const float top = e->GetOffsetTop(), end = top + e->GetOffsetHeight(), view = list->GetClientHeight();
    if (chosen_ == 0) list->SetScrollTop(0); // (with the heading over it)
    else if (top < list->GetScrollTop()) list->SetScrollTop(top);
    else if (end > list->GetScrollTop() + view) list->SetScrollTop(end - view);
}

void FriendsPanel::update(float width, float height) {
    if (!doc_) return;
    const auto now = Clock::now();
    if (width != width_ || height != height_) {
        width_ = width, height_ = height, ratio_ = std::max(1.0f, height) / 720.0f;
        square_ = width / ratio_ < 1100;
        doc_->SetClass("sq", square_);
        head_id_.clear(), dirty_ = true; // (the tabs' line measured again)
    }
    news();
    if (!menu_ && !in_game_) return;
    if (!open_ && now > gone_at_) doc_->SetClass("gone", true);
    if (const bool up = open_ && SDL_ScreenKeyboardShown(window_); up != keyboard_up_) keyboard_up_ = up, doc_->SetClass("keys", up);
    if (client_.version() != seen_version_) seen_version_ = client_.version(), view_ = client_.view(), dirty_ = true;
    if (now - built_at_ > std::chrono::seconds(20)) dirty_ = true; // ("5 min ago")
    if (const auto r = in_room(); r != room_was_) room_was_ = r, dirty_ = true;
    if (!moving_.empty() && now > moving_until_) {
        for (const std::string& m : moving_)
            if (Rml::Element* e = el(m)) e->RemoveProperty("top"), e->RemoveProperty("left"), e->RemoveProperty("opacity");
        moving_.clear();
    }
    if (dirty_) {
        dirty_ = false, built_at_ = now;
        doc_->SetClass("pad", device_ == Device::pad), doc_->SetClass("touch", device_ == Device::touch);
        // The button: how many friends are online, a red number for the requests waiting, its key.
        const bool in = view_.state == State::online;
        const auto on = std::count_if(view_.list.friends.begin(), view_.list.friends.end(), [](const auto& f) { return f.online; });
        const std::size_t waiting = view_.list.requests.size() + view_.list.invites.size();
        const std::string key = menu_ ? (device_ == Device::pad ? "X" : SDL_GetScancodeName(list_key())) : host_.game_key ? host_.game_key() : "";
        const std::string b = icon("people") + (in ? "<span>" + std::to_string(on) + "</span>" : "") +
                              (in && waiting ? "<span class=\"bdg\">" + std::to_string(waiting) + "</span>" : "") +
                              (key.empty() ? "" : "<span class=\"kc\">" + escape(key) + "</span>");
        if (b != button_rml_) button_rml_ = b, el("fw")->SetInnerRML(b);
        if (open_) build();
    }
    place_text_input();
    if (holding_) {
        const double s = Seconds(now - hold_from_).count();
        if (Rml::Element* e = el("fhold")) { // (its front straight; round only where it meets the button's round end)
            const float w = kHoldRound + (kHoldWidth - kHoldRound) * static_cast<float>(std::clamp(s / kHoldToDelete, 0.0, 1.0));
            const std::string end = std::to_string(std::max(0.0f, w - (kHoldWidth - kHoldRound))) + "dp";
            e->SetProperty("width", std::to_string(w) + "dp");
            e->SetProperty("border-top-right-radius", end), e->SetProperty("border-bottom-right-radius", end);
        }
        if (s >= kHoldToDelete) hold(false), busy_ = "delete", client_.delete_account();
    }
}

// ---- The lobby's answers ----

void FriendsPanel::news() {
    while (const auto a = client_.next_answer()) answer(*a);
    while (const auto n = client_.next_notice()) {
        using Kind = net::FriendsList::Notice::Kind;
        if (n->kind == Kind::invite && !menu_) invite_new_ = n->id;
        const std::string key = host_.game_key ? upper(host_.game_key()) : "";
        host_.say(upper(n->name) + (n->kind == Kind::new_friend ? " IS YOUR FRIEND NOW" : n->kind == Kind::request ? " WANTS TO BE YOUR FRIEND" : menu_ ? " INVITES YOU TO A GAME" : key.empty() ? " INVITES YOU: OPEN THE MENU" : " INVITES YOU: PRESS " + key + " OR OPEN THE MENU"));
    }
    // The friend a room was opened for, asked in once friends can come in.
    if (!invite_next_.empty()) {
        const std::string code = host_.room_code ? host_.room_code() : "";
        if (!code.empty()) client_.invite(std::exchange(invite_next_, "")), dirty_ = true;
        else if (in_room() == FriendsHost::Room::none || Clock::now() > invite_next_until_) invite_next_.clear(), dirty_ = true;
    }
    // A login with Discord: its page opened as it comes; stopped once the player has left its pages.
    if (const auto v = client_.version(); v != news_version_) {
        news_version_ = v;
        const auto now = client_.view();
        discord_on_ = now.discord != net::FriendsClient::Discord::none;
        if (now.page != page_open_) {
            page_open_ = now.page;
            if (!page_open_.empty() && host_.open_page) host_.open_page(page_open_);
        }
    }
    if (discord_on_ && std::none_of(pages_.begin(), pages_.end(), [](const At& p) { return p.page == Page::discord || p.page == Page::nobody; }))
        discord_on_ = false, client_.stop_discord();
}

std::string FriendsPanel::error_text(const net::FriendsClient::Answer& a) const {
    const std::string& w = a.why;
    if (w == "wait") return wait_text(a.wait);
    if (w == "name") return "Please choose another name.";
    if (w == "code") return a.to == "enter" ? "Wrong code. Check it and try again." : "No player has this code.";
    if (w == "own") return "That is your own code.";
    if (w == "friend") return "You are friends already.";
    if (w == "blocked") return "You blocked this player.";
    if (w == "asked") return "They have not answered yet.";
    if (w == "friends") return "Your friends list is full.";
    if (w == "theirs") return "Their friends list is full.";
    if (w == "full") return a.to == "ask" ? "20 requests are waiting already." : "The list is full.";
    if (w == "who") return "That player is gone.";
    if (w == "nologin") return "Set up a login first, in Account.";
    if (w == "gone") return "You can't join them now.";
    if (w == "room") return "Your room isn't ready yet. Try again.";
    if (w == "seats") return a.to == "invite" ? "Your room is full." : "That room is full.";
    if (w == "started") return "That game has started.";
    if (w == "away") return "They are not online now.";
    if (w == "in") return "They are in your room.";
    if (w == "invited") return "They have not answered yet.";
    if (w == "many") return "8 invites are waiting already.";
    if (w == "ended" && a.to == "answer") return "That invite is over.";
    if (w == "taken") return "That Discord is another account's.";
    if (w == "later") return "Discord login is not on yet.";
    if (w == "cancelled") return "Discord login cancelled.";
    if (w == "ended") return a.to == "create" ? "The Discord login ended. Go back and try again." : "That took too long. Try again.";
    if (w == "fault" && a.to == "discord") return "Discord did not answer. Try again.";
    if (w == "file") return "The account's file can't be written.";
    if (w == "rest") return "Today's limit is reached. Try tomorrow.";
    if (w == "off") return "Friends are off for now.";
    if (w == "connection") return "No connection. Try again.";
    return "It didn't work. Try again.";
}

void FriendsPanel::answer(const net::FriendsClient::Answer& a) {
    if (busy_ == a.to) busy_.clear();
    dirty_ = true;
    view_ = client_.view(), seen_version_ = client_.version();
    At* top = pages_.empty() ? nullptr : &pages_.back();
    const auto on = [&](Page p) { return top && top->page == p; };
    if (a.to == "discord" && on(Page::discord)) {
        const bool in = top->name == "in";
        pages_.pop_back(), top = pages_.empty() ? nullptr : &pages_.back();
        if (host_.to_front) host_.to_front(); // (from the browser)
        if (a.why == "none") return pages_.push_back({.page = Page::nobody, .chosen = 99});
        if (a.why.empty()) {
            if (in) home(0), host_.say("LOGGED IN" + (view_.list.me.name.empty() ? std::string() : " AS " + upper(view_.list.me.name)));
            else host_.say("DISCORD LINKED");
            return;
        }
    }
    if (!a.why.empty()) {
        if (a.to == "set" || a.to == "nick") leave_ = Leave::stay; // (not saved: the page stays, with why)
        const std::string text = error_text(a);
        if (a.to == "blocked" && on(Page::blocked)) return;
        if ((a.to == "find" && on(Page::friend_code)) || (a.to == "enter" && on(Page::code_in)) || (a.to == "create" && on(Page::create)) ||
            (a.to == "set" && on(Page::rename))) {
            top->bad = text;
        } else {
            if (a.to == "recovery" && on(Page::code_new) && top->code.empty()) pages_.pop_back(); // (nothing to show)
            host_.say(upper(text));
        }
        return;
    }
    if (!a.kind.empty()) { // (a room's way in: its page shows how it goes)
        home(0), set_open(false, false);
        return host_.enter(a.code, a.kind, a.watch);
    }
    if (a.to == "invite") host_.say("INVITE SENT");
    else if (a.to == "create") pages_ = {At{.page = Page::made}}, tab_ = 0;
    else if (a.to == "enter" || a.to == "back") home(0), host_.say("LOGGED IN" + (view_.list.me.name.empty() ? std::string() : " AS " + upper(view_.list.me.name)));
    else if (a.to == "unlink") host_.say("DISCORD UNLINKED"), on(Page::linked) ? back() : void();
    else if (a.to == "leave") home(0), host_.say("LOGGED OUT");
    else if (a.to == "forget") home(0), host_.say("ACCOUNT REMOVED FROM THIS DEVICE");
    else if (a.to == "delete") home(0), host_.say("ACCOUNT DELETED");
    else if (a.to == "others") host_.say("OTHER DEVICES LOGGED OUT"), on(Page::others) ? back() : void();
    else if (a.to == "find" && on(Page::friend_code)) *top = At{.page = Page::found, .name = a.name, .code = a.code, .pic = a.pic}, chosen_ = 99; // (on the button)
    else if (a.to == "ask") {
        host_.say(on(Page::found) ? "REQUEST SENT TO " + upper(top->name) : "REQUEST SENT");
        if (on(Page::found)) back();
    } else if (a.to == "recovery" && on(Page::code_new)) top->code = a.code;
    else if (a.to == "blocked") {
        if (on(Page::account)) go({.page = Page::blocked, .players = a.players});
        else if (on(Page::blocked)) top->players = a.players;
    } else if (a.to == "unblock" && on(Page::blocked)) client_.blocked();
    else if (a.to == "nick") host_.say("NICKNAME SAVED"), on(Page::nick) ? left() : void();
    else if (a.to == "set" && on(Page::rename)) host_.say("SAVED"), left();
    else if (a.to == "report") {
        const bool block = top && top->on;
        host_.say(block ? "REPORT SENT, PLAYER BLOCKED" : "REPORT SENT");
        if (on(Page::report)) block ? home(0) : back();
    }
}

void FriendsPanel::send_name() {
    At& at = pages_.back();
    at.text = net::names::clean(at.text), dirty_ = true;
    if (at.text.empty()) return host_.say("TYPE A NAME FIRST"), choose(0);
    at.bad.clear();
    if (at.page == Page::create) return busy_ = "create", client_.create(at.text, at.pic, at.id == "discord");
    net::Json j = net::Json::object();
    const bool name = at.text != view_.list.me.name, pic = at.pic != view_.list.me.pic;
    if (!name && !pic) return back();
    if (name) j.set("name", at.text);
    if (pic) j.set("pic", at.pic);
    busy_ = "set", client_.set(std::move(j));
}

void FriendsPanel::send_code() {
    At& at = pages_.back();
    const bool in = at.page == Page::code_in;
    const std::size_t n = in ? kRecoveryCode : kFriendCode;
    if (at.text.size() < n) return host_.say("TYPE ALL " + std::to_string(n) + " FIRST");
    at.bad.clear(), dirty_ = true;
    if (in) busy_ = "enter", client_.enter(at.text);
    else busy_ = "find", client_.find(at.text);
}

// ---- Going from page to page ----

void FriendsPanel::go(At at) {
    if (!pages_.empty()) pages_.back().scroll = el("pl")->GetScrollTop();
    else if (!page_.empty() && page_[0] == 'l') tab_scroll_[tab_] = el("pl")->GetScrollTop();
    busy_.clear(), field_tapped_ = false;
    const bool make = at.page == Page::code_new;
    pages_.push_back(std::move(at));
    if (make) client_.recovery();
    dirty_ = true;
}

// A name, a picture or a nickname changed and not saved (nor being saved now).
bool FriendsPanel::unsaved() const {
    if (pages_.empty() || busy_ == "set" || busy_ == "nick") return false;
    const At& p = pages_.back();
    const std::string text = net::names::clean(p.text);
    if (p.page == Page::rename) return p.pic != view_.list.me.pic || (!text.empty() && text != view_.list.me.name);
    if (p.page != Page::nick) return false;
    return std::any_of(view_.list.friends.begin(), view_.list.friends.end(), [&](const auto& f) { return f.id == p.id && f.nick != text; });
}

// Before the page, the panel or the menu closes: true if the player is asked about unsaved changes first.
bool FriendsPanel::ask_first(Leave to) {
    if (pages_.empty() || !open_) return false;
    if (pages_.back().page == Page::letters) letters_done();
    if (pages_.back().page != Page::unsaved) {
        if (!unsaved()) return false;
        go({.page = Page::unsaved, .chosen = 99}); // (on Save)
    }
    leave_ = to;
    focus(true);
    return true;
}

// The form is done with (saved or not): the page closed, and what was closing with it.
void FriendsPanel::left() {
    const Leave to = std::exchange(leave_, Leave::stay);
    busy_.clear(), field_tapped_ = false;
    if (!pages_.empty()) pages_.pop_back();
    dirty_ = true;
    if (to == Leave::panel) set_open(false, false);
    else if (to == Leave::menu && close_menu) close_menu();
}

// The letter pages closed, the name typed there put into the form.
void FriendsPanel::letters_done() {
    const std::string text = net::names::clean(pages_.back().text);
    pages_.pop_back(), dirty_ = true;
    if (std::string* t = typed()) *t = text;
}

void FriendsPanel::close() {
    if (!ask_first(Leave::panel)) set_open(false, false);
}

void FriendsPanel::back() {
    if (!pages_.empty() && pages_.back().page == Page::letters) return busy_.clear(), letters_done();
    if (!pages_.empty() && pages_.back().page == Page::unsaved) leave_ = Leave::stay;
    else if (ask_first(Leave::page)) return;
    busy_.clear(), field_tapped_ = false;
    hold(false);
    if (pages_.empty()) return set_open(false, false);
    if (pages_.back().page == Page::made) return home(0);
    pages_.pop_back();
    dirty_ = true;
}

void FriendsPanel::home(int tab) {
    pages_.clear(), busy_.clear(), field_tapped_ = false;
    hold(false);
    tab_ = tab, tab_chosen_[tab] = 0, tab_scroll_[tab] = 0;
    dirty_ = true;
}

void FriendsPanel::next_tab(int d) {
    if (page_.empty() || page_[0] != 'l' || !pages_.empty()) return;
    tab_scroll_[tab_] = el("pl")->GetScrollTop();
    tab_ = (tab_ + d + 2) % 2, dirty_ = true;
}

void FriendsPanel::choose(int i, bool from_pointer) {
    if (i < 0 || i >= static_cast<int>(spots_.size()) || (i == chosen_ && focus_)) return;
    const bool field = on_field();
    chosen_ = i;
    if (!spots_[static_cast<std::size_t>(i)].field) field_tapped_ = false;
    if (field != on_field()) dirty_ = true; // (its cursor)
    show_chosen(!from_pointer);
}

void FriendsPanel::move(int d) {
    const int n = static_cast<int>(spots_.size());
    if (n) choose((chosen_ + d + n) % n);
}

// Left / Right: along a grid; else left is back to the menu, the panel staying open.
void FriendsPanel::across(int d) {
    if (chosen_ < static_cast<int>(spots_.size()) && spots_[static_cast<std::size_t>(chosen_)].grid) {
        const Spot& s = spots_[static_cast<std::size_t>(chosen_)];
        const int n = static_cast<int>(s.parts.size());
        cell_ = std::min(cell_, n - 1);
        do cell_ = (cell_ + d + n) % n;
        while (s.empty[static_cast<std::size_t>(cell_)]);
        show_chosen(false);
    } else if (d < 0 && !alone_) focus(false); // (alone over the game: no menu page to go to)
}

void FriendsPanel::press_chosen() {
    if (chosen_ >= static_cast<int>(spots_.size())) return;
    const Spot& s = spots_[static_cast<std::size_t>(chosen_)];
    if (s.hold) return hold(true);
    if (s.foot && !busy_.empty()) return;
    std::function<void()> f = s.press;
    if (s.grid) {
        int near = -1;
        for (int c = 0; c < static_cast<int>(s.parts.size()); ++c)
            if (!s.empty[static_cast<std::size_t>(c)] && (near < 0 || std::abs(c - cell_) < std::abs(near - cell_))) near = c;
        if (near >= 0) f = s.parts[static_cast<std::size_t>(near)];
    }
    if (f) f(), dirty_ = true; // (a copy: it may make the page again)
}

void FriendsPanel::hold(bool on) {
    if (on == holding_ || (on && !busy_.empty())) return;
    holding_ = on, hold_from_ = Clock::now();
    if (Rml::Element* e = el("fhold"); e && !on) e->SetProperty("width", "0");
}

// ---- Typing ----

bool FriendsPanel::typing_code() const { return !pages_.empty() && (pages_.back().page == Page::friend_code || pages_.back().page == Page::code_in); }

bool FriendsPanel::on_field() const { return focus_ && chosen_ < static_cast<int>(spots_.size()) && spots_[static_cast<std::size_t>(chosen_)].field; }

std::string* FriendsPanel::typed() {
    if (pages_.empty()) return nullptr;
    switch (pages_.back().page) {
    case Page::nick: case Page::rename: case Page::create: case Page::letters: case Page::friend_code: case Page::code_in: return &pages_.back().text;
    default: return nullptr;
    }
}

bool FriendsPanel::wants_text() const {
    if (!focused() || device_ == Device::pad) return false;
    if (device_ == Device::touch) return (on_field() && field_tapped_) || (typing_code() && SDL_HasScreenKeyboardSupport());
    return on_field() || (!pages_.empty() && pages_.back().page == Page::letters);
}

// Where the input method's list goes: under the box typed into.
void FriendsPanel::place_text_input() {
    if (!wants_text()) return composing_.clear();
    Rml::Element* box = typing_code() ? el("pl") : !pages_.empty() && pages_.back().page == Page::letters ? el("pi") : el("s" + std::to_string(chosen_));
    if (!box) return;
    const Rml::Vector2f at = box->GetAbsoluteOffset(Rml::BoxArea::Border);
    const float d = std::max(0.1f, SDL_GetWindowPixelDensity(window_));
    const SDL_Rect r{static_cast<int>(at.x / d), static_cast<int>(at.y / d), static_cast<int>(box->GetOffsetWidth() / d), static_cast<int>(dp(50) / d)};
    if (SDL_RectsEqual(&r, &text_at_)) return;
    text_at_ = r;
    SDL_SetTextInputArea(window_, &r, 0);
}

// ---- Rooms ----

// What a friend's round button does now. In a room, no other can be joined: only asking them in is left.
FriendsPanel::Do FriendsPanel::doable(const net::FriendsList::Friend& f) const {
    if (f.invited || f.id == invite_next_) return Do::cancel;
    if (can_enter(f.kind) && (f.join || f.watch)) return f.join ? Do::join : Do::watch;
    const bool in_one = f.kind == "room" || f.kind == "direct";
    return !in_one && in_room() != FriendsHost::Room::closed && host_.open_room ? Do::invite : Do::nothing;
}

void FriendsPanel::ask_in(const std::string& id) {
    const auto f = std::find_if(view_.list.friends.begin(), view_.list.friends.end(), [&](const auto& x) { return x.id == id; });
    if (f == view_.list.friends.end()) return;
    dirty_ = true;
    if (id == invite_next_) return invite_next_.clear();
    if (f->invited) return client_.uninvite(id);
    if (in_room() == FriendsHost::Room::none) return go({.page = Page::how, .id = id});
    client_.invite(id);
}

void FriendsPanel::open_for(const std::string& id, bool arcade) {
    if (in_room() != FriendsHost::Room::none) return home(0), client_.invite(id); // (in one meanwhile)
    invite_next_ = id, invite_next_until_ = Clock::now() + std::chrono::seconds(60);
    host_.open_room(arcade); // (the menu goes to its page, beside the list)
    home(0);
}

void FriendsPanel::take_invite(const std::string& id) {
    if (busy_ == "answer") return; // (pressed twice)
    if (in_room() != FriendsHost::Room::none) return host_.say("LEAVE YOUR ROOM FIRST");
    const auto i = std::find_if(view_.list.invites.begin(), view_.list.invites.end(), [&](const auto& x) { return x.id == id; });
    if (i != view_.list.invites.end() && !can_enter(i->kind)) return host_.say("ONLY ARCADE LINK HERE, FOR NOW");
    busy_ = "answer", client_.answer_invite(id, true);
}

void FriendsPanel::show_friends() {
    if (open_ && ask_first(Leave::page)) return focus(true);
    set_open(true, true), home(0);
}

void FriendsPanel::change_name() {
    if (open_ && ((!pages_.empty() && pages_.back().page == Page::rename) || ask_first(Leave::page))) return focus(true); // (there already, or something unsaved)
    set_open(true, true);
    if (view_.state == State::no_account || !view_.known) return;
    home(1);
    go({.page = Page::rename, .text = view_.list.me.renamed ? "" : view_.list.me.name, .pic = view_.list.me.pic});
}

bool FriendsPanel::wants_code() const { return typing_code(); }

void FriendsPanel::type(const std::string& s) {
    std::string* t = typed();
    if (!t || !busy_.empty()) return;
    if (typing_code()) {
        const std::size_t n = pages_.back().page == Page::code_in ? kRecoveryCode : kFriendCode;
        for (const char c : upper(s))
            if (t->size() < n && std::string_view(kCodeLetters).find(c) != std::string_view::npos) *t += c;
        if (t->size() == n) choose(static_cast<int>(spots_.size()) - 1); // (whole: on to the button)
    } else {
        std::string whole = *t, added = net::names::clean(s, false); // (each cut at a name's length: both, to know if any was left off)
        *t = net::names::clean(whole + s, false);
        if (net::names::width(whole) + net::names::width(added) > net::names::kWidth) host_.say("A NAME CAN'T BE LONGER");
    }
    pages_.back().bad.clear(), dirty_ = true;
}

void FriendsPanel::rub_out() {
    std::string* t = typed();
    if (!t || !busy_.empty()) return;
    if (std::string& keys = pages_.back().keys; !keys.empty()) return net::names::rub_out(keys), pages_.back().more = 0, dirty_ = true, void();
    if (t->empty()) return;
    net::names::rub_out(*t);
    pages_.back().bad.clear(), dirty_ = true;
}

void FriendsPanel::paste() {
    if (char* clip = SDL_GetClipboardText()) {
        type(std::string(clip).substr(0, 200));
        SDL_free(clip);
    }
}

// ---- Events ----

SDL_Scancode FriendsPanel::list_key() const {
    const int k = host_.hotkey ? host_.hotkey() : 0;
    return k > 0 ? static_cast<SDL_Scancode>(k) : SDL_SCANCODE_F;
}

bool FriendsPanel::key(const SDL_KeyboardEvent& k) {
    const bool letters = !pages_.empty() && pages_.back().page == Page::letters;
    const bool typing = on_field() || letters || typing_code();
    if (typing && !composing_.empty()) return true; // (the input method's)
    if (typing) {
        if (k.scancode == SDL_SCANCODE_BACKSPACE) return rub_out(), true;
        if ((k.mod & SDL_KMOD_CTRL) && k.key == SDLK_V) return paste(), true;
        // (a code: from the keys themselves, unless the system's text input types it)
        if (typing_code() && !wants_text() && !(k.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT)) && k.key > 32 && k.key < 127) return type(std::string(1, static_cast<char>(k.key))), true;
    }
    const SDL_Scancode list = list_key();
    if (k.scancode == list && (!typing || (list >= SDL_SCANCODE_F1 && list <= SDL_SCANCODE_F12))) {
        if (!k.repeat) close();
        return true;
    }
    switch (k.scancode) {
    case SDL_SCANCODE_UP: move(-1); break;
    case SDL_SCANCODE_DOWN: move(+1); break;
    case SDL_SCANCODE_LEFT: across(-1); break;
    case SDL_SCANCODE_RIGHT: across(+1); break;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:
        if (!k.repeat) press_chosen();
        break;
    case SDL_SCANCODE_SPACE:
        if (!k.repeat && !typing) press_chosen();
        break;
    case SDL_SCANCODE_ESCAPE:
        if (!k.repeat) back();
        break;
    case SDL_SCANCODE_BACKSPACE:
        if (!k.repeat) back();
        break;
    case SDL_SCANCODE_Q:
    case SDL_SCANCODE_E:
        if (!k.repeat && !typing) next_tab(k.scancode == SDL_SCANCODE_Q ? -1 : +1);
        break;
    default: break;
    }
    return true;
}

bool FriendsPanel::button(int b) {
    const bool letters = !pages_.empty() && pages_.back().page == Page::letters;
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: move(-1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: move(+1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: across(-1); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: across(+1); break;
    case SDL_GAMEPAD_BUTTON_SOUTH: press_chosen(); break;
    case SDL_GAMEPAD_BUTTON_EAST: back(); break;
    case SDL_GAMEPAD_BUTTON_NORTH: rub_out(); break;
    case SDL_GAMEPAD_BUTTON_WEST:
        if (!letters) close();
        else if (pages_.back().letters == kChinese) chinese_way(way_ + 1);
        else if (pages_.back().letters == kKana || pages_.back().letters == kKatakana) letter_key("゛゜小");
        break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER:
        if (letters) letter_tab(pages_.back().letters + (b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ? -1 : +1));
        else next_tab(b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ? -1 : +1);
        break;
    default: return false; // (Start, Back, Guide: the menu closes)
    }
    return true;
}

std::string FriendsPanel::hit() const {
    for (Rml::Element* e = ctx_->GetHoverElement(); e; e = e->GetParentNode()) {
        if (e->GetOwnerDocument() != doc_) return "";
        const std::string& id = e->GetId();
        if (id == "fw" || id == "fback" || id == "t0" || id == "t1") return id;
        if (id.size() == 2 && (id[0] == 'l' || id[0] == 'm') && id[1] >= '0' && id[1] <= '4') return id;
        if (id == "fl") return "panel";
        if (id.size() < 2 || (id[0] != 's' && id[0] != 'b' && id[0] != 'c') || !std::isdigit(static_cast<unsigned char>(id[1]))) continue;
        const std::size_t i = static_cast<std::size_t>(std::atoi(id.c_str() + 1));
        if (i >= spots_.size()) return "panel";
        const auto part = id.find('_');
        return id.substr(0, 1) + (part == std::string::npos ? "" : id.substr(part + 1)) + ":" + spots_[i].key;
    }
    return "";
}

// What was pressed, wherever it is now.
void FriendsPanel::click(const std::string& what) {
    if (what == "fw") return open_ ? close() : set_open(true, true);
    if (what == "fback") return back();
    if (what == "t0" || what == "t1") return next_tab(what[1] - '0' - tab_);
    if (what.size() == 2 && (what[0] == 'l' || what[0] == 'm')) {
        if (!pages_.empty() && pages_.back().page == Page::letters) what[0] == 'l' ? letter_tab(what[1] - '0') : chinese_way(what[1] - '0');
        return;
    }
    const auto colon = what.find(':');
    if (colon == std::string::npos) return;
    const std::string key = what.substr(colon + 1);
    for (std::size_t i = 0; i < spots_.size(); ++i) {
        if (spots_[i].key != key) continue;
        choose(static_cast<int>(i), true);
        if (what[0] == 's') {
            if (spots_[i].field && device_ == Device::keys) dirty_ = true; // (a mouse's click: typed into; Enter goes on to the button)
            else if (!spots_[i].hold && !spots_[i].grid) press_chosen();
        } else if (const std::size_t part = static_cast<std::size_t>(std::atoi(what.c_str() + 1)); part < spots_[i].parts.size()) {
            const auto f = spots_[i].parts[part];
            f(), dirty_ = true;
        }
        return;
    }
}

bool FriendsPanel::event(const SDL_Event& e, bool page_types, bool right_free) {
    if (!doc_ || !menu_) return false;
    auto from = [&](Device d) {
        if (d != device_) device_ = d, dirty_ = true;
    };
    const auto stick = [](int v) { return v < -16000 ? -1 : v > 16000 ? 1 : 0; };
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        from(Device::keys), moved_ = false;
        if (focused()) return key(e.key);
        if (e.key.scancode == list_key() && !e.key.repeat && !page_types && !(e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT))) return set_open(true, true), true;
        if (e.key.scancode == SDL_SCANCODE_RIGHT && open_ && right_free) return focus(true), true;
        return false;
    case SDL_EVENT_KEY_UP:
        if (e.key.scancode == SDL_SCANCODE_RETURN || e.key.scancode == SDL_SCANCODE_KP_ENTER || e.key.scancode == SDL_SCANCODE_SPACE) hold(false);
        return false;
    case SDL_EVENT_TEXT_EDITING: // (an input method making a letter: shown in the box, not in the name yet)
        if (!focused()) return false;
        if (wants_text() && composing_ != e.edit.text) composing_ = e.edit.text, dirty_ = true;
        return true;
    case SDL_EVENT_TEXT_INPUT:
        if (!focused()) return false;
        composing_.clear();
        if (wants_text()) type(e.text.text);
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        from(Device::pad), moved_ = false;
        if (focused()) return button(e.gbutton.button);
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_WEST) return set_open(true, true), true;
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT && open_ && right_free) return focus(true), true;
        return false;
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) hold(false);
        return false;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        const int d = stick(e.gaxis.value);
        int* was = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX ? &stick_x_ : e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY ? &stick_y_ : nullptr;
        if (!was) return focused();
        const bool edge = d && d != *was;
        *was = d;
        if (edge) from(Device::pad), moved_ = false;
        if (!focused()) {
            if (!(edge && was == &stick_x_ && d > 0 && open_ && right_free)) return false;
            return focus(true), true;
        }
        if (edge) was == &stick_x_ ? across(d) : move(d);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        from(e.motion.which == SDL_TOUCH_MOUSEID ? Device::touch : Device::keys);
        const float d = SDL_GetWindowPixelDensity(window_), y = e.motion.y * d;
        ctx_->ProcessMouseMove(static_cast<int>(e.motion.x * d), static_cast<int>(y), 0);
        moved_ = true;
        if (pointer_down_ && device_ == Device::touch && (dragging_ || std::abs(y - drag_y_) > dp(8))) { // (a finger drags the list)
            dragging_ = true, pressed_.clear();
            el("pl")->SetScrollTop(drag_scroll_ + drag_y_ - y);
            return true;
        }
        const std::string at = hit();
        // (a round button under the pointer: darker)
        for (std::size_t i = 0; i < spots_.size(); ++i)
            for (std::size_t p = 0; p < spots_[i].parts.size() && !spots_[i].grid; ++p)
                if (Rml::Element* b = el("b" + std::to_string(i) + "_" + std::to_string(p))) b->SetClass("at", at == "b" + std::to_string(p) + ":" + spots_[i].key);
        if (const auto colon = at.find(':'); colon != std::string::npos && open_ && !holding_)
            for (std::size_t i = 0; i < spots_.size(); ++i)
                if (spots_[i].key == at.substr(colon + 1)) {
                    if (!composing_.empty()) break; // (an input method in the middle of a letter: not taken from under it)
                    if (at[0] == 'c' && !spots_[i].empty[static_cast<std::size_t>(std::atoi(at.c_str() + 1))]) {
                        if (const int c = std::atoi(at.c_str() + 1); c != cell_) cell_ = c, show_chosen(false);
                    }
                    choose(static_cast<int>(i), true);
                    focus(true);
                    break;
                }
        return !at.empty();
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        from(e.button.which == SDL_TOUCH_MOUSEID ? Device::touch : Device::keys);
        if (e.button.button == SDL_BUTTON_RIGHT && focused()) return back(), true;
        const std::string at = hit();
        if (at.empty() || e.button.button != SDL_BUTTON_LEFT) return false;
        ctx_->ProcessMouseButtonDown(0, 0); // (the scroll bar)
        pressed_ = at, pointer_down_ = true, dragging_ = false;
        drag_y_ = e.button.y * SDL_GetWindowPixelDensity(window_), drag_scroll_ = el("pl")->GetScrollTop();
        if (open_ && at != "fw") focus(true);
        for (std::size_t i = 0; i < spots_.size(); ++i)
            if (spots_[i].hold && at == "s:" + spots_[i].key) choose(static_cast<int>(i), true), hold(true);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!pointer_down_ || e.button.button != SDL_BUTTON_LEFT) return false;
        ctx_->ProcessMouseButtonUp(0, 0);
        pointer_down_ = false;
        hold(false);
        const std::string what = std::exchange(pressed_, "");
        if (!dragging_ && !what.empty() && hit() == what) click(what);
        dragging_ = false;
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (hit().empty()) return false;
        ctx_->ProcessMouseWheel(-e.wheel.y, 0);
        return true;
    default: return false;
    }
}

} // namespace ui
