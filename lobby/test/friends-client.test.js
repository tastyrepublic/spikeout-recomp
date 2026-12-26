// The game's friends client (src/net/friends.cpp, in tools/friendstool.cpp) against this lobby: `npm test`, once friendstool is
// built (build/ of this checkout, or FRIENDSTOOL=its path); skipped without it.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { lobby, newKey, sleep } from "./lib/friends-dev.js";
import { fakeDiscord } from "./lib/fake-discord.js";

const TOOL = process.env.FRIENDSTOOL || ["friendstool.exe", "friendstool"].map((n) => fileURLToPath(new URL(`../../build/${n}`, import.meta.url))).find(existsSync);
const skip = !TOOL && "friendstool isn't built";
const PORT = 8798, FULL = 8799, DISCORD = 8800;
const folder = mkdtempSync(join(tmpdir(), "spikeout-friends-client-"));
let it, small, discord;
const running = new Set();
before(async () => { if (!skip) [discord, it, small] = await Promise.all([fakeDiscord(DISCORD, "4242"), lobby(PORT, 9344, { FRIENDS_CREATES: "1000", DISCORD_APP: "4242", DISCORD_URL: `http://127.0.0.1:${DISCORD}` }), lobby(FULL, 9345, { FRIENDS_CREATES: "1000", FRIENDS_CAP_SCALE: "0.0002" })]); });
after(() => { for (const p of running) p.kill(); it?.stop(), small?.stop(), discord?.stop(); });

let files = 0;
const newFile = () => join(folder, `account-${++files}.dat`);
// A program with the client in it. view(is): its next view for which `is` holds (the last one counts).
function game(file = newFile(), port = PORT, scale = 0.02) {
	const p = spawn(TOOL, [file, "--url", `ws://127.0.0.1:${port}/v1/lobby`, "--wait-scale", String(scale)], { stdio: ["pipe", "pipe", "inherit"], env: { ...process.env, SPIKEOUT_TEST_DISCORD: `http://127.0.0.1:${DISCORD}` } });
	running.add(p);
	const seen = { answer: [], notice: [] }, waiting = new Set();
	let view = null, rest = "", said = "";
	p.stdout.on("data", (c) => {
		said += c, rest += c;
		const lines = rest.split("\n");
		rest = lines.pop();
		for (const l of lines) {
			const m = JSON.parse(l);
			if (m.view) view = m.view;
			else if (m.answer) seen.answer.push(m.answer);
			else seen.notice.push(m.notice);
		}
		for (const w of [...waiting]) w();
	});
	const until = (what, look, ms = 8000) => new Promise((resolve, reject) => {
		const timer = setTimeout(() => (waiting.delete(w), reject(new Error(`no ${what}; the view: ${JSON.stringify(view).slice(0, 700)}, answers ${JSON.stringify(seen.answer)}`))), ms);
		const w = () => { const r = look(); if (r) clearTimeout(timer), waiting.delete(w), resolve(r); };
		waiting.add(w), w();
	});
	const g = {
		file, said: () => said, notices: seen.notice,
		type: (line) => p.stdin.write(line + "\n"),
		view: (is, ms) => until("such view " + is, () => view && is(view) && view, ms),
		do: async (line) => {
			const to = line.split(" ")[0];
			g.type(line);
			return until("answer to " + line, () => { const i = seen.answer.findIndex((a) => a.to === to); return i >= 0 && seen.answer.splice(i, 1)[0]; });
		},
		answer: (to, is) => until("answer to " + to, () => { const i = seen.answer.findIndex((a) => a.to === to && is(a)); return i >= 0 && seen.answer.splice(i, 1)[0]; }),
		quit: async () => { const end = new Promise((r) => p.once("exit", r)); g.type("quit"); const code = await end; running.delete(p); return code; },
		kill: async () => { const end = new Promise((r) => p.once("exit", r)); p.kill("SIGKILL"), await end, running.delete(p); },
	};
	return g;
}
const online = (v) => v.state === "online";
async function person(name, port) {
	const g = game(undefined, port);
	assert.equal((await g.do(`create ${name} 3`)).why, "");
	const v = await g.view(online);
	return Object.assign(g, { me: v.me });
}
async function friends(a, b) {
	assert.equal((await a.do(`ask ${b.me.code}`)).why, "");
	await b.view((v) => v.requests.length);
	assert.equal((await b.do(`accept ${a.me.id}`)).why, "");
	await a.view((v) => v.friends.some((f) => f.id === b.me.id));
}

test("no account: never connected; made, kept in its file, there again at the next start", { skip }, async () => {
	const g = game();
	assert.equal((await g.view(() => true)).state, "no_account");
	await sleep(500);
	assert.equal((await it.admin("")).connections, 0);
	assert.equal((await g.do("ask ABCDEFGH")).why, "connection");
	assert.equal((await g.do("create SEGA 1")).why, "name");
	assert.ok(!existsSync(g.file), "no key kept for an account that wasn't made");
	assert.equal((await g.do("create ANN 7")).why, "");
	const v = await g.view(online);
	assert.deepEqual([v.me.name, v.me.pic, v.known], ["ANN", 7, true]);
	const key = readFileSync(g.file, "utf8").split(" ")[1].trim();
	assert.match(key, /^[0-9a-f]{64}$/), assert.ok(!g.said().includes(key));
	const from = Date.now();
	assert.equal(await g.quit(), 0);
	assert.ok(Date.now() - from < 1500, `closed after ${Date.now() - from} ms`);
	const again = game(g.file);
	assert.deepEqual((await again.view(online)).me, v.me);
	await again.quit();
});

test("two players: found by code, friends, each seen to come, play and go", { skip }, async () => {
	const a = await person("ANN"), b = await person("BO");
	assert.equal((await a.do("find ZZZZZZZZ")).why, "code");
	const found = await a.do(`find ${b.me.code.toLowerCase()}`);
	assert.deepEqual([found.why, found.name, found.pic], ["", "BO", 3]);
	await friends(a, b);
	assert.deepEqual(a.notices.map((n) => [n.kind, n.name]), [["new_friend", "BO"]]);
	assert.deepEqual(b.notices.map((n) => [n.kind, n.name]), [["request", "ANN"]]);
	const bo = (is) => a.view((v) => is(v.friends[0]));
	b.type("doing room 4");
	await bo((f) => f.online && f.kind === "room" && f.stage === 4);
	assert.equal((await a.do(`nick ${b.me.id} MATE`)).why, "");
	await bo((f) => f.nick === "MATE");
	await b.quit();
	await bo((f) => !f.online && f.ago >= 0 && f.kind === "" && f.nick === "MATE");
	const c = game(b.file);
	await c.view(online), await bo((f) => f.online);
	await c.kill(); // (a crash: its connection goes with it)
	await bo((f) => !f.online);
	await a.quit();
});

test("a friend's room joined and watched; an invite sent, taken back, declined, accepted; over with the connection", { skip }, async () => {
	const a = await person("ANN"), b = await person("BO");
	await friends(a, b);
	const bo = (is) => a.view((v) => is(v.friends[0])), ann = (is) => b.view((v) => is(v.friends[0]));
	assert.equal((await a.do(`invite ${b.me.id}`)).why, "room");
	a.type("doing room 0 K7P4QX 1 4 0"), await ann((f) => f.join && f.taken === 1 && f.seats === 4 && !f.started);
	const room = (r) => [r.why, r.code, r.kind, r.watch];
	assert.deepEqual(room(await b.do(`join ${a.me.id}`)), ["", "K7P4QX", "room", false]);
	a.type("doing room 2 K7P4QX 1 4 1"), await ann((f) => f.watch && f.started && f.stage === 2);
	b.type(`watch ${a.me.id}`), await b.answer("join", (r) => r.watch && r.code === "K7P4QX");
	assert.equal((await a.do(`invite ${b.me.id}`)).why, ""), await bo((f) => f.invited), await b.view((v) => v.invites.length === 1);
	assert.deepEqual(b.notices.at(-1), { kind: "invite", id: a.me.id, name: "ANN" });
	assert.equal((await a.do(`uninvite ${b.me.id}`)).why, ""), await bo((f) => !f.invited), await b.view((v) => !v.invites.length);
	await a.do(`invite ${b.me.id}`), await b.view((v) => v.invites.length);
	b.type(`no ${a.me.id}`), await b.view((v) => !v.invites.length), await sleep(300), await bo((f) => f.invited); // (not told)
	await a.do(`uninvite ${b.me.id}`), await a.do(`invite ${b.me.id}`), await b.view((v) => v.invites.length);
	b.type(`yes ${a.me.id}`), await b.view((v) => !v.invites.length), await bo((f) => !f.invited);
	assert.match(b.said(), /"to":"answer"[^\n]*"code":"K7P4QX"/);
	await a.do(`invite ${b.me.id}`), await b.view((v) => v.invites.length), await a.kill(), await b.view((v) => !v.invites.length);
	await b.quit();
});

test("a second device by the recovery code; logged out from elsewhere; removed; deleted", { skip }, async () => {
	const a = await person("ANN"), { code } = await a.do("recovery"), b = game();
	assert.match(code, /^[A-Z2-9]{16}$/);
	assert.equal((await b.do("enter ZZZZZZZZZZZZZZZZ")).why, "code");
	assert.equal((await b.do(`enter ${code}`)).why, "");
	await b.view((v) => online(v) && v.me.id === a.me.id), await a.view((v) => v.me.devices === 2);
	assert.equal((await a.do("others")).why, "");
	await b.view((v) => v.state === "no_account" && v.logged_out === "others" && !v.friends.length);
	assert.ok(!existsSync(b.file) && existsSync(b.file + ".old"));
	assert.equal((await b.do(`enter ${code}`)).why, ""), await b.view((v) => online(v) && v.logged_out === "");
	assert.equal((await b.do("forget")).why, ""), await b.view((v) => v.state === "no_account");
	assert.ok(!existsSync(b.file));
	assert.equal((await b.do(`enter ${code}`)).why, ""), await b.view(online), await b.quit();
	assert.equal((await a.do("delete")).why, ""), await a.view((v) => v.state === "no_account");
	const c = game(b.file); // (its account deleted while it was off)
	await c.view((v) => v.state === "no_account" && v.logged_out === "key");
	await c.quit(), await a.quit();
});

// As a player's browser: the page the game shows, as whom, to the end.
async function browser(g, who) {
	const { page } = await g.view((v) => v.discord === "browser");
	discord.who = who;
	const r = await fetch(page);
	assert.equal(r.status, 200), assert.match(await r.text(), who ? /<h1[^>]*>Done/ : /<h1[^>]*>Not logged in/);
	return page;
}
const login = (g, who) => Promise.all([g.do("discord"), browser(g, who)]).then(([a]) => a.why);

test("Discord: linked, a second device in by it, unlinked; stopped, said no, another's", { skip }, async () => {
	const a = await person("ANN"), who = "900000000000000001";
	assert.equal(await login(a, who), "");
	await a.view((v) => v.me.discord && v.discord === "" && v.page === "");
	const b = game();
	assert.equal(await login(b, who), "");
	await b.view((v) => online(v) && v.me.id === a.me.id && v.me.discord && v.discord === ""), await a.view((v) => v.me.devices === 2);
	assert.match(readFileSync(b.file, "utf8"), /^spikeout-account-1 [0-9a-f]{64} \n$/);
	await b.quit();
	const again = game(b.file);
	assert.equal((await again.view(online)).me.id, a.me.id), await again.quit();
	const c = await person("CY");
	assert.equal(await login(c, who), "taken"), assert.equal(await login(c, ""), "cancelled");
	c.type("discord"), await c.view((v) => v.discord === "browser");
	c.type("nodiscord"), await c.view((v) => v.discord === "" && v.page === "" && online(v));
	assert.equal(await login(c, "900000000000000002"), ""), await c.view((v) => v.me.discord);
	assert.equal((await a.do("unlink")).why, ""), await a.view((v) => !v.me.discord);
	await Promise.all([a.quit(), c.quit()]);
});

test("Discord that is nobody's: an account made with it; stopped, tried again", { skip }, async () => {
	const g = game(), who = "900000000000000003";
	assert.equal(await login(g, ""), "cancelled"), assert.ok(!existsSync(g.file));
	g.type("discord"), await g.view((v) => v.discord === "browser");
	g.type("nodiscord"), await g.view((v) => v.discord === "" && v.state === "no_account");
	assert.equal(await login(g, who), "none"), assert.ok(!existsSync(g.file));
	await g.view((v) => v.discord === "nobody");
	assert.equal(await login(g, who), "none"); // ("Try another Discord")
	g.type("createwith SEGA 2"), await g.view((v) => v.discord === "nobody" && v.state === "no_account");
	await sleep(300), g.type("createwith DON 2");
	const { me } = await g.view(online);
	assert.deepEqual([me.name, me.discord], ["DON", true]);
	const h = game();
	assert.equal(await login(h, who), ""), await h.view((v) => online(v) && v.me.id === me.id);
	await Promise.all([g.quit(), h.quit()]);
});

test("an answer lost: the account is found by the key kept before it was asked for", { skip }, async () => {
	const a = await person("ANN"), key = readFileSync(a.file, "utf8").split(" ")[1].trim();
	await a.quit();
	const kept = newFile();
	writeFileSync(kept, `spikeout-account-1 ${key} create\n`);
	const b = game(kept);
	assert.equal((await b.view(online)).me.id, a.me.id);
	assert.ok(!readFileSync(kept, "utf8").includes("create")), await b.quit();
	const never = newFile();
	writeFileSync(never, `spikeout-account-1 ${newKey()} create\n`);
	const c = game(never);
	await c.view((v) => v.state === "no_account" && v.logged_out === ""); // (nothing was made: nothing to say)
	assert.ok(!existsSync(never)), await c.quit();
});

test("no connection: said, tried again; made with the same key once there is one", { skip }, async () => {
	const g = game(undefined, 9);
	const from = Date.now();
	assert.equal((await g.do("create ANN 1")).why, "connection");
	const key = readFileSync(g.file, "utf8").split(" ")[1];
	assert.ok(Date.now() - from < 6000), await g.quit();
	const h = game(g.file, 9); // (it may have been made: looked for)
	await h.view((v) => v.state === "waiting"), await h.quit();
	const i = game(g.file); // (it wasn't)
	await i.view((v) => v.state === "no_account");
	assert.equal((await i.do("create ANN 1")).why, ""), await i.view(online);
	assert.notEqual(readFileSync(g.file, "utf8").split(" ")[1], key), await i.quit();
});

test("logged out here and back in, its key kept; another account meanwhile; shown offline while out", { skip }, async () => {
	const a = await person("ANN"), b = await person("BO");
	await friends(a, b);
	assert.equal((await a.do("leave")).why, "");
	let v = await a.view((v) => v.state === "no_account");
	assert.deepEqual([v.saved.map((s) => [s.id, s.name, s.pic]), v.friends.length, v.logged_out], [[[a.me.id, "ANN", 3]], 0, ""]);
	assert.ok(!existsSync(a.file));
	await b.view((v) => !v.friends[0].online);
	assert.equal((await a.do("create ZED 5")).why, ""); // (at once: the old connection's end is not taken for its answer)
	const zed = (await a.view((v) => online(v) && v.me.name === "ZED")).me;
	assert.equal((await a.do("back " + a.me.id)).why, "have");
	assert.equal((await a.do("leave")).why, ""), await a.quit();
	const c = game(a.file); // (still there at the next start)
	v = await c.view((v) => v.state === "no_account");
	assert.deepEqual(v.saved.map((s) => s.name), ["ZED", "ANN"]);
	assert.equal((await c.do("back " + a.me.id)).why, "");
	v = await c.view((v) => online(v) && v.me.name === "ANN");
	assert.deepEqual([v.friends.length, v.saved.map((s) => s.id)], [1, [zed.id]]);
	await b.view((v) => v.friends[0].online);
	const code = (await c.do("recovery")).code;
	await c.do("leave"), assert.equal((await c.do("enter " + code)).why, ""); // (in again by the code: not listed twice)
	await c.view((v) => online(v) && v.saved.length === 1 && v.saved[0].id === zed.id);
	await c.quit(), await b.quit();
});

test("the day's limit: rests, and so does one that starts then; turned off by the owner, and on again", { skip }, async () => {
	const a = await person("ANN", FULL);
	const others = [];
	for (let i = 0; i < 12; i++) others.push(game(a.file, FULL));
	await a.view((v) => v.state === "resting" && v.known && v.me.name === "ANN", 15000); // (its list kept)
	const late = game(a.file, FULL);
	await late.view((v) => v.state === "resting");
	assert.equal((await game(undefined, FULL).do("create BO 1")).why, "rest");
	await Promise.all([a, late, ...others].map((g) => g.quit()));

	const b = await person("BO");
	await it.admin("?off=1", "POST"), await b.view((v) => v.state === "turned_off"), await b.quit();
	const c = game(b.file);
	await c.view((v) => v.state === "turned_off");
	await it.admin("?off=0", "POST"), await c.quit();
	const d = game(b.file);
	await d.view(online), await d.quit();
});

test("the lobby stopped and started: connected again by itself, what is played told again", { skip }, async () => {
	const a = await person("ANN"), b = await person("BO");
	await friends(a, b);
	b.type("doing alone 3"), await a.view((v) => v.friends[0].stage === 3);
	it.stop(), await it.gone();
	await a.view((v) => v.state === "waiting" && v.friends.length === 1, 15000);
	assert.equal((await a.do("remove " + b.me.id)).why, "connection");
	await sleep(1500);
	it = await lobby(PORT, 9344, { FRIENDS_CREATES: "1000" }, it.persist);
	await b.view(online, 20000);
	await a.view((v) => online(v) && v.friends[0].online && v.friends[0].kind === "alone" && v.friends[0].stage === 3, 20000);
	await a.quit(), await b.quit();
});
