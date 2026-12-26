// The friends list (docs/friends-lobby.md): accounts, friend codes, requests, blocks, reports, who is online. A Durable
// Object of its own beside the rooms' (src/index.js), with its own database, connections and daily limit: a fault or a
// full day here never stops anyone hosting or joining. Only players with an account connect.
//
// One WebSocket a device, /v1/friends, JSON text messages. "ping" -> "pong" (not charged, doesn't wake the object), every
// `ping` seconds of the state message; a device not heard from for GONE is taken as gone.
//
// First, one of (key: 64 hex digits made by the device, only its hash kept):
//   create {key, name, pic}   a new account           -> state
//   login  {key}              a device that knows it  -> state, or error "key"
//   enter  {key, code}        by the recovery code: this new device added -> state, or error "code"
//   ticket {key, ticket}      by Discord (below): this new device added -> state, or error "none" (nobody's: a create {.., discord: true}
//                             over this connection makes an account with it)
//   discord may come before them, over the same connection
//   state {ping, me, friends, requests, sent, invites}
//     me       {id, name, pic, code, country, show_country, online, join, devices, recovery, discord, renamed}
//     friends  [{id, name, pic, tail, country, online, kind, stage, taken, seats, started, lan, join, watch, ms, ago, nick, since, fresh}]
//              (tail: the end of their friend code; ago: s since last seen, -1 none; fresh: accepted while you were away;
//              join, watch: whether this player may now; ms: to them, estimated from where both are, -1 not known)
//     invites  [{id, kind, taken, seats, started, left}]  (to a friend's room, left: s)
//     requests, sent  [{id, name, pic, ago}]
// Then:
//   set {name, pic, show_country, online, join}  (any of them)     nick {id, nick}
//   find {code} -> found {code, name, pic}       ask {code}        accept, decline, cancel, remove, block, unblock {id}
//   report {id, why: 0-2[, block]}               blocked -> blocked {players}
//   doing {kind: "", "alone", "room" or "direct", stage[, room, taken, seats, started, lan]}  (what this device plays; room: the code of the
//                             internet room it is in, never told but by the two below; "direct": an Arcade link's)
//   join {id[, watch]}        a friend's room -> room {to, id, code, kind, watch}, or error "gone"
//   invite {id}               to the room this device is in -> invited {id, left}; the friend: invite {id, ...}, on the device it plays
//                             on, else on all. Until INVITE is over, uninvite {id}, or the room or the connection is left:
//                             then noinvite {id}, and noinvited {id} to this device
//   answer {id, yes}          an invite's: yes -> room (as join); no: the friend isn't told
//   recovery -> recovery {code}  (a new one, told once; the old one stops)
//   discord {port, path} -> discord {url}   the player's browser to be sent to url (src/discord.js); once done there it comes to
//                             http://127.0.0.1:port/path?ticket=..., or ?no=(cancelled, fault or ended). Asked again: the one before is over
//   ticket {ticket}           logged in: that Discord is a way into this account now, in place of any other; error "taken": it is another's
//   unlink                    no longer
//   others (log out the other devices)           forget (this device; refused without another way in)       delete
// Each answered by ok {to}, or error {to, why[, wait: seconds]}; what changed comes to every device of the account:
//   me {...}, friend {id, ... what changed}, unfriend {id}, request {...}, norequest {id}, sent {...}, nosent {id}
//   out {why: "deleted" or "others"}: logged out. rest {until: ms}: the day's limit; off: turned off by the owner.
// `why` is a word for the game to put in the player's language, never a sentence.
//
// A decline or a block is never told: the request stays among the sender's as if waiting. Nothing sent here may differ.

import { DurableObject } from "cloudflare:workers";
import { discordPage } from "./discord.js";
import { estimate } from "./distance.js";
import { clean, fine } from "./names.js";

const CODE_LETTERS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // (32: no I, O, 0, 1)
const FRIEND_CODE = 8, RECOVERY_CODE = 16;
const DAY = 86400e3;
const REQUEST_KEPT = 30 * DAY;
const MAX_MESSAGE = 1024;
const MOST = { friends: 200, sent: 20, blocked: 500, devices: 20 };
const PING = 30; // s
const GONE = 90e3; // ms (as a room's host)
const SWEEP = 60e3; // ms between looks for devices gone without a word, while any is connected
const HOUR = 3600e3;
const INVITE = 2 * 60e3, INVITES = 8; // (ms an invite lasts; how many wait at once)
const ROOM_CODE = /^[A-HJ-NP-Z2-9]{6}$/; // (src/index.js, CODE_LETTERS)
// How often one may: [times, within ms]. By account, but those marked by address.
const OFTEN = {
	create: [10, DAY], // address
	enter: [10, HOUR / 4], // address: wrong recovery codes (none for everyone together: anyone could use it up and keep
		// all others out, and 32^16 codes can't be guessed at any rate)
	find: [10, HOUR / 4], // wrong friend codes
	ask: [40, DAY],
	again: [3, DAY], // asking the same player
	name: [5, DAY],
	set: [100, DAY],
	recovery: [10, DAY],
	discord: [30, DAY], // (by address before a login)
	report: [20, DAY],
	invite: [60, HOUR],
	invited: [6, HOUR / 4], // the same friend
};
// The day's limit, well below what Cloudflare gives the whole lobby for nothing (100,000 requests, 5 M rows read, 100,000
// written): past it the friends rest until midnight UTC and the rooms go on.
const CAP = { requests: 40000, reads: 2_000_000, writes: 50_000 };
const BROWSER = 10 * 60e3, TICKET = 2 * 60e3, FOUND = 30 * 60e3; // (ms: to log in on Discord's page, to use the ticket, to make an account with it)
// In memory only, against one that never stops: messages an account a day, connections an address a minute and a day.
const FLOOD = { messages: 3000, minute: 30, day: 1000 };

const hex = (bytes) => [...new Uint8Array(bytes)].map((b) => b.toString(16).padStart(2, "0")).join("");
const hash = async (what, text) => hex(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(`spikeout ${what} ${text}`)));
const letters = (n) => Array.from(crypto.getRandomValues(new Uint8Array(n)), (b) => CODE_LETTERS[b % 32]).join("");
const typed = (code, n) => { // (as typed: small letters, spaces and dashes let through)
	const c = typeof code === "string" ? code.slice(0, 40).toUpperCase().replace(/[\s-]/g, "") : "";
	return c.length === n && [...c].every((x) => CODE_LETTERS.includes(x)) ? c : "";
};
const midnight = (now) => (Math.floor(now / DAY) + 1) * DAY;
const today = (now) => new Date(now).toISOString().slice(0, 10);
const refuse = (why, wait) => Object.assign(new Error(why), { refused: true, why, wait });

// The Worker's part: into the object, unless it said a moment ago that it rests.
let closed = { until: 0, headers: {} };
export async function friendsIn(request, env) {
	if (request.method !== "GET" || request.headers.get("Upgrade") !== "websocket") return new Response("expected a WebSocket", { status: 426 });
	if (closed.until > Date.now()) return new Response("resting", { status: 503, headers: closed.headers });
	const r = await env.FRIENDS.getByName("friends").fetch(request);
	if (r.status === 503 && !env.FRIENDS_TEST) // (a minute: turned on again, it is back soon)
		closed = { until: Date.now() + Math.min(60, Number(r.headers.get("Retry-After")) || 0) * 1000, headers: Object.fromEntries(r.headers) };
	return r;
}

// The owner's (ADMIN_TOKEN checked by the caller):
//   GET  /v1/admin/friends                    today's use and limits, how many are online
//   POST /v1/admin/friends?off=1 (or 0)       the friends turned off (or on) for everyone
//   GET  /v1/admin/friends/reports?after=ID   what players reported
//   POST /v1/admin/friends/name?id=ID         that player's name put back to PLAYER
export async function friendsAdmin(request, env, url) {
	const it = env.FRIENDS.getByName("friends");
	const post = request.method === "POST", q = url.searchParams;
	if (url.pathname === "/v1/admin/friends") {
		if (post && q.has("off")) await it.turn(q.get("off") === "1");
		return Response.json(await it.figures());
	}
	if (url.pathname === "/v1/admin/friends/reports" && !post) return Response.json(await it.reports(Number(q.get("after")) || 0));
	if (url.pathname === "/v1/admin/friends/name" && post) return Response.json({ done: await it.resetName(q.get("id") || "") });
	if (url.pathname === "/v1/admin/friends/age" && post && env.FRIENDS_TEST) return Response.json(await it.age(Number(q.get("days"))));
	return new Response("not found", { status: 404 });
}

export class Friends extends DurableObject {
	constructor(ctx, env) {
		super(ctx, env);
		ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
		// (WITHOUT ROWID: one row written instead of two)
		for (const table of [
			`accounts (id TEXT PRIMARY KEY, name TEXT, pic INTEGER, code TEXT UNIQUE, country TEXT, show_country INTEGER DEFAULT 1, online INTEGER DEFAULT 1,
				joinable INTEGER DEFAULT 1, renamed INTEGER DEFAULT 0, seen INTEGER, made INTEGER) WITHOUT ROWID`,
			`devices (key TEXT PRIMARY KEY, account TEXT, at INTEGER) WITHOUT ROWID`,
			`logins (kind TEXT, what TEXT, account TEXT, PRIMARY KEY (kind, what)) WITHOUT ROWID`, // (kind: recovery or discord; what: a hash)
			`friends (account TEXT, friend TEXT, nick TEXT DEFAULT '', since INTEGER, fresh INTEGER DEFAULT 0, PRIMARY KEY (account, friend)) WITHOUT ROWID`,
			// (quiet: not shown to who it is for until then, declined or blocked; live: 0 cancelled by the sender, kept for its quiet)
			`requests (target TEXT, sender TEXT, at INTEGER, quiet INTEGER DEFAULT 0, live INTEGER DEFAULT 1, PRIMARY KEY (target, sender)) WITHOUT ROWID`,
			`blocks (account TEXT, blocked TEXT, PRIMARY KEY (account, blocked)) WITHOUT ROWID`,
			`reports (id INTEGER PRIMARY KEY AUTOINCREMENT, at INTEGER, sender TEXT, about TEXT, name TEXT, why INTEGER)`,
			`uses (who TEXT, kind TEXT, at INTEGER, n INTEGER, PRIMARY KEY (who, kind)) WITHOUT ROWID`,
			`days (day TEXT PRIMARY KEY, requests REAL, reads INTEGER, writes INTEGER) WITHOUT ROWID`,
			`settings (name TEXT PRIMARY KEY, value TEXT) WITHOUT ROWID`,
		]) ctx.storage.sql.exec(`CREATE TABLE IF NOT EXISTS ${table}`);
		for (const [table, column] of [["devices", "account"], ["logins", "account"], ["requests", "sender"], ["blocks", "blocked"]])
			ctx.storage.sql.exec(`CREATE INDEX IF NOT EXISTS ${table}_${column} ON ${table} (${column})`);
		this.load(Date.now());
		this.off = this.q(`SELECT value FROM settings WHERE name = 'off'`)[0]?.value === "1";
		this.devices = new Map(); // account -> its connections (made again here after sleeping)
		for (const ws of ctx.getWebSockets()) {
			const a = ws.deserializeAttachment();
			if (a && a.id && !a.over) this.attach(a.id, ws);
		}
		this.entering = new Set(), this.woke = Date.now();
		this.messages = new Map(), this.addresses = new Map(); // (FLOOD)
	}

	// ---- The database, and the day's count of what it all costs ----
	q(sql, ...args) {
		const cursor = this.ctx.storage.sql.exec(sql, ...args);
		const rows = cursor.toArray();
		if (this.use) this.use.reads += cursor.rowsRead, this.use.writes += cursor.rowsWritten, this.unsaved += cursor.rowsWritten + cursor.rowsRead / 50;
		return rows;
	}
	load(now) {
		this.use = null;
		const had = this.q(`SELECT requests, reads, writes FROM days WHERE day = ?`, today(now))[0];
		this.use = { requests: 0, reads: 0, writes: 0, ...had }, this.day = today(now), this.unsaved = 0;
	}
	// A request (a message: a twentieth). Kept at each connection and now and then: this object sleeps, forgetting, in between.
	charge(requests, keep = false) {
		const now = Date.now();
		if (this.day !== today(now)) this.load(now), this.messages.clear(), this.addresses.clear();
		this.use.requests += requests, this.unsaved += requests;
		if (!keep && this.unsaved < 20) return;
		this.unsaved = 0, this.use.writes++;
		this.ctx.storage.sql.exec(`INSERT OR REPLACE INTO days (day, requests, reads, writes) VALUES (?, ?, ?, ?)`, this.day, this.use.requests, this.use.reads, this.use.writes);
	}
	full() {
		const scale = Number(this.env.FRIENDS_CAP_SCALE) || 1;
		return Object.keys(CAP).some((k) => this.use[k] >= CAP[k] * scale);
	}
	// Everyone sent away, once the day is full or the owner turns it off.
	closeIfFull() {
		if (!this.off && !this.full()) return false;
		const m = JSON.stringify(this.off ? { t: "off" } : { t: "rest", until: midnight(Date.now()) });
		this.devices.clear();
		for (const ws of this.ctx.getWebSockets()) this.end(ws, m);
		return true;
	}

	// Whether `who` may do `kind` once more (else refused with the wait); spend counts it.
	may(kind, who) {
		const [most, within] = OFTEN[kind.split(":")[0]];
		const had = this.q(`SELECT at, n FROM uses WHERE who = ? AND kind = ?`, who, kind)[0];
		const left = had ? had.at + within - Date.now() : 0;
		if (left > 0 && had.n >= (kind === "create" && Number(this.env.FRIENDS_CREATES) || most)) throw refuse("wait", Math.ceil(left / 1000));
	}
	spend(kind, who) {
		const now = Date.now(), [, within] = OFTEN[kind.split(":")[0]];
		this.q(`INSERT INTO uses (who, kind, at, n) VALUES (?1, ?2, ?3, 1) ON CONFLICT DO UPDATE SET n = iif(at + ?4 > ?3, n + 1, 1), at = iif(at + ?4 > ?3, at, ?3)`, who, kind, now, within);
	}

	// ---- Connections ----
	async fetch(request) {
		const now = Date.now();
		this.charge(1, true);
		if (this.closeIfFull()) {
			const wait = this.off ? 3600 : Math.ceil((midnight(now) - now) / 1000);
			return new Response(this.off ? "off" : "resting", { status: 503, headers: { "Retry-After": String(wait), "X-Friends": this.off ? "off" : "rest" } });
		}
		let ip = request.headers.get("CF-Connecting-IP") || "";
		if (ip.includes(":")) ip = net64(ip); // (IPv6: one home has 2^64 of them)
		const address = (await hash("address", ip)).slice(0, 24);
		const seen = this.addresses.get(address) || { at: now, n: 0, all: 0 };
		if (now - seen.at > 60e3) seen.at = now, seen.n = 0;
		seen.n++, seen.all++;
		this.addresses.set(address, seen);
		if (!this.env.FRIENDS_TEST && (seen.n > FLOOD.minute || seen.all > FLOOD.day)) return new Response("too many", { status: 429, headers: { "Retry-After": "300" } });
		const [client, server] = Object.values(new WebSocketPair());
		this.ctx.acceptWebSocket(server);
		server.serializeAttachment({ id: "", key: "", address, country: (request.cf && request.cf.country) || "",
			lat: parseFloat(request.cf?.latitude), lon: parseFloat(request.cf?.longitude), // (roughly where, with the connection only: the time to a friend)
			at: now, heard: now, origin: new URL(request.url).origin });
		if (!this.sweeping && !(await this.ctx.storage.getAlarm())) await this.sweepLater();
		this.sweeping = true;
		return new Response(null, { status: 101, webSocket: client });
	}
	async sweepLater() {
		this.use.writes++;
		await this.ctx.storage.setAlarm(Date.now() + (Number(this.env.FRIENDS_SWEEP) || SWEEP));
	}
	// Devices gone without a word (their power or internet cut), those that never logged in; and, once a day, what has run out.
	async alarm() {
		const now = Date.now(), gone = Number(this.env.FRIENDS_GONE) || GONE;
		this.charge(1);
		for (const ws of this.ctx.getWebSockets()) {
			const a = ws.deserializeAttachment() || {};
			const pong = this.ctx.getWebSocketAutoResponseTimestamp(ws);
			if (now - Math.max(a.heard || 0, pong ? pong.getTime() : 0) > gone || (!a.id && now - Math.max(a.at || 0, a.discord?.until || 0, a.found?.until || 0) > gone)) this.left(ws), this.end(ws);
		}
		if (this.q(`SELECT value FROM settings WHERE name = 'swept'`)[0]?.value !== this.day) {
			this.q(`INSERT OR REPLACE INTO settings (name, value) VALUES ('swept', ?)`, this.day);
			this.q(`DELETE FROM uses WHERE at < ?`, now - DAY);
			this.q(`DELETE FROM requests WHERE at < ? AND quiet < ?`, now - REQUEST_KEPT, now);
			this.q(`DELETE FROM days WHERE day < ?`, today(now - 60 * DAY));
		}
		this.sweeping = this.ctx.getWebSockets().some((ws) => ws.readyState === WebSocket.OPEN);
		if (this.sweeping) await this.sweepLater();
		this.closeIfFull();
	}
	end(ws, last) {
		try {
			if (last) ws.send(last);
			ws.close(1000, "bye");
		} catch {} // (gone already)
	}
	attach(id, ws) {
		const all = this.devices.get(id);
		if (all) all.add(ws);
		else this.devices.set(id, new Set([ws]));
	}
	// A connection over: with the account's last one, its last seen starts and its friends are told.
	left(ws) {
		const a = ws.deserializeAttachment() || {}, all = this.devices.get(a.id);
		if (!all || !all.delete(ws)) return; // (never logged in, or let go already)
		this.endInvites(ws, a);
		// (kept with it: one that never answers our closing is still there, half closed, when this object wakes)
		a.over = 1;
		ws.serializeAttachment(a);
		if (!all.size) this.devices.delete(a.id);
		else if (!a.kind) return;
		const me = this.account(a.id);
		if (!me || !me.online) return; // (hidden: seen when it was hidden, nothing after)
		if (all.size) return this.tellFriends(a.id, me); // (another device goes on: its game, if any, shown now)
		me.seen = Date.now();
		this.q(`UPDATE accounts SET seen = ? WHERE id = ?`, me.seen, a.id);
		this.tellFriends(a.id, me);
	}
	webSocketClose(ws) {
		this.left(ws);
		this.end(ws); // (this end closed too: hundreds left half closed made the next waking take seconds)
	}
	webSocketError(ws) {
		this.left(ws);
		this.end(ws);
	}

	async webSocketMessage(ws, message) {
		const a = ws.deserializeAttachment() || {};
		if (a.over) return this.end(ws);
		this.charge(1 / 20);
		const who = a.id || a.address, sent = (this.messages.get(who) || 0) + 1;
		this.messages.set(who, sent);
		if (sent > FLOOD.messages && !this.env.FRIENDS_TEST) return this.left(ws), this.end(ws);
		let m = null;
		try {
			if (typeof message === "string" && message.length <= MAX_MESSAGE) m = JSON.parse(message);
		} catch {}
		if (!m || typeof m !== "object" || typeof m.t !== "string") return this.tell(ws, { t: "error", why: "message" });
		try {
			a.heard = Date.now();
			ws.serializeAttachment(a);
			if (["create", "login", "enter"].includes(m.t) || (!a.id && ["discord", "ticket"].includes(m.t))) {
				if (this.entering.has(ws)) throw refuse("message"); // (one at a time: a hash is awaited in there)
				this.entering.add(ws);
				try { await (m.t === "discord" ? DOES.discord.call(this, a.address, m, ws) : this.first(ws, a, m)); } finally { this.entering.delete(ws); }
			}
			else {
				if (!a.id || !this.devices.get(a.id)?.has(ws)) throw refuse("login");
				if (!Object.hasOwn(DOES, m.t)) throw refuse("message");
				await DOES[m.t].call(this, a.id, m, ws, a);
				if (!["find", "blocked", "recovery", "discord", "join"].includes(m.t) && !(m.t === "answer" && m.yes)) this.tell(ws, { t: "ok", to: m.t });
				if (m.t === "forget" || m.t === "delete") this.end(ws);
			}
		} catch (e) {
			if (!e.refused) console.error(`friends: ${m.t}: ${(e && e.stack) || e}`);
			this.tell(ws, { t: "error", to: m.t, why: e.refused ? e.why : "fault", wait: e.wait });
		}
		this.closeIfFull();
	}
	tell(ws, m) {
		try {
			ws.send(JSON.stringify(m));
		} catch {} // (closing)
	}
	tellAll(id, m) {
		const text = JSON.stringify(m);
		for (const ws of this.devices.get(id) || []) try { ws.send(text); } catch {}
	}

	// ---- Getting in ----
	async first(ws, a, m) {
		if (a.id) throw refuse("message");
		if (typeof m.key !== "string" || !/^[0-9a-f]{64}$/.test(m.key)) throw refuse("message");
		// (both hashes first: nothing looked up below can change while one is awaited)
		const code = m.t === "enter" ? typed(m.code, RECOVERY_CODE) : "", what = code && await hash("recovery", code);
		const key = await hash("key", m.key), now = Date.now();
		const known = this.q(`SELECT account FROM devices WHERE key = ?`, key)[0];
		let id = known && known.account;
		if (m.t === "login") {
			if (!id) throw refuse("key");
		} else if (m.t === "create") {
			// (an account made whose answer was lost: the device logs in with the same key)
			if (id) throw refuse("have");
			this.may("create", a.address);
			const name = this.goodName(m.name);
			do id = letters(12); while (this.account(id));
			let code;
			do code = letters(FRIEND_CODE); while (this.q(`SELECT id FROM accounts WHERE code = ?`, code).length);
			this.spend("create", a.address);
			this.q(`INSERT INTO accounts (id, name, pic, code, country, seen, made) VALUES (?, ?, ?, ?, ?, ?, ?)`, id, name, picture(m.pic), code, a.country, now, now);
			this.q(`INSERT INTO devices (key, account, at) VALUES (?, ?, ?)`, key, id, now);
			// (with the Discord nobody had; if another device has linked it since, the account is made without)
			if (m.discord === true && a.found?.until > now && !this.withDiscord(a.found.what)) this.q(`INSERT INTO logins (kind, what, account) VALUES ('discord', ?, ?)`, a.found.what, id);
		} else {
			if (id) throw refuse("have");
			if (m.t === "ticket") {
				const discord = this.redeem(ws, a, m);
				id = this.withDiscord(discord);
				if (!id) {
					a.found = { what: discord, until: now + FOUND }, ws.serializeAttachment(a);
					throw refuse("none");
				}
			} else {
				this.may("enter", a.address);
				const login = code && this.q(`SELECT account FROM logins WHERE kind = 'recovery' AND what = ?`, what)[0];
				if (!login) {
					this.spend("enter", a.address);
					throw refuse("code");
				}
				id = login.account;
			}
			const had = this.q(`SELECT key FROM devices WHERE account = ? ORDER BY at`, id);
			for (const old of had.slice(0, Math.max(0, had.length + 1 - MOST.devices))) this.dropDevice(id, old.key);
			this.q(`INSERT OR REPLACE INTO devices (key, account, at) VALUES (?, ?, ?)`, key, id, now);
		}
		if (a.id || ws.readyState !== WebSocket.OPEN) return; // (gone while the hash was made)
		a.id = id, a.key = key;
		if (typeof m.run === "string" && /^[0-9a-f]{32}$/.test(m.run)) a.run = m.run;
		delete a.discord, delete a.found;
		ws.serializeAttachment(a);
		const alone = !this.devices.has(id);
		this.attach(id, ws);
		// (this same running game's connection before: cut without the lobby told, or it wouldn't be back. Its room and its
		// invites are over now, not once it has been silent for GONE)
		if (a.run) for (const old of [...this.devices.get(id)]) if (old !== ws && old.deserializeAttachment()?.run === a.run) this.left(old), this.end(old);
		const me = this.account(id);
		// (last seen kept from the start too: a lobby being updated closes everyone without a word)
		const country = me.show_country ? a.country : "";
		const moved = country !== me.country;
		if (moved || (alone && me.online && m.t !== "create")) {
			me.country = country;
			if (me.online) me.seen = now;
			this.q(`UPDATE accounts SET country = ?, seen = ? WHERE id = ?`, me.country, me.seen, id);
		}
		this.use.writes += 2; // (what its leaving will cost, counted now: this object may sleep before)
		const friends = this.q(`SELECT a.*, f.nick, f.since, f.fresh FROM friends f JOIN accounts a ON a.id = f.friend WHERE f.account = ?`, id);
		this.tell(ws, {
			t: "state", ping: PING, me: this.mine(me),
			friends: friends.map((f) => ({ ...this.shown(f), ms: this.apart(f, id), nick: f.nick, since: f.since, fresh: Boolean(f.fresh) })),
			requests: this.asking(id).map(asked), sent: this.waiting(id).map(asked),
			invites: friends.map((f) => this.inviteOf(f.id, id)).filter(Boolean).map((i) => invitation(i.from, i.a, i.it)),
		});
		if (friends.some((f) => f.fresh)) this.q(`UPDATE friends SET fresh = 0 WHERE account = ? AND fresh = 1`, id);
		if ((alone || moved) && me.online) this.tellFriends(id, me, friends);
		if (m.t === "enter" || m.t === "ticket") this.tellMe(id);
	}

	// ---- Discord (src/discord.js) ----
	// Each login is a note at the connection that asked: nothing of it is stored, and it goes with the connection.
	withDiscord(what) {
		return this.q(`SELECT account FROM logins WHERE kind = 'discord' AND what = ?`, what)[0]?.account;
	}
	discordOf(state) {
		for (const ws of this.ctx.getWebSockets()) {
			const a = ws.deserializeAttachment() || {};
			if (a.discord?.state === state && a.discord.until > Date.now() && ws.readyState === WebSocket.OPEN) return { ws, a };
		}
		return null;
	}
	// The browser is back from Discord's page: once only.
	discordCame(state) {
		this.charge(1);
		const it = !this.off && !this.full() && this.discordOf(state), d = it && it.a.discord;
		if (!d || !d.verifier) return null;
		const { verifier, back } = d;
		delete d.verifier;
		it.ws.serializeAttachment(it.a);
		return { verifier, back, origin: it.a.origin };
	}
	// Whose Discord it is: the ticket for the game that asked.
	async discordIs(state, number) {
		this.charge(1);
		const what = await hash("discord", number), it = this.discordOf(state);
		if (!it) return "";
		const ticket = hex(crypto.getRandomValues(new Uint8Array(32)));
		it.a.discord = { ticket, what, until: Date.now() + TICKET };
		it.ws.serializeAttachment(it.a);
		return ticket;
	}
	redeem(ws, a, m) {
		const d = a.discord;
		if (!d || !d.ticket || m.ticket !== d.ticket || d.until < Date.now()) throw refuse("ended");
		delete a.discord;
		ws.serializeAttachment(a);
		return d.what;
	}
	dropDevice(id, key) {
		this.q(`DELETE FROM devices WHERE key = ?`, key);
		for (const ws of [...(this.devices.get(id) || [])])
			if ((ws.deserializeAttachment() || {}).key === key) this.left(ws), this.end(ws, JSON.stringify({ t: "out", why: "others" }));
	}
	goodName(name) {
		const n = clean(name);
		if (!n || !fine(n)) throw refuse("name");
		return n;
	}

	// ---- What is kept, as players see it ----
	account(id) {
		return typeof id === "string" ? this.q(`SELECT * FROM accounts WHERE id = ?`, id)[0] : undefined;
	}
	mine(me) {
		const logins = this.q(`SELECT kind FROM logins WHERE account = ?`, me.id).map((l) => l.kind);
		return { id: me.id, name: me.name, pic: me.pic, code: me.code, country: me.country, show_country: Boolean(me.show_country), online: Boolean(me.online), join: Boolean(me.joinable),
			devices: this.q(`SELECT key FROM devices WHERE account = ?`, me.id).length, recovery: logins.includes("recovery"), discord: logins.includes("discord"), renamed: Boolean(me.renamed) };
	}
	tellMe(id) {
		if (this.devices.has(id)) this.tellAll(id, { t: "me", me: this.mine(this.account(id)) });
	}
	// What an account plays: on several devices, the game started last.
	game(id) {
		let game = null;
		for (const ws of this.devices.get(id) || []) {
			const a = ws.deserializeAttachment() || {};
			if (a.kind && (!game || a.since > game.since)) game = a;
		}
		return game;
	}
	// The time to a friend (ms, estimated; -1: not known, or one of them hides where they are).
	apart(f, id) {
		if (!f.online || !f.show_country || !this.devices.has(f.id) || !this.devices.has(id)) return -1;
		const [a, b] = [f.id, id].map((who) => [...this.devices.get(who)][0].deserializeAttachment() || {});
		return estimate(a, b);
	}
	// A friend, to a friend: nothing of what a hidden one does.
	shown(f) {
		const online = Boolean(f.online) && this.devices.has(f.id);
		const game = online ? this.game(f.id) : null, open = online && Boolean(f.joinable) && Boolean(game?.room);
		return { id: f.id, name: f.name, pic: f.pic, tail: f.code.slice(-4), country: f.show_country ? f.country : "", online, kind: game ? game.kind : "", stage: game ? game.stage : 0,
			taken: game?.taken || 0, seats: game?.seats || 0, started: Boolean(game?.started), lan: Boolean(game?.lan),
			join: open && roomFor(game), watch: open && game.kind === "room" && game.started, ago: online ? 0 : ago(f.seen) };
	}
	tellFriends(id, me = this.account(id), friends = this.q(`SELECT friend AS id FROM friends WHERE account = ?`, id)) {
		const m = { t: "friend", ...this.shown(me) };
		for (const f of friends) if (this.devices.has(f.id)) this.tellAll(f.id, { ...m, ms: this.apart(me, f.id) });
	}
	// ---- Invites ----
	// Notes at the connection of the device that sent them (in its room): nothing is stored, and they go with it.
	// (one the invited may see: not over, not declined; from several devices, the last one sent)
	inviteOf(from, to) {
		let last = null;
		for (const ws of this.devices.get(from) || []) {
			const a = ws.deserializeAttachment() || {};
			const it = (a.invites || []).find((i) => i.to === to && i.until > Date.now() && !i.no);
			if (it && (!last || it.until > last.it.until)) last = { from, ws, a, it };
		}
		return last;
	}
	// This device's to `only`, or all of them: over (the room or the connection left, a friend removed).
	endInvites(ws, a, only = "") {
		const over = (a.invites || []).filter((i) => !only || i.to === only);
		if (!over.length) return;
		a.invites = a.invites.filter((i) => !over.includes(i));
		ws.serializeAttachment(a);
		for (const i of over) {
			if (!i.no && i.until > Date.now() && !this.inviteOf(a.id, i.to)) this.tellAll(i.to, { t: "noinvite", id: a.id });
			this.tell(ws, { t: "noinvited", id: i.to });
		}
	}
	// A player come into a room another way than by the invite to it: that invite is over (one declined too).
	cameIn(id, room, friends) {
		for (const f of friends)
			for (const ws of this.devices.get(f.id) || []) {
				const a = ws.deserializeAttachment() || {};
				if (a.room === room && (a.invites || []).some((i) => i.to === id)) this.endInvites(ws, a, id);
			}
	}
	// Requests to this player, those it may see; and those it sent (as waiting, whatever became of them).
	asking(id) {
		const now = Date.now();
		return this.q(`SELECT a.id, a.name, a.pic, r.at FROM requests r JOIN accounts a ON a.id = r.sender WHERE r.target = ? AND r.live = 1 AND r.at > ? AND r.quiet < ? ORDER BY r.at DESC LIMIT 100`, id, now - REQUEST_KEPT, now);
	}
	waiting(id) {
		return this.q(`SELECT a.id, a.name, a.pic, r.at FROM requests r JOIN accounts a ON a.id = r.target WHERE r.sender = ? AND r.live = 1 AND r.at > ? ORDER BY r.at DESC`, id, Date.now() - REQUEST_KEPT);
	}
	request(sender, target) { // (a live one)
		return this.q(`SELECT * FROM requests WHERE target = ? AND sender = ? AND live = 1 AND at > ?`, target, sender, Date.now() - REQUEST_KEPT)[0];
	}
	isFriend(id, other) {
		return this.q(`SELECT since FROM friends WHERE account = ? AND friend = ?`, id, other).length > 0;
	}
	hasBlocked(id, other) {
		return this.q(`SELECT blocked FROM blocks WHERE account = ? AND blocked = ?`, id, other).length > 0;
	}
	count(id) {
		return this.q(`SELECT friend FROM friends WHERE account = ?`, id).length;
	}
	// Someone this player has to do with: a friend, or a request either way.
	related(id, other) {
		if (typeof other !== "string" || !(this.isFriend(id, other) || this.request(other, id) || this.request(id, other) || this.hasBlocked(id, other))) throw refuse("who");
		return this.account(other);
	}
	befriend(asker, target) {
		if (this.count(target) >= MOST.friends) throw refuse("friends");
		if (this.count(asker) >= MOST.friends) throw refuse("theirs");
		const now = Date.now();
		this.q(`DELETE FROM requests WHERE (target = ? AND sender = ?) OR (target = ? AND sender = ?)`, target, asker, asker, target);
		for (const [one, other] of [[asker, target], [target, asker]]) {
			const away = !this.devices.has(one); // (told at its next start)
			this.q(`INSERT OR REPLACE INTO friends (account, friend, since, fresh) VALUES (?, ?, ?, ?)`, one, other, now, Number(away));
			if (away) continue;
			// (the friend first: the game tells the one whose request was waiting, and still has it then)
			this.tellAll(one, { t: "friend", ...this.shown(this.account(other)), ms: this.apart(this.account(other), one), nick: "", since: now, fresh: true });
			this.tellAll(one, { t: "nosent", id: other }), this.tellAll(one, { t: "norequest", id: other });
		}
	}
	unfriend(id, other) {
		if (!this.isFriend(id, other)) return;
		for (const [from, to] of [[id, other], [other, id]]) for (const ws of this.devices.get(from) || []) this.endInvites(ws, ws.deserializeAttachment() || {}, to);
		this.q(`DELETE FROM friends WHERE account = ? AND friend = ?`, id, other), this.q(`DELETE FROM friends WHERE account = ? AND friend = ?`, other, id);
		this.tellAll(id, { t: "unfriend", id: other }), this.tellAll(other, { t: "unfriend", id });
	}
	// This player's own request taken back: gone, or kept hidden while it is quiet (a decline outlives it).
	takeBack(id, target) {
		const r = this.request(id, target);
		if (!r) return;
		if (r.quiet > Date.now()) this.q(`UPDATE requests SET live = 0 WHERE target = ? AND sender = ?`, target, id);
		else {
			this.q(`DELETE FROM requests WHERE target = ? AND sender = ?`, target, id);
			this.tellAll(target, { t: "norequest", id });
		}
		this.tellAll(id, { t: "nosent", id: target });
	}
	silence(id, sender) {
		this.q(`UPDATE requests SET quiet = ? WHERE target = ? AND sender = ?`, Date.now() + REQUEST_KEPT, id, sender);
		this.tellAll(id, { t: "norequest", id: sender });
	}
	block(id, other) {
		if (this.hasBlocked(id, other)) return;
		if (this.q(`SELECT blocked FROM blocks WHERE account = ?`, id).length >= MOST.blocked) throw refuse("full");
		this.q(`INSERT INTO blocks (account, blocked) VALUES (?, ?)`, id, other);
		this.unfriend(id, other), this.takeBack(id, other);
		if (this.request(other, id)) this.silence(id, other);
	}

	// ---- The owner's ----
	turn(off) {
		this.charge(1);
		this.off = off;
		this.q(`INSERT OR REPLACE INTO settings (name, value) VALUES ('off', ?)`, off ? "1" : "0");
		this.closeIfFull();
	}
	figures() {
		this.charge(1);
		const scale = Number(this.env.FRIENDS_CAP_SCALE) || 1;
		return { off: this.off, full: this.full(), day: this.day, use: { ...this.use }, most: Object.fromEntries(Object.entries(CAP).map(([k, v]) => [k, v * scale])),
			woke: this.woke, online: this.devices.size, connections: this.ctx.getWebSockets().length, accounts: this.q(`SELECT COUNT(*) AS n FROM accounts`)[0].n,
			bytes: this.ctx.storage.sql.databaseSize, tables: this.env.FRIENDS_TEST ? this.everything() : undefined };
	}
	everything() { // (tests: every row there is)
		return Object.fromEntries(["accounts", "devices", "logins", "friends", "requests", "blocks", "reports", "uses"].map((t) => [t, this.ctx.storage.sql.exec(`SELECT * FROM ${t}`).toArray()]));
	}
	age(days) { // (tests: as if so many days had passed)
		this.q(`UPDATE requests SET at = at - ?1, quiet = max(0, quiet - ?1)`, days * DAY), this.q(`UPDATE uses SET at = at - ?`, days * DAY);
		return true;
	}
	reports(after) {
		this.charge(1);
		return this.q(`SELECT r.*, a.name AS name_now FROM reports r LEFT JOIN accounts a ON a.id = r.about WHERE r.id > ? ORDER BY r.id LIMIT 500`, after);
	}
	resetName(id) {
		this.charge(1);
		if (!this.account(id)) return false;
		this.q(`UPDATE accounts SET name = 'PLAYER', renamed = 1 WHERE id = ?`, id);
		this.tellMe(id), this.tellFriends(id);
		return true;
	}
}

// What a logged-in player's messages do: (its account, the message, its connection, that connection's notes).
const DOES = {
	set(id, m) {
		const me = this.account(id), now = Date.now(), to = {};
		if (m.name !== undefined) {
			const name = this.goodName(m.name);
			if (name !== me.name) this.may("name", id), this.spend("name", id), (to.name = name), (to.renamed = 0);
		}
		if (m.pic !== undefined) to.pic = picture(m.pic);
		if (typeof m.join === "boolean") to.joinable = Number(m.join);
		if (typeof m.show_country === "boolean") {
			to.show_country = Number(m.show_country);
			to.country = m.show_country ? [...this.devices.get(id)][0].deserializeAttachment().country : ""; // (not kept while hidden)
		}
		if (typeof m.online === "boolean" && Number(m.online) !== me.online) to.online = Number(m.online), to.seen = now;
		const changed = Object.keys(to).filter((k) => to[k] !== me[k]);
		if (!changed.length) return;
		this.may("set", id), this.spend("set", id);
		this.q(`UPDATE accounts SET ${changed.map((k) => `${k} = ?`).join(", ")} WHERE id = ?`, ...changed.map((k) => to[k]), id);
		this.tellMe(id);
		// (hidden: a word for nothing friends can see would say it is here)
		if (me.online || changed.some((k) => k !== "joinable")) this.tellFriends(id);
	},
	nick(id, m) {
		const nick = clean(m.nick ?? "");
		if (typeof m.id !== "string" || !this.isFriend(id, m.id)) throw refuse("who");
		this.q(`UPDATE friends SET nick = ? WHERE account = ? AND friend = ?`, nick, id, m.id);
		this.tellAll(id, { t: "friend", id: m.id, nick });
	},
	find(id, m, ws) {
		const { code, name, pic } = lookUp(this, id, m.code);
		this.tell(ws, { t: "found", code, name, pic });
	},
	ask(id, m) {
		const you = lookUp(this, id, m.code), now = Date.now();
		if (this.count(id) >= MOST.friends) throw refuse("friends");
		if (this.waiting(id).length >= MOST.sent) throw refuse("full");
		this.may("ask", id), this.may(`again:${you.id}`, id);
		this.spend("ask", id), this.spend(`again:${you.id}`, id);
		if (this.request(you.id, id)) return this.befriend(you.id, id); // (each asked the other)
		const had = this.q(`SELECT quiet FROM requests WHERE target = ? AND sender = ?`, you.id, id)[0];
		// (blocked: hidden for as long as this one lasts, which an earlier one's quiet may not be)
		const quiet = this.hasBlocked(you.id, id) ? now + REQUEST_KEPT : had && had.quiet > now ? had.quiet : 0;
		this.q(`INSERT OR REPLACE INTO requests (target, sender, at, quiet, live) VALUES (?, ?, ?, ?, 1)`, you.id, id, now, quiet);
		this.tellAll(id, { t: "sent", ...asked({ ...you, at: now }) });
		if (!quiet && this.devices.has(you.id)) this.tellAll(you.id, { t: "request", ...asked({ ...this.account(id), at: now }) });
	},
	accept(id, m) {
		const r = typeof m.id === "string" && this.request(m.id, id);
		if (!r || r.quiet > Date.now()) throw refuse("who");
		this.befriend(m.id, id);
	},
	decline(id, m) {
		if (typeof m.id === "string" && this.request(m.id, id)) this.silence(id, m.id);
	},
	cancel(id, m) {
		if (typeof m.id === "string") this.takeBack(id, m.id);
	},
	remove(id, m) {
		if (typeof m.id === "string") this.unfriend(id, m.id);
	},
	block(id, m) {
		this.block(id, this.related(id, m.id).id);
	},
	unblock(id, m) {
		if (typeof m.id !== "string" || !this.hasBlocked(id, m.id)) return;
		this.q(`DELETE FROM blocks WHERE account = ? AND blocked = ?`, id, m.id);
		// (its requests are seen again, one that waited too: its sender, never told, couldn't send it again)
		this.q(`DELETE FROM requests WHERE target = ? AND sender = ? AND live = 0`, id, m.id);
		this.q(`UPDATE requests SET quiet = 0 WHERE target = ? AND sender = ?`, id, m.id);
		const r = this.request(m.id, id);
		if (r) this.tellAll(id, { t: "request", ...asked({ ...this.account(m.id), at: r.at }) });
	},
	blocked(id, m, ws) {
		this.tell(ws, { t: "blocked", players: this.q(`SELECT a.id, a.name, a.pic FROM blocks b JOIN accounts a ON a.id = b.blocked WHERE b.account = ? ORDER BY a.name`, id) });
	},
	report(id, m) {
		const you = this.related(id, m.id);
		if (![0, 1, 2].includes(m.why)) throw refuse("message");
		this.may("report", id), this.spend("report", id);
		if (m.block) this.block(id, you.id); // (first: refused with the list full, and then nothing is kept)
		this.q(`INSERT INTO reports (at, sender, about, name, why) VALUES (?, ?, ?, ?, ?)`, Date.now(), id, you.id, you.name, m.why);
	},
	doing(id, m, ws, a) {
		const kind = ["alone", "room", "direct"].includes(m.kind) ? m.kind : "", stage = kind ? Math.min(15, Math.max(0, Number(m.stage) | 0)) : 0;
		const inRoom = kind === "room" || kind === "direct", count = (n) => (inRoom ? Math.min(4, Math.max(0, Number(n) | 0)) : 0);
		const now = { kind, stage, room: inRoom && typeof m.room === "string" && ROOM_CODE.test(m.room) ? m.room : "", taken: count(m.taken), seats: count(m.seats), started: inRoom && m.started === true, lan: inRoom && m.lan === true };
		if (Object.keys(now).every((k) => now[k] === (a[k] || (typeof now[k] === "boolean" ? false : typeof now[k] === "number" ? 0 : "")))) return;
		if (kind !== (a.kind || "") || now.room !== (a.room || "")) a.since = Date.now();
		const came = now.room && now.room !== (a.room || "");
		if (now.room !== (a.room || "")) this.endInvites(ws, a);
		Object.assign(a, now);
		ws.serializeAttachment(a);
		const me = this.account(id);
		if (!me.online && !came) return;
		const friends = this.q(`SELECT friend AS id FROM friends WHERE account = ?`, id);
		if (came) this.cameIn(id, now.room, friends);
		if (me.online) this.tellFriends(id, me, friends);
	},
	join(id, m, ws) {
		if (typeof m.id !== "string" || !this.isFriend(id, m.id)) throw refuse("who");
		const f = this.shown(this.account(m.id));
		if (!(m.watch === true ? f.watch : f.join)) throw refuse("gone");
		this.tell(ws, { t: "room", to: "join", id: m.id, code: this.game(m.id).room, kind: f.kind, watch: m.watch === true });
	},
	invite(id, m, ws, a) {
		if (typeof m.id !== "string" || !this.isFriend(id, m.id)) throw refuse("who");
		if (!a.room) throw refuse("room");
		if (!roomFor(a)) throw refuse(a.taken >= a.seats ? "seats" : "started");
		const now = Date.now(), you = this.account(m.id), theirs = [...(this.devices.get(m.id) || [])].map((d) => [d, d.deserializeAttachment() || {}]);
		if (!you.online || !theirs.length) throw refuse("away"); // (hidden, or not here: the same word)
		if (theirs.some(([, t]) => t.room === a.room)) throw refuse("in");
		const live = (a.invites || []).filter((i) => i.until > now);
		if (live.some((i) => i.to === m.id)) throw refuse("invited"); // (declined too: told as waiting)
		if (live.length >= INVITES) throw refuse("many");
		this.may("invite", id), this.may(`invited:${m.id}`, id);
		this.spend("invite", id), this.spend(`invited:${m.id}`, id);
		const it = { to: m.id, until: now + (Number(this.env.FRIENDS_INVITE) || INVITE) };
		a.invites = [...live, it];
		ws.serializeAttachment(a);
		this.tell(ws, { t: "invited", id: m.id, left: left(it) });
		const playing = theirs.filter(([, t]) => t.kind), text = { t: "invite", ...invitation(id, a, it) };
		for (const [d] of playing.length ? playing : theirs) this.tell(d, text);
	},
	uninvite(id, m, ws, a) {
		if (typeof m.id === "string") this.endInvites(ws, a, m.id);
	},
	answer(id, m, ws) {
		const i = typeof m.id === "string" && this.isFriend(id, m.id) && this.inviteOf(m.id, id);
		if (!i) throw refuse("ended");
		if (m.yes === true) {
			if (!roomFor(i.a)) throw refuse(i.a.taken >= i.a.seats ? "seats" : "started");
			this.endInvites(i.ws, i.a, id); // (its other devices told by it too)
			return this.tell(ws, { t: "room", to: "answer", id: m.id, code: i.a.room, kind: i.a.kind, watch: false });
		}
		for (const from of this.devices.get(m.id) || []) { // (all of theirs: they may have asked from two devices)
			const a = from.deserializeAttachment() || {}, theirs = (a.invites || []).filter((x) => x.to === id);
			if (!theirs.length) continue;
			for (const x of theirs) x.no = 1;
			from.serializeAttachment(a);
		}
		this.tellAll(id, { t: "noinvite", id: m.id });
	},
	async recovery(id, m, ws) {
		this.may("recovery", id), this.spend("recovery", id);
		const code = letters(RECOVERY_CODE), what = await hash("recovery", code);
		if (!this.account(id)) return; // (deleted meanwhile)
		this.q(`DELETE FROM logins WHERE account = ? AND kind = 'recovery'`, id);
		this.q(`INSERT INTO logins (kind, what, account) VALUES ('recovery', ?, ?)`, what, id);
		this.tell(ws, { t: "recovery", code });
		this.tellMe(id);
	},
	async discord(who, m, ws) { // (who: the account, or the address before a login)
		if (!this.env.DISCORD_APP) throw refuse("later");
		if (!Number.isInteger(m.port) || m.port < 1024 || m.port > 65535 || typeof m.path !== "string" || !/^[0-9a-f]{32}$/.test(m.path)) throw refuse("message");
		this.may("discord", who), this.spend("discord", who);
		const some = () => hex(crypto.getRandomValues(new Uint8Array(32))), state = some(), verifier = some();
		const url = await discordPage(this.env, ws.deserializeAttachment().origin, state, verifier);
		const a = ws.deserializeAttachment(); // (as it is now: other messages came while the hash was made)
		a.discord = { state, verifier, back: `http://127.0.0.1:${m.port}/${m.path}`, until: Date.now() + BROWSER };
		delete a.found;
		ws.serializeAttachment(a);
		this.tell(ws, { t: "discord", url });
	},
	ticket(id, m, ws, a) {
		const what = this.redeem(ws, a, m), whose = this.withDiscord(what);
		if (whose && whose !== id) throw refuse("taken");
		if (whose) return;
		this.q(`DELETE FROM logins WHERE account = ? AND kind = 'discord'`, id);
		this.q(`INSERT INTO logins (kind, what, account) VALUES ('discord', ?, ?)`, what, id);
		this.tellMe(id);
	},
	unlink(id) {
		this.q(`DELETE FROM logins WHERE account = ? AND kind = 'discord'`, id);
		this.tellMe(id);
	},
	others(id, m, ws, a) {
		for (const { key } of this.q(`SELECT key FROM devices WHERE account = ?`, id)) if (key !== a.key) this.dropDevice(id, key);
		this.tellMe(id);
	},
	forget(id, m, ws, a) {
		if (!this.q(`SELECT kind FROM logins WHERE account = ?`, id).length) throw refuse("nologin");
		this.left(ws);
		this.dropDevice(id, a.key); // (the game open twice there: both)
		this.tellMe(id);
	},
	delete(id, m, ws) {
		const friends = this.q(`SELECT friend FROM friends WHERE account = ?`, id), sent = this.waiting(id), got = this.q(`SELECT sender FROM requests WHERE target = ? AND live = 1`, id);
		for (const { friend } of friends) this.unfriend(id, friend);
		for (const s of sent) this.takeBack(id, s.id);
		for (const { sender } of got) this.tellAll(sender, { t: "nosent", id });
		this.q(`DELETE FROM requests WHERE target = ?`, id), this.q(`DELETE FROM requests WHERE sender = ?`, id);
		this.q(`DELETE FROM blocks WHERE account = ?`, id), this.q(`DELETE FROM blocks WHERE blocked = ?`, id);
		this.q(`DELETE FROM reports WHERE sender = ? OR about = ?`, id, id);
		this.q(`DELETE FROM uses WHERE who = ? OR kind IN (?, ?)`, id, `again:${id}`, `invited:${id}`);
		this.q(`DELETE FROM logins WHERE account = ?`, id), this.q(`DELETE FROM devices WHERE account = ?`, id);
		this.q(`DELETE FROM accounts WHERE id = ?`, id);
		const all = this.devices.get(id) || [];
		this.devices.delete(id);
		for (const other of all) if (other !== ws) this.end(other, JSON.stringify({ t: "out", why: "deleted" }));
	},
};

// Whose friend code it is, for one who may ask them; else why not. (One who has blocked the player is found as any other.)
function lookUp(it, id, text) {
	it.may("find", id);
	const code = typed(text, FRIEND_CODE);
	const you = code && it.q(`SELECT * FROM accounts WHERE code = ?`, code)[0];
	if (!you) {
		it.spend("find", id);
		throw refuse("code");
	}
	if (you.id === id) throw refuse("own");
	if (it.isFriend(id, you.id)) throw refuse("friend");
	if (it.hasBlocked(id, you.id)) throw refuse("blocked");
	if (it.request(id, you.id)) throw refuse("asked");
	return you;
}
const ago = (at) => (at ? Math.max(0, Math.round((Date.now() - at) / 1000)) : -1);
// Whether one more can come into a room as a player (an Arcade link's: only before it starts).
const roomFor = (a) => a.taken < a.seats && !(a.kind === "direct" && a.started);
const left = (invite) => Math.max(1, Math.round((invite.until - Date.now()) / 1000));
const invitation = (from, a, invite) => ({ id: from, kind: a.kind, taken: a.taken, seats: a.seats, started: Boolean(a.started), left: left(invite) });
const asked = (r) => ({ id: r.id, name: r.name, pic: r.pic, ago: ago(r.at) });
const picture = (n) => (Number.isInteger(n) && n >= 0 && n < 256 ? n : 0); // (0: the "?"; one a game doesn't know is shown as it)

// An IPv6 address's first 64 bits.
function net64(ip) {
	const [front, back] = ip.split("::"), a = front ? front.split(":") : [], b = back ? back.split(":") : [];
	const all = back === undefined ? a : [...a, ...Array(Math.max(0, 8 - a.length - b.length)).fill("0"), ...b];
	return all.slice(0, 4).map((x) => (parseInt(x, 16) || 0).toString(16)).join(":");
}
