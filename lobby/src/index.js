// The Spikeout internet lobby (docs/netplay.md), a Cloudflare Worker with
// one Durable Object holding every open game. It only introduces players:
// the game itself goes between their machines (peer to peer, Cloudflare's
// TURN relay when their routers won't allow that).
//
// One WebSocket a player, JSON text messages, {"t": type, ...}:
//
//   (hello's kind: "direct" for direct connect's rooms (docs/direct-connect.md): listed, counted and joined apart from
//    network play's games; none: network play's)
//   hello  {build, name, version[, kind][, names: true][, hide_country: true]} -> welcome {address, country, turn[, relay_back][, name_ok: false]} (names: this game can
//                                           tell its player that a name was refused, so its names are filtered (src/names.js); name_ok:
//                                           refused, the others see PLAYER; games without it keep their names as they are; country: Cloudflare's two letters for the
//                                           player, "" if none, or hidden (hide_country: nobody told, itself neither): a host shows its own with its seat)
//   list   {from}                        -> games {games: [{code, name, seats, taken, watchers, started, session, country,
//                                                  ms}], from, total} (LIST_PAGE from `from`: waiting first, then in
//                                                  progress with a cabinet free, then full ones (to watch))
//   host   {name, seats, public, session, port, candidates[, takeover: code][, key]}
//                                        -> hosted {code} (key: a secret of the machine's, kept with its game, told to
//                                           nobody: with it the machine lists its game again over a new connection)
//   whose  {session, key}                -> whose {rooms: [{code, taken, seats, ago}]} (a host back after losing
//                                           everyone: who else has listed this game, `ago` ms ago; its own left out)
//   update {taken, started[, watchers, stage, area, difficulty, port, candidates]}  (the host's game; stage and area: what its game is playing;
//                                        difficulty: its arcade level + 1, 1 easiest - 5 hardest, release 6; candidates:
//                                        its addresses again, a relay come since it offered the game)
//   unhost {}
//   join   {code, port, candidates[, watch]}
//                                        -> joining {code, name, seats, session, candidates, country} (watch: a
//                                           spectator, let into a full game too)
//                                           and the host gets joiner {name, candidates, country, watch} (each the
//                                           other's country, as the lobby has it: never what a game says)
//   turn   {[watch]}                     -> turn {iceServers} (short-lived TURN credentials; watch: for a spectator, whose
//                                           relay is the first to go near the month's cap: RELAY_CAP below)
//   "ping"                               -> "pong" (answered without waking the object)
//
// Errors: error {why}. Candidates are "ip:port" strings: the addresses a
// machine can be reached at (its own on its networks, its public one as
// STUN saw it); the lobby adds the address it sees the player at.
// Games are listed only to players with the same build (the same game,
// ROMs and version); private games only by their code. The list says how
// many public games are on other builds (others), and a join by the code
// of one says its version (the game asks the player to update).

import { DurableObject } from "cloudflare:workers";
import { discordBack } from "./discord.js";
import { estimate } from "./distance.js";
import { friendsAdmin, friendsIn } from "./friends.js";
import { fine } from "./names.js";

export { Friends } from "./friends.js"; // (the friends list: an object of its own)

const CODE_LETTERS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; // (no I, O, 0, 1)
const CODE_LENGTH = 6;
const MAX_MESSAGE = 4096;
const MAX_CANDIDATES = 8;
const LIST_PAGE = 50; // games a list message
const ROOM_KEPT = 30 * 60 * 1000; // ms a game in progress is kept after its host goes, to take over
// ms a host may say nothing before its game is taken as gone (issue 52): a machine whose power or internet went leaves
// its connection open here for a long time, its game listed and nobody answering. Every version of the game pings each
// 30 s when it has nothing else to say, from a thread the game's own speed doesn't touch: three pings missed. Its game
// is hidden, not deleted: the host's next word shows it again, under its code.
const HOST_GONE = 90 * 1000;

// The relay's cap (owner, 2026-12-24): Cloudflare bills what its relay sends to players, $0.05 a GB past 1,000 GB a month
// (GB: 1e9 bytes; its month: BILL_DAY). The month's figure is read from Cloudflare's analytics, at most every USAGE_EVERY and only
// when a login is asked for (or, past `players`, by an alarm while logins given out are still good). Past each:
//   watchers  spectators get no login
//   players   nobody gets one (welcome says there is no relay); games on the relay go on
//   all       the logins given out are taken back (at most a day old: LOGIN_TTL)
// Direct games, a LAN's and Arcade link's rooms on one never ask for a login. Needs the secrets USAGE_TOKEN (read-only: Account
// Analytics) and USAGE_ACCOUNT (the account's id); without them there is no cap, as before.
const RELAY_CAP = { watchers: 800e9, players: 900e9, all: 980e9 };
// The day (UTC) the account's month for it starts: "Realtime renews on" in the dashboard's subscriptions, not the 1st
// (counted from the 1st, 394 GB was read where the bill said 472, 2026-12-24).
const BILL_DAY = 26;
const USAGE_EVERY = 10 * 60 * 1000;
const USAGE_TIMEOUT = 3000; // (the game waits 5 s for its login)
// A figure that can't be read: the last one, and this much for each hour since (twice the busiest day so far, 2026-12):
// it stops early rather than late.
const GUESS_AN_HOUR = 2.5e9;
const LOGIN_TTL = 86400; // s
const REVOKES = 40; // logins taken back a turn (the free plan allows 50 requests out in one)

// What is kept about players, for them to read: PRIVACY.md (keep it true: what friends.js, discord.js and this file keep).
const PRIVACY = "https://github.com/tastyrepublic/spikeout-recomp/blob/main/PRIVACY.md";

export default {
	async fetch(request, env) {
		const url = new URL(request.url);
		if (url.pathname === "/v1/lobby") {
			if (request.method !== "GET" || request.headers.get("Upgrade") !== "websocket")
				return new Response("expected a WebSocket", { status: 426 });
			return env.LOBBY.getByName("lobby").fetch(request);
		}
		if (url.pathname === "/v1/friends") return friendsIn(request, env);
		if (url.pathname === "/v1/friends/discord") return discordBack(request, env, url);
		if (url.pathname === "/privacy") return Response.redirect(PRIVACY); // (the game opens this address)
		if (url.pathname === "/") return new Response("Spikeout lobby\n", { headers: { "Content-Type": "text/plain" } });
		if (url.pathname === "/v1/stats" || url.pathname === "/v1/problem" || url.pathname === "/v1/inputs") return reportIn(request, env, url);
		if (url.pathname.startsWith("/v1/admin/")) return admin(request, env, url);
		return new Response("not found", { status: 404 });
	},
};

// ---- Reports sent by the game itself (the player's yes asked first: tools/problem_report.hpp, part 2) ----
//   POST /v1/stats?version=V    a network game's numbers, a JSON object (MAX_STATS bytes at most)
//   POST /v1/problem?version=V  a problem bundle, locked to the project owner's key ("SPKLOCK1...")
//   POST /v1/inputs?version=V   a network game's inputs (every seat's presses, frame by frame), locked the same way
// Locked ones kept in R2 (the REPORTS bucket, problems/ and inputs/; listed in the Reports database), unreadable without
// that key. Never past R2's free 10 GB: the oldest let go once KEPT (8 GB) is passed, the database adding up every
// file's size; and the bucket's own rule deletes anything older than 90 days whatever the count. Each kind a day from
// one address at most its LOCKED[kind].day, a file at most its .most (the address only counted, hashed: never kept).
// The owner's (a secret, ADMIN_TOKEN: `npx wrangler secret put ADMIN_TOKEN`; without it, none of these):
//   GET /v1/admin/stats?after=ID      the numbers, oldest first (ADMIN_PAGE a time)
//   GET /v1/admin/problems?after=ID   the bundles' list; /v1/admin/inputs?after=ID the inputs' list
//   GET /v1/admin/file/KEY            one of them (tools/fetch-reports.ps1 takes them, gamerun --unlock opens them)
const MAX_STATS = 8192;
const STATS_A_DAY = 60;
const LOCKED = {
	problem: { most: 24 << 20, day: 12, folder: "problems", ext: ".zip.locked" },
	inputs: { most: 8 << 20, day: 30, folder: "inputs", ext: ".inputs.locked" },
};
const ADMIN_PAGE = 500;
const KEPT = 8 * 1024 * 1024 * 1024;
// R2's free operations a month: 1,000,000 class A (a file stored, a list), 10,000,000 class B (a file read). Half of
// each at most (counted here, a month at a time: past it a file is refused, "full for this month", and the game keeps it
// to send another time; nothing is charged). Deletes (free on R2) counted with class A, to be safe.
const R2_A_MONTH = 500_000;
const R2_B_MONTH = 5_000_000;

async function reportIn(request, env, url) {
	if (request.method !== "POST") return new Response("POST only", { status: 405 });
	const kind = url.pathname.slice("/v1/".length); // stats, problem, inputs
	const version = text(url.searchParams.get("version"), 40);
	const body = new Uint8Array(await request.arrayBuffer());
	const locked = LOCKED[kind];
	if (!locked) {
		if (body.length === 0 || body.length > MAX_STATS) return new Response("too big", { status: 413 });
		let parsed;
		try {
			parsed = JSON.parse(new TextDecoder().decode(body));
		} catch {
			return new Response("not JSON", { status: 400 });
		}
		if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return new Response("not an object", { status: 400 });
	} else {
		if (body.length < 80 || body.length > locked.most) return new Response("wrong size", { status: 413 });
		if (new TextDecoder().decode(body.slice(0, 8)) !== "SPKLOCK1") return new Response("not locked", { status: 400 });
		if (!env.REPORTS) return new Response("not kept here", { status: 503 });
	}
	const who = await hashed(request.headers.get("CF-Connecting-IP") || "");
	const country = (request.cf && request.cf.country) || "";
	const db = env.REPORTS_DB.getByName("reports");
	if (!(await db.allow(who, kind, locked ? locked.day : STATS_A_DAY))) return new Response("enough for today", { status: 429 });
	if (locked && !(await db.spend("r2a", Number(env.REPORTS_A_MONTH) || R2_A_MONTH, 1)))
		return new Response("full for this month", { status: 503 });
	if (!locked) {
		await db.addStats(version, country, new TextDecoder().decode(body));
	} else {
		const key = `${locked.folder}/${new Date().toISOString().slice(0, 10)}/${crypto.randomUUID()}${locked.ext}`;
		await env.REPORTS.put(key, body);
		const kept = Number(env.REPORTS_KEPT) || KEPT; // (tests: a smaller cap)
		for (const old of await db.addFile(kind, version, country, key, body.length, kept)) {
			await db.spend("r2a", Infinity, 1); // (counted, never refused: the cap must hold)
			await env.REPORTS.delete(old); // (past it: the oldest)
		}
	}
	return new Response("thanks\n", { headers: { "Content-Type": "text/plain" } });
}

async function hashed(address) {
	const d = await crypto.subtle.digest("SHA-256", new TextEncoder().encode("spikeout reports " + address));
	return [...new Uint8Array(d).slice(0, 12)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

async function admin(request, env, url) {
	const token = (env.ADMIN_TOKEN || "").trim(); // (a secret typed or piped in may end in a line break)
	if (!token || (request.headers.get("Authorization") || "").trim() !== `Bearer ${token}`) return new Response("not found", { status: 404 });
	if (url.pathname.startsWith("/v1/admin/friends")) return friendsAdmin(request, env, url);
	const db = env.REPORTS_DB.getByName("reports");
	const after = Number(url.searchParams.get("after")) || 0;
	if (url.pathname === "/v1/admin/relay") return Response.json(await env.LOBBY.getByName("lobby").relayState());
	if (url.pathname === "/v1/admin/stats") return Response.json(await db.stats(after, ADMIN_PAGE));
	if (url.pathname === "/v1/admin/problems") return Response.json(await db.files("problem", after, ADMIN_PAGE));
	if (url.pathname === "/v1/admin/inputs") return Response.json(await db.files("inputs", after, ADMIN_PAGE));
	if (url.pathname === "/v1/admin/usage")
		return Response.json({ month: await db.month(), r2a: [await db.spent("r2a"), Number(env.REPORTS_A_MONTH) || R2_A_MONTH],
			r2b: [await db.spent("r2b"), Number(env.REPORTS_B_MONTH) || R2_B_MONTH], stored: await db.stored(), kept: Number(env.REPORTS_KEPT) || KEPT });
	if (url.pathname.startsWith("/v1/admin/file/") && env.REPORTS) {
		const key = decodeURIComponent(url.pathname.slice("/v1/admin/file/".length));
		const ok = Object.values(LOCKED).some((l) => key.startsWith(l.folder + "/"));
		if (ok && !(await db.spend("r2b", Number(env.REPORTS_B_MONTH) || R2_B_MONTH, 1))) return new Response("full for this month", { status: 503 });
		const o = ok ? await env.REPORTS.get(key) : null;
		if (!o) return new Response("not found", { status: 404 });
		return new Response(o.body, { headers: { "Content-Type": "application/octet-stream" } });
	}
	return new Response("not found", { status: 404 });
}

// What came: a database of its own (not the lobby's: its games' traffic never waits on it).
export class Reports extends DurableObject {
	constructor(ctx, env) {
		super(ctx, env);
		const sql = this.ctx.storage.sql;
		sql.exec(`CREATE TABLE IF NOT EXISTS stats (id INTEGER PRIMARY KEY AUTOINCREMENT, at INTEGER, version TEXT, country TEXT, json TEXT)`);
		sql.exec(`CREATE TABLE IF NOT EXISTS files (id INTEGER PRIMARY KEY AUTOINCREMENT, kind TEXT, at INTEGER, version TEXT, country TEXT, key TEXT, size INTEGER)`);
		sql.exec(`CREATE TABLE IF NOT EXISTS uses (who TEXT, kind TEXT, day TEXT, n INTEGER, PRIMARY KEY (who, kind, day))`);
		sql.exec(`CREATE TABLE IF NOT EXISTS months (month TEXT, kind TEXT, n INTEGER, PRIMARY KEY (month, kind))`);
	}
	allow(who, kind, most) {
		const sql = this.ctx.storage.sql;
		const day = new Date().toISOString().slice(0, 10);
		sql.exec(`DELETE FROM uses WHERE day < ?`, day); // (yesterday's counts: gone)
		const row = sql.exec(`SELECT n FROM uses WHERE who = ? AND kind = ? AND day = ?`, who, kind, day).toArray()[0];
		const n = row ? row.n : 0;
		if (n >= most) return false;
		sql.exec(`INSERT OR REPLACE INTO uses (who, kind, day, n) VALUES (?, ?, ?, ?)`, who, kind, day, n + 1);
		return true;
	}
	month() {
		return new Date().toISOString().slice(0, 7); // (UTC, as Cloudflare's billing month: 2026-11)
	}
	spent(kind) {
		const row = this.ctx.storage.sql.exec(`SELECT n FROM months WHERE month = ? AND kind = ?`, this.month(), kind).toArray()[0];
		return row ? row.n : 0;
	}
	// This month's count of `kind` up by `n`, unless that would pass `most` (false: not done).
	spend(kind, most, n) {
		const had = this.spent(kind);
		if (had + n > most) return false;
		this.ctx.storage.sql.exec(`INSERT OR REPLACE INTO months (month, kind, n) VALUES (?, ?, ?)`, this.month(), kind, had + n);
		return true;
	}
	stored() {
		return this.ctx.storage.sql.exec(`SELECT COALESCE(SUM(size), 0) AS t FROM files`).one().t;
	}
	addStats(version, country, json) {
		this.ctx.storage.sql.exec(`INSERT INTO stats (at, version, country, json) VALUES (?, ?, ?, ?)`, Date.now(), version, country, json);
	}
	addFile(kind, version, country, key, size, most) { // (the keys of those let go, past `most` bytes in all: oldest first)
		const sql = this.ctx.storage.sql;
		sql.exec(`INSERT INTO files (kind, at, version, country, key, size) VALUES (?, ?, ?, ?, ?, ?)`, kind, Date.now(), version, country, key, size);
		const gone = [];
		let total = sql.exec(`SELECT COALESCE(SUM(size), 0) AS t FROM files`).one().t;
		while (total > most) {
			const old = sql.exec(`SELECT id, key, size FROM files ORDER BY id LIMIT 1`).one();
			sql.exec(`DELETE FROM files WHERE id = ?`, old.id);
			gone.push(old.key);
			total -= old.size;
		}
		return gone;
	}
	stats(after, most) {
		return this.ctx.storage.sql.exec(`SELECT * FROM stats WHERE id > ? ORDER BY id LIMIT ?`, after, most).toArray();
	}
	files(kind, after, most) {
		return this.ctx.storage.sql.exec(`SELECT * FROM files WHERE kind = ? AND id > ? ORDER BY id LIMIT ?`, kind, after, most).toArray();
	}
}

function text(v, max) {
	return typeof v === "string" ? v.slice(0, max) : "";
}


function candidates(list, seen) {
	const out = [];
	if (Array.isArray(list))
		for (const c of list.slice(0, MAX_CANDIDATES))
			if (typeof c === "string" && /^\d{1,3}(\.\d{1,3}){3}:\d{1,5}$/.test(c) && !out.includes(c)) out.push(c);
	if (seen && !out.includes(seen)) out.push(seen);
	return out;
}

export class Lobby extends DurableObject {
	constructor(ctx, env) {
		super(ctx, env);
		this.ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair("ping", "pong"));
	}

	async fetch(request) {
		const [client, server] = Object.values(new WebSocketPair());
		this.ctx.acceptWebSocket(server);
		server.serializeAttachment({
			ip: request.headers.get("CF-Connecting-IP") || "",
			country: (request.cf && request.cf.country) || "", // (Cloudflare's: two letters, shown with a listed game)
			lat: request.cf ? parseFloat(request.cf.latitude) : NaN, // (roughly where: a listed game's estimated speed)
			lon: request.cf ? parseFloat(request.cf.longitude) : NaN,
			name: "",
			build: "",
			game: null, // the game this player offers
		});
		return new Response(null, { status: 101, webSocket: client });
	}

	// ---- The relay's cap (RELAY_CAP) ----
	hasRelay() {
		return Boolean(this.env.TURN_KEY_ID && this.env.TURN_KEY_API_TOKEN);
	}
	capped() {
		return Boolean(this.env.USAGE_TOKEN && this.env.USAGE_ACCOUNT);
	}
	limit(which) { // (tests: another scale)
		return RELAY_CAP[which] * (Number(this.env.CAP_SCALE) || 1);
	}
	// The billing month `now` is in: its first day, ms.
	billStart(now) {
		const d = new Date(now);
		return Date.UTC(d.getUTCFullYear(), d.getUTCMonth() - (d.getUTCDate() < BILL_DAY ? 1 : 0), BILL_DAY);
	}
	// What the relay is taken to have sent this month: the last figure read, a guess for the time since once that is old.
	async used(now = Date.now()) {
		const every = Number(this.env.USAGE_EVERY) || USAGE_EVERY;
		const start = this.billStart(now), month = new Date(start).toISOString().slice(0, 10);
		const last = await this.ctx.storage.get("usage");
		const [bytes, at] = last && last.month === month ? [last.bytes, last.at] : [0, start];
		const old = now - at;
		return { bytes: old <= 2 * every ? bytes : bytes + (old / 3600e3) * GUESS_AN_HOUR * (Number(this.env.CAP_SCALE) || 1), read: bytes, at, old, month };
	}
	// The day the relay is back, once used up for players ("2027-01-26": the next billing month's first), else none: the
	// game says so to a player who can't be reached without it.
	async relayBack(bytes) {
		if (!this.hasRelay() || !this.capped()) return undefined;
		return (bytes ?? (await this.used()).bytes) >= this.limit("players") ? this.nextBill() : undefined;
	}
	nextBill() {
		const d = new Date(this.billStart(Date.now()));
		return new Date(Date.UTC(d.getUTCFullYear(), d.getUTCMonth() + 1, BILL_DAY)).toISOString().slice(0, 10);
	}
	// The figure read again if it is older than USAGE_EVERY; one asking at a time, an unanswered one not asked again for a minute.
	async readUsage() {
		if (!this.capped()) return;
		const every = Number(this.env.USAGE_EVERY) || USAGE_EVERY;
		if ((await this.used()).old < every || Date.now() - (this.usageFailed || 0) < Math.min(every, 60000)) return;
		this.reading ||= this.askUsage().catch((e) => {
			this.usageFailed = Date.now(), this.usageWhy = String((e && e.message) || e).slice(0, 200);
			console.warn(`relay cap: the month's usage can't be read (${this.usageWhy})`);
		}).finally(() => (this.reading = null));
		await this.reading;
	}
	async askUsage() {
		const now = Date.now(), start = this.billStart(now), DAY = 86400e3;
		const date = (ms) => new Date(ms).toISOString().slice(0, 10);
		// (in two halves: a month in one may pass the longest span a question may have)
		const half = (name, from, to) => `${name}: callsTurnUsageAdaptiveGroups(limit: 1, filter: {date_geq: "${date(from)}", date_leq: "${date(to)}"}) { sum { egressBytes } }`;
		const middle = start + 15 * DAY;
		const parts = [half("a", start, Math.min(now, middle - DAY))];
		if (now >= middle) parts.push(half("b", middle, now));
		const r = await fetch(this.env.USAGE_URL || "https://api.cloudflare.com/client/v4/graphql", {
			method: "POST",
			signal: AbortSignal.timeout(USAGE_TIMEOUT),
			headers: { Authorization: `Bearer ${this.env.USAGE_TOKEN.trim()}`, "Content-Type": "application/json" },
			body: JSON.stringify({ query: `query($account: string!) { viewer { accounts(filter: {accountTag: $account}) { ${parts.join(" ")} } } }`,
				variables: { account: this.env.USAGE_ACCOUNT.trim() } }),
		});
		if (!r.ok) throw new Error(`answered ${r.status}`);
		const body = await r.json();
		if (body.errors && body.errors.length) throw new Error(body.errors[0].message);
		const account = body.data && body.data.viewer && body.data.viewer.accounts && body.data.viewer.accounts[0];
		if (!account) throw new Error("no such account");
		let bytes = 0;
		for (const part of ["a", "b"].slice(0, parts.length)) {
			if (!Array.isArray(account[part])) throw new Error("no figure in the answer");
			for (const g of account[part]) {
				const n = g && g.sum && g.sum.egressBytes;
				if (!Number.isFinite(n) || n < 0) throw new Error("a figure that isn't one");
				bytes += n;
			}
		}
		await this.ctx.storage.put("usage", { month: date(start), bytes, at: now });
		this.usageFailed = 0, this.usageWhy = "";
	}
	// The next alarm while logins given out are kept: past `players` soon, to look at the usage again (nobody asks for a
	// login any more); else once the newest has ended, to forget them.
	async watchUsage() {
		if (!this.capped() || !(await this.ctx.storage.list({ prefix: "login:", limit: 1 })).size) return;
		const past = (await this.used()).bytes >= this.limit("players");
		const at = Date.now() + (past ? Number(this.env.USAGE_EVERY) || USAGE_EVERY : LOGIN_TTL * 1000);
		const set = await this.ctx.storage.getAlarm();
		if (!set || at < set) await this.ctx.storage.setAlarm(at);
	}
	async alarm() {
		await this.readUsage();
		let next = 0;
		const logins = await this.ctx.storage.list({ prefix: "login:" });
		const ended = [...logins].filter(([, until]) => until <= Date.now()).map(([k]) => k);
		for (let i = 0; i < ended.length; i += 128) await this.ctx.storage.delete(ended.slice(i, i + 128));
		if ((await this.used()).bytes >= this.limit("all")) {
			const open = [...logins.keys()].filter((k) => !ended.includes(k));
			const done = await Promise.all(open.slice(0, REVOKES).map(async (k) => ((await this.revoke(k.slice(6))) ? k : null)));
			const gone = done.filter(Boolean);
			if (gone.length) await this.ctx.storage.delete(gone);
			console.warn(`relay cap: ${gone.length} of ${open.length} logins taken back`);
			if (open.length > REVOKES && gone.length) next = 5000; // (the rest)
		}
		if (next) await this.ctx.storage.setAlarm(Date.now() + next);
		else await this.watchUsage();
	}
	async revoke(user) {
		try {
			const r = await fetch(`${this.turnUrl()}/credentials/${encodeURIComponent(user)}/revoke`, {
				method: "POST", signal: AbortSignal.timeout(10000), headers: { Authorization: `Bearer ${this.env.TURN_KEY_API_TOKEN}` },
			});
			await r.body?.cancel();
			return r.ok;
		} catch {
			return false; // (tried again at the next look)
		}
	}
	turnUrl() {
		return `${this.env.TURN_URL || "https://rtc.live.cloudflare.com/v1/turn"}/keys/${this.env.TURN_KEY_ID}`;
	}
	// For the owner (GET /v1/admin/relay).
	async relayState() {
		const u = await this.used();
		return { relay: this.hasRelay(), capped: this.capped(), month: u.month, gb: Math.round(u.bytes / 1e7) / 100, read_gb: Math.round(u.read / 1e7) / 100,
			read_ago_s: Math.round(u.old / 1000), guessed: u.bytes !== u.read, why: this.usageWhy || "",
			limits_gb: Object.fromEntries(Object.keys(RELAY_CAP).map((k) => [k, this.limit(k) / 1e9])),
			logins: (await this.ctx.storage.list({ prefix: "login:" })).size };
	}

	players() {
		return this.ctx.getWebSockets().map((ws) => ({ ws, a: ws.deserializeAttachment() || {} }));
	}

	// A host not heard from for HOST_GONE: neither a message nor a ping (answered without waking this object: the time of
	// the last answer is the connection's own).
	gone(p) {
		const pinged = this.ctx.getWebSocketAutoResponseTimestamp(p.ws);
		const heard = Math.max(p.a.heard || 0, (p.a.game && p.a.game.at) || 0, pinged ? pinged.getTime() : 0);
		return Date.now() - heard > (Number(this.env.HOST_GONE) || HOST_GONE); // (tests: a shorter time)
	}

	findGame(code, build, kind = null) {
		for (const p of this.players())
			if (p.a.game && p.a.game.code === code && (build === null || p.a.build === build) && (kind === null || (p.a.kind || "") === kind))
				return p; // (null: any build, any kind)
		return null;
	}

	newCode() {
		for (;;) {
			const bytes = crypto.getRandomValues(new Uint8Array(CODE_LENGTH));
			const code = Array.from(bytes, (b) => CODE_LETTERS[b % CODE_LETTERS.length]).join("");
			if (!this.players().some((p) => p.a.game && p.a.game.code === code)) return code;
		}
	}

	async webSocketMessage(ws, message) {
		const send = (m) => ws.send(JSON.stringify(m));
		if (typeof message !== "string" || message.length > MAX_MESSAGE) return send({ t: "error", why: "message too big" });
		let m;
		try {
			m = JSON.parse(message);
		} catch {
			return send({ t: "error", why: "not JSON" });
		}
		const a = ws.deserializeAttachment() || {};
		a.heard = Date.now(); // (gone: a host's word, the one offering its game too)
		if (a.game) ws.serializeAttachment(a); // (else kept as it offers one)
		const seen = a.ip && /^\d{1,3}(\.\d{1,3}){3}$/.test(a.ip) ? a.ip : ""; // (IPv4 only for now)

		switch (m.t) {
			case "hello":
				a.build = text(m.build, 32);
				a.name = text(m.name, 32);
				a.names = m.names === true; // (older games couldn't say why a name changed: not filtered)
				const named = !a.names || fine(a.name);
				if (!named) a.name = "PLAYER";
				if (m.hide_country === true) a.country = ""; // (Show my country is off: no flag in rooms and lists either)
				a.version = text(m.version, 32); // ("" from builds before 2026-11-05)
				a.kind = m.kind === "direct" ? "direct" : ""; // (direct connect's rooms, docs/direct-connect.md: a list of their own)
				ws.serializeAttachment(a);
				// (the relay as last known: asked again behind the answer, never making it wait)
				// (unless it would say no for want of a figure: the first ever, or a long quiet)
				if (this.hasRelay() && this.capped()) {
					const u = await this.used();
					if (u.bytes >= this.limit("players") && u.bytes !== u.read) await this.readUsage();
					else this.ctx.waitUntil(this.readUsage());
				}
				const back = await this.relayBack();
				return send({ t: "welcome", address: a.ip, country: a.country, turn: this.hasRelay() && !back, relay_back: back, name_ok: named ? undefined : false });

			case "list": {
				// Those waiting for players first, then those in progress with an
				// empty cabinet; the nearest (estimate) first in each, then the newest. A page of LIST_PAGE from
				// `from`, and how many there are (the game asks for the next page).
				const open = [];
				let others = 0; // (public games on other versions: the game tells the player there are some)
				for (const p of this.players())
					if (!p.a.game || !p.a.game.public || (p.a.kind || "") !== (a.kind || "")) continue; // (each kind its own list)
					else if (this.gone(p)) continue;
					else if (p.a.build === a.build) open.push(p.a); // (in progress too; full ones to watch)
					else ++others;
				const near = (h) => { const e = estimate(a, h); return e < 0 ? 1e9 : e; }; // (nearest first; unknown last)
				const full = (g) => Number(g.taken >= g.seats);
				open.sort((x, y) => full(x.game) - full(y.game) || Number(x.game.started) - Number(y.game.started) || near(x) - near(y) || (y.game.created || 0) - (x.game.created || 0));
				const from = Math.max(0, Number(m.from) | 0);
				const games = open.slice(from, from + LIST_PAGE).map((h) => ({
					code: h.game.code,
					name: h.game.name,
					seats: h.game.seats,
					taken: h.game.taken,
					watchers: h.game.watchers || 0,
					started: h.game.started,
					stage: h.game.stage || 0,
					area: h.game.area || 0,
					difficulty: h.game.difficulty || 0,
					session: h.game.session,
					country: h.country || "",
					ms: estimate(a, h),
				}));
				return send({ t: "games", games, from, total: open.length, others, relay_back: await this.relayBack() });
			}

			case "host": {
				if (!a.build) return send({ t: "error", why: "say hello first" });
				const seats = Math.min(4, Math.max(2, Number(m.seats) | 0));
				const port = Number(m.port) | 0;
				const session = text(m.session, 20);
				a.game = {
					code: a.game ? a.game.code : this.newCode(),
					name: (!a.names || fine(text(m.name, 32))) && text(m.name, 32) || a.name,
					seats,
					taken: 1,
					started: false,
					public: m.public !== false,
					session,
					key: text(m.key, 16),
					created: Date.now(),
					at: Date.now(), // (since when this machine hosts it: whose)
					candidates: candidates(m.candidates, seen && port ? `${seen}:${port}` : ""),
				};
				// Taking over a room whose host left its game in progress (a player
				// in it hosts it now): the same code, name, seats and listing, if the
				// session is that room's (only its players know it) and it's free.
				// Or the same machine over a new connection, its last one dead with nobody told yet (its internet gone
				// a while): known by its key; that connection's game is this one's then. So is the game of a host that
				// has gone (HOST_GONE), for a player of it, as if its connection had closed.
				if (m.takeover) {
					const code = text(m.takeover, CODE_LENGTH).toUpperCase();
					const mine = session ? this.players().find((p) => p.ws !== ws && p.a.build === a.build && p.a.game &&
						p.a.game.code === code && p.a.game.session === session && ((a.game.key && p.a.game.key === a.game.key) || (p.a.game.started && this.gone(p)))) : null;
					if (mine) {
						const { name, seats: all, public: open, created, at } = mine.a.game;
						Object.assign(a.game, { code, name, seats: all, public: open, created, at });
						mine.a.game = null;
						mine.ws.serializeAttachment(mine.a);
					}
					const was = await this.ctx.storage.get(`room:${code}`);
					if (was && was.until > Date.now() && was.build === a.build && was.session === session && session &&
						!this.players().some((p) => p.a.game && p.a.game.code === code)) {
						Object.assign(a.game, { code, name: was.name, seats: was.seats, public: was.public, created: was.created });
						await this.ctx.storage.delete(`room:${code}`);
					} else if (!mine && a.game.key && session && code.length === CODE_LENGTH && [...code].every((c) => CODE_LETTERS.includes(c)) &&
						!(was && was.until > Date.now()) && !this.players().some((p) => p.a.game && p.a.game.code === code)) {
						// (a waiting room's connection closed, or every connection as the lobby was updated: nothing remembered;
						// its host back with the code its players know, if nobody has it)
						a.game.code = code;
					}
				}
				ws.serializeAttachment(a);
				return send({ t: "hosted", code: a.game.code });
			}

			case "update":
				if (!a.game) return send({ t: "error", why: "no game offered" });
				a.game.taken = Math.min(a.game.seats, Math.max(1, Number(m.taken) | 0));
				a.game.started = Boolean(m.started);
				// (its addresses again: a relay it had none of when it offered the game; optional, 2026-12-22)
				if (Array.isArray(m.candidates)) {
					const port = Number(m.port) | 0;
					a.game.candidates = candidates(m.candidates, seen && port ? `${seen}:${port}` : "");
				}
				if (m.watchers !== undefined) a.game.watchers = Math.min(4, Math.max(0, Number(m.watchers) | 0));
				// (the game's stage and area, as the host's game has them: shown beside the room in the list; 0.1.0-preview5)
				if (m.stage !== undefined) a.game.stage = Math.min(15, Math.max(0, Number(m.stage) | 0));
				if (m.area !== undefined) a.game.area = Math.min(255, Math.max(0, Number(m.area) | 0));
				// (the room's difficulty, the master cabinet's level + 1, shown as a coloured pill; optional: older builds send none)
				if (m.difficulty !== undefined) a.game.difficulty = Math.min(5, Math.max(0, Number(m.difficulty) | 0));
				ws.serializeAttachment(a);
				return;

			case "whose": {
				const session = text(m.session, 20), key = text(m.key, 16);
				const rooms = session ? this.players().filter((p) => p.a.game && p.a.game.session === session && p.a.build === a.build &&
					(p.a.kind || "") === (a.kind || "") && !(key && p.a.game.key === key)) : [];
				return send({ t: "whose", rooms: rooms.map(({ a: { game: g } }) => ({ code: g.code, taken: g.taken, seats: g.seats,
					ago: Math.max(0, Date.now() - (g.at || g.created || 0)) })) });
			}

			case "unhost":
				a.game = null;
				ws.serializeAttachment(a);
				return;

			case "join": {
				const code = text(m.code, CODE_LENGTH).toUpperCase();
				const host = this.findGame(code, a.build, a.kind || "");
				if (!host) {
					const elsewhere = this.findGame(code, null);
					if (!elsewhere) return send({ t: "error", why: "no game with that code" });
					if ((elsewhere.a.kind || "") !== (a.kind || "")) // (the code of the other kind's room)
						return send({ t: "error", why: elsewhere.a.kind === "direct" ? "that code is an Arcade link room" : "that code is a Network play game, not an Arcade link room" });
					const v = elsewhere.a.version;
					return send({ t: "error", why: v && v !== a.version ? `that game is on version ${v} (this is ${a.version || "older"})` : "that game is on another version", version: v || "" });
				}
				if (this.gone(host)) return send({ t: "error", why: "that game's host has gone (nothing heard from it for a while)" });
				const g = host.a.game;
				if (g.taken >= g.seats && !m.watch) return send({ t: "error", why: "that game is full" });
				const port = Number(m.port) | 0;
				const mine = candidates(m.candidates, seen && port ? `${seen}:${port}` : "");
				host.ws.send(JSON.stringify({ t: "joiner", name: a.name, candidates: mine, country: a.country, watch: Boolean(m.watch) }));
				return send({ t: "joining", code, name: g.name, seats: g.seats, session: g.session, candidates: g.candidates, country: host.a.country, difficulty: g.difficulty || 0 });
			}

			case "turn": {
				if (!this.hasRelay()) return send({ t: "error", why: "no relay here" });
				if (this.capped()) {
					await this.readUsage();
					const { bytes } = await this.used();
					if (bytes >= this.limit("players")) await this.watchUsage();
					if (bytes >= this.limit("players")) return send({ t: "error", why: "the relay is used up for this month", relay_back: this.nextBill() });
					if (m.watch && bytes >= this.limit("watchers")) return send({ t: "error", why: "the relay is kept for players for the rest of this month", relay_back: this.nextBill(), kept: true });
				}
				const r = await fetch(
					`${this.turnUrl()}/credentials/generate-ice-servers`,
					{
						method: "POST",
						headers: { Authorization: `Bearer ${this.env.TURN_KEY_API_TOKEN}`, "Content-Type": "application/json" },
						body: JSON.stringify({ ttl: LOGIN_TTL }),
					},
				);
				if (!r.ok) return send({ t: "error", why: `relay: ${r.status}` });
				const body = await r.json();
				// (kept until it ends: taken back past the cap)
				if (this.capped())
					for (const s of body.iceServers || []) if (s && s.username) await this.ctx.storage.put(`login:${s.username}`, Date.now() + LOGIN_TTL * 1000);
				if (this.capped()) await this.watchUsage();
				return send({ t: "turn", iceServers: body.iceServers });
			}

			default:
				return send({ t: "error", why: "unknown message" });
		}
	}

	// A host gone: its game goes with its connection, but is remembered for a
	// while (ROOM_KEPT), for a player of a game in progress to take over.
	async remember(ws) {
		const a = ws.deserializeAttachment() || {};
		const g = a.game;
		if (g && g.started && g.code && g.session)
			await this.ctx.storage.put(`room:${g.code}`, {
				session: g.session, build: a.build, name: g.name, seats: g.seats, public: g.public, created: g.created,
				until: Date.now() + ROOM_KEPT,
			});
	}

	async webSocketClose(ws, code, reason) {
		await this.remember(ws);
		ws.close(code, reason); // (its game, in its attachment, goes with it)
	}

	async webSocketError(ws) {
		await this.remember(ws);
		ws.close(1011, "error");
	}
}
