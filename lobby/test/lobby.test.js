// The lobby, run on this machine (wrangler dev), driven by WebSocket
// clients as the game would: `npm test`.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { tmpdir } from "node:os";
import { join } from "node:path";

const PORT = 8790;
const HOST_GONE = 8000; // (90 s live; longer here than any other test leaves a host silent)
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let dev;

before(async () => {
	dev = spawn("npx", ["wrangler", "dev", "--port", String(PORT), "--ip", "127.0.0.1", "--var", "ADMIN_TOKEN:test-admin", "--var", `HOST_GONE:${HOST_GONE}`, "--var", "REPORTS_KEPT:6000000", "--var", "REPORTS_A_MONTH:40", "--persist-to", join(tmpdir(), `spikeout-lobby-test-${Date.now()}`)], {
		cwd: new URL("..", import.meta.url),
		shell: true,
		stdio: ["ignore", "pipe", "pipe"],
	});
	await new Promise((resolve, reject) => {
		const timer = setTimeout(() => reject(new Error("wrangler dev didn't start")), 60000);
		const look = (chunk) => {
			if (/Ready on/.test(chunk.toString())) {
				clearTimeout(timer);
				resolve();
			}
		};
		dev.stdout.on("data", look);
		dev.stderr.on("data", look);
	});
});

after(() => {
	if (process.platform === "win32") spawn("taskkill", ["/pid", String(dev.pid), "/T", "/F"]);
	else dev.kill();
});

// A player: send, and wait for the next message of a type.
async function player() {
	const ws = new WebSocket(`ws://127.0.0.1:${PORT}/v1/lobby`);
	const inbox = [];
	const waiting = [];
	ws.addEventListener("message", (e) => {
		const m = e.data === "pong" ? { t: "pong" } : JSON.parse(e.data);
		const w = waiting.findIndex((x) => x.t === m.t);
		if (w >= 0) waiting.splice(w, 1)[0].resolve(m);
		else inbox.push(m);
	});
	await new Promise((resolve, reject) => {
		ws.addEventListener("open", resolve);
		ws.addEventListener("error", reject);
	});
	return {
		send: (m) => ws.send(typeof m === "string" ? m : JSON.stringify(m)),
		next: (t) =>
			new Promise((resolve, reject) => {
				const i = inbox.findIndex((m) => m.t === t);
				if (i >= 0) return resolve(inbox.splice(i, 1)[0]);
				const timer = setTimeout(() => reject(new Error(`no ${t}`)), 5000);
				waiting.push({ t, resolve: (m) => (clearTimeout(timer), resolve(m)) });
			}),
		close: () => ws.close(),
	};
}

test("a hidden country: told to nobody, as a host or a joiner, in the list neither", async () => {
	const host = await player(), guest = await player(), open = await player();
	host.send({ t: "hello", build: "hide", name: "Ann", hide_country: true });
	assert.equal((await host.next("welcome")).country, "");
	guest.send({ t: "hello", build: "hide", name: "Bo", hide_country: true });
	assert.equal((await guest.next("welcome")).country, "");
	open.send({ t: "hello", build: "hide", name: "Cy" });
	const shown = (await open.next("welcome")).country; // (Cloudflare's, whatever wrangler dev says)
	host.send({ t: "host", name: "Ann's", seats: 3, public: true, session: "77", port: 47000, candidates: [] });
	const { code } = await host.next("hosted");
	open.send({ t: "list", from: 0 });
	assert.equal((await open.next("games")).games.find((g) => g.code === code).country, "");
	guest.send({ t: "join", code, candidates: [] });
	assert.equal((await guest.next("joining")).country, "");
	assert.equal((await host.next("joiner")).country, "");
	open.send({ t: "join", code, candidates: [] });
	await open.next("joining");
	assert.equal((await host.next("joiner")).country, shown); // (another's still told)
	host.close(), guest.close(), open.close();
});

test("a public game listed (in progress too, while a cabinet is empty), joined by its code; a private one only by its code", async () => {
	const host = await player();
	host.send({ t: "hello", build: "b1", name: "Ann", version: "0.1.0" });
	const welcome = await host.next("welcome");
	assert.equal(welcome.turn, false);
	assert.equal(typeof welcome.country, "string"); // (Cloudflare's; "" here, run locally)
	host.send({ t: "host", name: "Ann's game", seats: 2, public: true, session: "abcdef", port: 47000, candidates: ["192.168.1.5:47000", "bad"] });
	const { code } = await host.next("hosted");
	assert.match(code, /^[A-HJ-NP-Z2-9]{6}$/);

	const secret = await player();
	secret.send({ t: "hello", build: "b1", name: "Cy" });
	await secret.next("welcome");
	secret.send({ t: "host", name: "Cy's", seats: 3, public: false, session: "123", port: 47001, candidates: [] });
	const secretCode = (await secret.next("hosted")).code;

	const guest = await player();
	guest.send({ t: "hello", build: "b1", name: "Bo" });
	await guest.next("welcome");
	guest.send({ t: "list" });
	const { games, total } = await guest.next("games");
	assert.equal(total, 1);
	for (const g of games) { // (Cloudflare's country and the estimate from where it puts them; whatever wrangler dev says)
		assert.equal(typeof g.country, "string"), delete g.country;
		assert.ok(Number.isInteger(g.ms) && g.ms >= -1), delete g.ms;
	}
	assert.deepEqual(games, [{ code, name: "Ann's game", seats: 2, taken: 1, watchers: 0, started: false, stage: 0, area: 0, difficulty: 0, session: "abcdef" }]); // (the session: a game found nearby too shown once)

	guest.send({ t: "join", code: code.toLowerCase(), port: 47100, candidates: ["10.0.0.7:47100"] });
	const joining = await guest.next("joining");
	assert.equal(joining.session, "abcdef");
	assert.ok(joining.candidates.includes("192.168.1.5:47000"));
	assert.ok(!joining.candidates.includes("bad"));
	assert.equal(typeof joining.country, "string"); // (the host's, as the lobby has it)
	const joiner = await host.next("joiner");
	assert.equal(joiner.name, "Bo");
	assert.ok(joiner.candidates.includes("10.0.0.7:47100"));
	assert.equal(typeof joiner.country, "string"); // (the joiner's)

	guest.send({ t: "join", code: secretCode, port: 47100, candidates: [] }); // (by its code: yes)
	assert.equal((await guest.next("joining")).seats, 3);

	const other = await player(); // another build sees nothing, joins nothing: told how many there are, and the version
	other.send({ t: "hello", build: "b2", name: "Di", version: "0.0.9" });
	await other.next("welcome");
	other.send({ t: "list" });
	const elsewhere = await other.next("games");
	assert.deepEqual(elsewhere.games, []);
	assert.equal(elsewhere.others, 1); // (Ann's; Cy's is private)
	other.send({ t: "join", code, port: 1, candidates: [] });
	assert.equal((await other.next("error")).why, "that game is on version 0.1.0 (this is 0.0.9)");
	other.send({ t: "join", code: secretCode, port: 1, candidates: [] }); // (a host from before versions were sent)
	assert.equal((await other.next("error")).why, "that game is on another version");
	other.send({ t: "join", code: "ZZZZZZ", port: 1, candidates: [] });
	assert.equal((await other.next("error")).why, "no game with that code");

	host.send({ t: "update", taken: 1, started: true, stage: 2, area: 3, difficulty: 4 }); // in progress (stage 2, the game's area 2; Hard), a cabinet empty: still listed, joinable
	guest.send({ t: "list" });
	assert.deepEqual(
		(await guest.next("games")).games.map(({ country, ms, ...g }) => g),
		[{ code, name: "Ann's game", seats: 2, taken: 1, watchers: 0, started: true, stage: 2, area: 3, difficulty: 4, session: "abcdef" }],
	);
	guest.send({ t: "join", code, port: 1, candidates: [] });
	assert.equal((await guest.next("joining")).session, "abcdef");
	assert.equal((await host.next("joiner")).watch, false);
	host.send({ t: "update", taken: 2, started: true, watchers: 1 }); // full: still listed (to watch), not joinable
	guest.send({ t: "list" });
	assert.deepEqual(
		(await guest.next("games")).games.map(({ code: c, taken, watchers }) => ({ c, taken, watchers })),
		[{ c: code, taken: 2, watchers: 1 }],
	);
	guest.send({ t: "join", code, port: 1, candidates: [] });
	assert.equal((await guest.next("error")).why, "that game is full");
	guest.send({ t: "join", code, port: 1, candidates: [], watch: true }); // a spectator: yes
	assert.equal((await guest.next("joining")).session, "abcdef");
	assert.equal((await host.next("joiner")).watch, true);

	// Its addresses again (a relay it had none of at first): the next joiner is given them; an update without them keeps them.
	host.send({ t: "update", taken: 1, started: true, port: 47000, candidates: ["10.0.0.5:47000", "198.51.100.9:50123", "nonsense"] });
	host.send({ t: "update", taken: 1, started: true });
	guest.send({ t: "join", code, port: 1, candidates: [] });
	const later = (await guest.next("joining")).candidates;
	assert.ok(later.includes("198.51.100.9:50123") && later.includes("10.0.0.5:47000") && !later.includes("nonsense"));
	await host.next("joiner");

	guest.send("ping");
	await guest.next("pong");
	guest.send({ t: "turn" });
	assert.equal((await guest.next("error")).why, "no relay here"); // (no key set up here)

	secret.close(); // a host gone: its game too
	await new Promise((r) => setTimeout(r, 300));
	guest.send({ t: "join", code: secretCode, port: 1, candidates: [] });
	assert.equal((await guest.next("error")).why, "no game with that code");
	for (const p of [host, guest, other]) p.close();
});

test("the list: waiting games first, then those in progress, the newest first in each; 50 a page, and the total", async () => {
	const hosts = [];
	const host = async (name, started) => {
		const h = await player();
		h.send({ t: "hello", build: "order", name });
		await h.next("welcome");
		h.send({ t: "host", name, seats: 2, public: true, session: name, port: 1, candidates: [] });
		await h.next("hosted");
		if (started) h.send({ t: "update", taken: 1, started: true });
		hosts.push(h);
		await new Promise((r) => setTimeout(r, 15)); // (a later game: newer)
	};
	await host("old-waiting", false);
	await host("old-playing", true);
	await host("new-waiting", false);
	await host("new-playing", true);

	const guest = await player();
	guest.send({ t: "hello", build: "order", name: "Ed" });
	await guest.next("welcome");
	guest.send({ t: "list" });
	const first = await guest.next("games");
	assert.deepEqual(first.games.map((g) => g.name), ["new-waiting", "old-waiting", "new-playing", "old-playing"]);
	assert.equal(first.total, 4);

	for (let i = 0; i < 48; ++i) await host(`more-${i}`, true); // 52 in all: two pages
	guest.send({ t: "list" });
	const page1 = await guest.next("games");
	assert.equal(page1.total, 52);
	assert.equal(page1.from, 0);
	assert.equal(page1.games.length, 50);
	guest.send({ t: "list", from: 50 });
	const page2 = await guest.next("games");
	assert.equal(page2.from, 50);
	assert.deepEqual(page2.games.map((g) => g.name), ["new-playing", "old-playing"]); // (the oldest in progress, last)
	for (const h of [...hosts, guest]) h.close();
});

test("a host back after its internet was gone: told who hosts its game now; its own entry replaced only with its key", async () => {
	const come = async (name, build = "whose") => {
		const p = await player();
		p.send({ t: "hello", build, name });
		await p.next("welcome");
		return p;
	};
	const ask = async (p, key, session = "gam3") => {
		p.send({ t: "whose", session, key });
		return (await p.next("whose")).rooms;
	};
	const ann = await come("Ann"); // (its connection dead from here, the lobby not told)
	ann.send({ t: "host", name: "Ann's room", seats: 3, public: true, session: "gam3", key: "annkey", port: 1, candidates: [] });
	const { code } = await ann.next("hosted");
	ann.send({ t: "update", taken: 3, started: true });

	const back = await come("Ann"); // Ann again, over a new connection: nobody else has it
	assert.deepEqual(await ask(back, "annkey"), []);
	assert.equal((await ask(back, "")).length, 1); // (no key: that entry isn't known for its own)

	const bo = await come("Bo"); // a player of it hosts it now; Ann's entry still there: another code
	bo.send({ t: "host", name: "Bo", seats: 3, public: false, session: "gam3", key: "bokey", takeover: code, port: 1, candidates: [] });
	const now = (await bo.next("hosted")).code;
	assert.notEqual(now, code);
	bo.send({ t: "update", taken: 2, started: true });
	await new Promise((r) => setTimeout(r, 100));
	const rooms = await ask(back, "annkey");
	assert.deepEqual(rooms.map((r) => [r.code, r.taken, r.seats]), [[now, 2, 3]]);
	assert.ok(rooms[0].ago >= 50 && rooms[0].ago < 5000);
	assert.ok(!JSON.stringify(rooms).includes("bokey")); // (a key is told to nobody)
	assert.deepEqual(await ask(await come("Cy", "other"), "annkey"), []); // (another build's: not these games)

	const thief = await come("Di"); // its code with another key, or none: refused
	thief.send({ t: "host", name: "Di", seats: 3, session: "gam3", key: "dikey", takeover: code, port: 1, candidates: [] });
	assert.notEqual((await thief.next("hosted")).code, code);

	back.send({ t: "host", name: "x", seats: 2, public: false, session: "gam3", key: "annkey", takeover: code, port: 1, candidates: [] });
	assert.equal((await back.next("hosted")).code, code);
	back.send({ t: "list" });
	const mine = (await back.next("games")).games.filter((g) => g.code === code);
	assert.equal(mine.length, 1); // (once, as it was)
	assert.equal(mine[0].name, "Ann's room");
	assert.equal(mine[0].seats, 3);
	ann.send({ t: "update", taken: 1, started: true });
	assert.equal((await ann.next("error")).why, "no game offered");
	for (const p of [ann, back, bo, thief]) p.close();
});

test("a game in progress whose host goes: a player of it takes it over under its code; others can't", async () => {
	const host = await player();
	host.send({ t: "hello", build: "takeover", name: "Ann" });
	await host.next("welcome");
	host.send({ t: "host", name: "Ann's room", seats: 3, public: true, session: "s3ss10n", port: 1, candidates: [] });
	const { code } = await host.next("hosted");
	host.send({ t: "update", taken: 2, started: true });
	await new Promise((r) => setTimeout(r, 100));
	host.close(); // (gone: the room remembered)
	await new Promise((r) => setTimeout(r, 300));

	const stranger = await player(); // (not of that room: a session of its own)
	stranger.send({ t: "hello", build: "takeover", name: "Cy" });
	await stranger.next("welcome");
	stranger.send({ t: "host", name: "Cy", seats: 2, session: "other", takeover: code, port: 1, candidates: [] });
	assert.notEqual((await stranger.next("hosted")).code, code);

	const bo = await player(); // a player of it, hosting it now
	bo.send({ t: "hello", build: "takeover", name: "Bo" });
	await bo.next("welcome");
	bo.send({ t: "host", name: "Bo", seats: 2, session: "s3ss10n", takeover: code, port: 1, candidates: [] });
	assert.equal((await bo.next("hosted")).code, code);
	bo.send({ t: "update", taken: 1, started: true });
	const guest = await player();
	guest.send({ t: "hello", build: "takeover", name: "Ed" });
	await guest.next("welcome");
	guest.send({ t: "list" });
	const g = (await guest.next("games")).games.find((x) => x.code === code);
	assert.ok(g);
	assert.equal(g.name, "Ann's room"); // (the room's name and seats, as it was)
	assert.equal(g.seats, 3);
	guest.send({ t: "join", code, port: 1, candidates: [] });
	assert.equal((await guest.next("joining")).session, "s3ss10n");
	for (const p of [stranger, bo, guest]) p.close();
});

test("a waiting room whose host's connection closed: listed again under its code; never another room's", async () => {
	const ann = await player();
	ann.send({ t: "hello", build: "waits", name: "Ann" });
	await ann.next("welcome");
	ann.send({ t: "host", name: "Ann", seats: 3, public: true, session: "w41t", key: "annkey", port: 1, candidates: [] });
	const { code } = await ann.next("hosted");

	const bo = await player(); // (the code in use: a new one)
	bo.send({ t: "hello", build: "waits", name: "Bo" });
	await bo.next("welcome");
	bo.send({ t: "host", name: "Bo", seats: 2, session: "b0", key: "bokey", takeover: code, port: 1, candidates: [] });
	assert.notEqual((await bo.next("hosted")).code, code);
	bo.close();

	ann.close();
	await new Promise((r) => setTimeout(r, 300));
	const again = await player();
	again.send({ t: "hello", build: "waits", name: "Ann" });
	await again.next("welcome");
	again.send({ t: "host", name: "Ann", seats: 3, public: true, session: "w41t", key: "annkey", takeover: code, port: 1, candidates: [] });
	assert.equal((await again.next("hosted")).code, code);
	const guest = await player();
	guest.send({ t: "hello", build: "waits", name: "Ed" });
	await guest.next("welcome");
	guest.send({ t: "join", code, port: 1, candidates: [] });
	assert.equal((await guest.next("joining")).session, "w41t");
	for (const p of [again, guest]) p.close();
});

test("a host not heard from: its game hidden, a join told so; its next word shows it again; a ping is enough to stay", async () => {
	const come = async (name, build = "gone") => {
		const p = await player();
		p.send({ t: "hello", build, name });
		await p.next("welcome");
		return p;
	};
	const host = async (p, session, more = {}) => {
		p.send({ t: "host", name: session, seats: 3, public: true, session, key: session + "key", port: 1, candidates: [], ...more });
		return (await p.next("hosted")).code;
	};
	const ed = await come("Ed");
	const listed = async () => {
		ed.send({ t: "list" });
		return (await ed.next("games")).games.map((g) => g.name).sort();
	};
	const silent = await come("Ann"), pinging = await come("Bo"), telling = await come("Cy"), playing = await come("Di");
	const silentCode = await host(silent, "silent"), pingingCode = await host(pinging, "pinging");
	await host(telling, "telling");
	const playingCode = await host(playing, "playing");
	playing.send({ t: "update", taken: 2, started: true });
	assert.deepEqual(await listed(), ["pinging", "playing", "silent", "telling"]);

	// (long enough for the lobby to sleep between two looks, 10 s with nothing but pings: the pings' time is kept)
	for (let t = 0; t < 7; ++t) {
		await sleep(2000);
		pinging.send("ping");
	}
	assert.deepEqual(await listed(), ["pinging"]);
	telling.send({ t: "update", taken: 2, started: false }); // (any word, not a ping alone)
	await sleep(200);
	assert.deepEqual(await listed(), ["pinging", "telling"]);

	ed.send({ t: "join", code: silentCode, port: 1, candidates: [] });
	assert.match((await ed.next("error")).why, /host has gone/);
	ed.send({ t: "join", code: pingingCode, port: 1, candidates: [] });
	assert.equal((await ed.next("joining")).session, "pinging");

	silent.send("ping"); // (its internet back: as it was)
	await silent.next("pong");
	assert.deepEqual(await listed(), ["pinging", "silent", "telling"]);
	ed.send({ t: "join", code: silentCode, port: 1, candidates: [] });
	assert.equal((await ed.next("joining")).session, "silent");
	assert.equal((await silent.next("joiner")).name, "Ed");

	// The game in progress of a host gone: a player of it hosts it under its code; nobody else.
	const thief = await come("Fy");
	assert.notEqual(await host(thief, "other", { takeover: playingCode }), playingCode);
	const gus = await come("Gus");
	assert.equal(await host(gus, "playing", { key: "guskey", name: "Gus", takeover: playingCode }), playingCode);
	ed.send({ t: "join", code: playingCode, port: 1, candidates: [] });
	assert.equal((await ed.next("joining")).name, "playing"); // (the room's name, as it was)
	assert.equal((await gus.next("joiner")).name, "Ed");
	for (const p of [ed, silent, pinging, telling, playing, thief, gus]) p.close();
});

// Reports sent by the game itself (src/index.js): numbers as JSON, problem bundles only locked, the owner's list behind a
// key, and each address's day limited.
const BASE = `http://127.0.0.1:${PORT}`;
const ADMIN = { Authorization: "Bearer test-admin" };

test("reports: a game's numbers kept, read back with the owner's key only", async () => {
	const numbers = { version: "test", seats: 2, rollback: true, round_trips: [0, 140] };
	let r = await fetch(`${BASE}/v1/stats?version=test`, { method: "POST", body: JSON.stringify(numbers) });
	assert.equal(r.status, 200);
	r = await fetch(`${BASE}/v1/stats?version=test`, { method: "POST", body: "not json" });
	assert.equal(r.status, 400);
	r = await fetch(`${BASE}/v1/stats?version=test`, { method: "POST", body: "[1,2]" });
	assert.equal(r.status, 400);
	r = await fetch(`${BASE}/v1/stats?version=test`, { method: "POST", body: "x".repeat(9000) });
	assert.equal(r.status, 413);
	assert.equal((await fetch(`${BASE}/v1/admin/stats`)).status, 404); // (no key: as if nothing were there)
	assert.equal((await fetch(`${BASE}/v1/admin/stats`, { headers: { Authorization: "Bearer wrong" } })).status, 404);
	const rows = await (await fetch(`${BASE}/v1/admin/stats`, { headers: ADMIN })).json();
	const mine = rows.find((x) => x.version === "test");
	assert.ok(mine);
	assert.deepEqual(JSON.parse(mine.json), numbers);
	assert.equal(typeof mine.country, "string");
	assert.ok(!("who" in mine)); // (no address kept with it)
});

test("reports: a problem bundle kept only locked, and fetched back whole", async () => {
	const locked = new Uint8Array(200);
	locked.set(new TextEncoder().encode("SPKLOCK1"));
	for (let i = 8; i < locked.length; i++) locked[i] = i & 0xff;
	let r = await fetch(`${BASE}/v1/problem?version=test`, { method: "POST", body: locked });
	assert.equal(r.status, 200);
	const plain = new Uint8Array(200).fill(65); // (not locked: refused)
	r = await fetch(`${BASE}/v1/problem?version=test`, { method: "POST", body: plain });
	assert.equal(r.status, 400);
	const list = await (await fetch(`${BASE}/v1/admin/problems`, { headers: ADMIN })).json();
	assert.ok(list.length >= 1);
	const got = new Uint8Array(await (await fetch(`${BASE}/v1/admin/file/${encodeURIComponent(list.at(-1).key)}`, { headers: ADMIN })).arrayBuffer());
	assert.deepEqual(got, locked);
	assert.equal((await fetch(`${BASE}/v1/admin/file/${encodeURIComponent(list.at(-1).key)}`)).status, 404);
});

test("reports: one address's day limited", async () => {
	const statuses = [];
	for (let i = 0; i < 14; i++) {
		const locked = new Uint8Array(100);
		locked.set(new TextEncoder().encode("SPKLOCK1"));
		statuses.push((await fetch(`${BASE}/v1/problem?version=test`, { method: "POST", body: locked })).status);
	}
	assert.ok(statuses.includes(429)); // (12 a day: the earlier test's one, then these)
	assert.equal(statuses.filter((s) => s === 200).length, 11);
});

test("reports: a game's inputs kept only locked, listed apart from the bundles", async () => {
	const locked = new Uint8Array(300);
	locked.set(new TextEncoder().encode("SPKLOCK1"));
	for (let i = 8; i < locked.length; i++) locked[i] = (i * 7) & 0xff;
	assert.equal((await fetch(`${BASE}/v1/inputs?version=test`, { method: "POST", body: locked })).status, 200);
	assert.equal((await fetch(`${BASE}/v1/inputs?version=test`, { method: "POST", body: new Uint8Array(300) })).status, 400);
	const inputs = await (await fetch(`${BASE}/v1/admin/inputs`, { headers: ADMIN })).json();
	assert.equal(inputs.length, 1);
	assert.ok(inputs[0].key.startsWith("inputs/"));
	const problems = await (await fetch(`${BASE}/v1/admin/problems`, { headers: ADMIN })).json();
	assert.ok(problems.every((p) => p.key.startsWith("problems/")));
	const got = new Uint8Array(await (await fetch(`${BASE}/v1/admin/file/${encodeURIComponent(inputs[0].key)}`, { headers: ADMIN })).arrayBuffer());
	assert.deepEqual(got, locked);
	assert.equal((await fetch(`${BASE}/v1/admin/file/${encodeURIComponent("other/x")}`, { headers: ADMIN })).status, 404);
});

test("reports: a 2.5 MB file fetched back whole", async () => {
	const big = new Uint8Array(2_500_000);
	big.set(new TextEncoder().encode("SPKLOCK1"));
	for (let i = 8; i < big.length; i++) big[i] = (i * 13 + (i >> 9)) & 0xff;
	assert.equal((await fetch(`${BASE}/v1/inputs?version=big`, { method: "POST", body: big })).status, 200);
	const inputs = await (await fetch(`${BASE}/v1/admin/inputs`, { headers: ADMIN })).json();
	const mine = inputs.find((x) => x.version === "big");
	assert.equal(mine.size, big.length);
	const got = new Uint8Array(await (await fetch(`${BASE}/v1/admin/file/${encodeURIComponent(mine.key)}`, { headers: ADMIN })).arrayBuffer());
	assert.equal(got.length, big.length);
	assert.deepEqual(got, big);
});

test("reports: never past the cap: the oldest files let go (REPORTS_KEPT, 6 MB here; 8 GB live)", async () => {
	const before = [...(await (await fetch(`${BASE}/v1/admin/problems`, { headers: ADMIN })).json()),
		...(await (await fetch(`${BASE}/v1/admin/inputs`, { headers: ADMIN })).json())].sort((a, b) => a.id - b.id);
	const big = new Uint8Array(4_000_000);
	big.set(new TextEncoder().encode("SPKLOCK1"));
	assert.equal((await fetch(`${BASE}/v1/inputs?version=cap`, { method: "POST", body: big })).status, 200);
	const after = [...(await (await fetch(`${BASE}/v1/admin/problems`, { headers: ADMIN })).json()),
		...(await (await fetch(`${BASE}/v1/admin/inputs`, { headers: ADMIN })).json())];
	const total = after.reduce((t, f) => t + f.size, 0);
	assert.ok(total <= 6_000_000, `kept ${total} bytes`);
	assert.ok(after.some((f) => f.version === "cap")); // (the new one kept)
	assert.ok(!after.some((f) => f.id === before[0].id)); // (the oldest gone)
	assert.equal((await fetch(`${BASE}/v1/admin/file/${encodeURIComponent(before[0].key)}`, { headers: ADMIN })).status, 404); // (from the bucket too)
});

test("reports: R2's operations held under a monthly cap (REPORTS_A_MONTH, 40 here; 500,000 live)", async () => {
	const small = new Uint8Array(100);
	small.set(new TextEncoder().encode("SPKLOCK1"));
	let full = 0;
	for (let i = 0; i < 26 && !full; i++) {
		const r = await fetch(`${BASE}/v1/inputs?version=month`, { method: "POST", body: small });
		if (r.status === 503) full = (await r.text()).includes("full for this month") ? 1 : -1;
	}
	assert.equal(full, 1);
	const usage = await (await fetch(`${BASE}/v1/admin/usage`, { headers: ADMIN })).json();
	assert.ok(usage.r2a[0] <= 40, `class A ${usage.r2a[0]}`);
	assert.equal(usage.r2a[1], 40);
	assert.ok(usage.r2b[0] >= 1); // (the downloads above, counted)
	assert.match(usage.month, /^\d{4}-\d{2}$/);
});

test("direct connect's rooms: a list of their own, joined by code only from direct connect", async () => {
	const host = await player();
	host.send({ t: "hello", build: "d1", name: "Dee", version: "0.1.0", kind: "direct" });
	await host.next("welcome");
	host.send({ t: "host", name: "Dee's", seats: 2, public: true, session: "d00d", port: 47400, candidates: ["10.0.0.2:47400"] });
	const { code } = await host.next("hosted");

	const plain = await player(); // (network play, the same build string: never sees it)
	plain.send({ t: "hello", build: "d1", name: "Pat", version: "0.1.0" });
	await plain.next("welcome");
	plain.send({ t: "list" });
	const seen = await plain.next("games");
	assert.ok(!seen.games.some((g) => g.code === code));
	plain.send({ t: "join", code, port: 1, candidates: [] });
	assert.match((await plain.next("error")).why, /Arcade link room/);

	const friend = await player();
	friend.send({ t: "hello", build: "d1", name: "Fay", version: "0.1.0", kind: "direct" });
	await friend.next("welcome");
	friend.send({ t: "list" });
	assert.ok((await friend.next("games")).games.some((g) => g.code === code));
	friend.send({ t: "join", code, port: 47401, candidates: ["10.0.0.3:47401"] });
	const joining = await friend.next("joining");
	assert.deepEqual(joining.candidates.slice(0, 1), ["10.0.0.2:47400"]);
	const joiner = await host.next("joiner");
	assert.equal(joiner.name, "Fay");
	for (const p of [host, plain, friend]) p.close();
});

test("a rude name: PLAYER to the others from a game that can tell its player so, left alone from an older one", async () => {
	for (const names of [true, undefined]) {
		const build = names ? "names" : "older";
		const host = await player(), guest = await player();
		host.send({ t: "hello", build, name: "Sega", names });
		assert.equal((await host.next("welcome")).name_ok, names ? false : undefined);
		host.send({ t: "host", name: "Sega", seats: 2, public: true, session: "abc", port: 47000, candidates: [] });
		const { code } = await host.next("hosted");
		guest.send({ t: "hello", build, name: "Fuck", names });
		await guest.next("welcome");
		guest.send({ t: "list" });
		assert.equal((await guest.next("games")).games[0].name, names ? "PLAYER" : "Sega");
		guest.send({ t: "join", code, port: 47100, candidates: [] });
		assert.equal((await host.next("joiner")).name, names ? "PLAYER" : "Fuck");
		guest.send({ t: "hello", build, name: "Bo", names }); // (another name chosen: fine again)
		assert.equal((await guest.next("welcome")).name_ok, undefined);
		host.close(), guest.close();
	}
});
