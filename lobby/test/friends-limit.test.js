// The friends' daily limit (src/friends.js, CAP), and what a start of the game costs: `npm test`.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { lobby, sleep, deaf } from "./lib/friends-dev.js";

const PEOPLE = 60, FRIENDS = 20, STARTS = 300;
let big, small, player;
before(async () => ([big, small] = await Promise.all([lobby(8795, 9342, { FRIENDS_CREATES: "1000" }), lobby(8797, 9343, { FRIENDS_CREATES: "1000", FRIENDS_CAP_SCALE: "0.0005" })])));
after(() => (big.stop(), small.stop()));

test("a start costs little: many players with 20 friends each, coming and going", async (t) => {
	const people = [];
	for (let i = 0; i < PEOPLE; i++) {
		const d = await big.device(), s = await d.do({ t: "create", key: d.key, name: "P" + i });
		people.push(Object.assign(d, { me: s.me }));
	}
	for (let i = 0; i < PEOPLE; i++) for (let j = 1; j <= FRIENDS / 2; j++) {
		const a = people[i], b = people[(i + j) % PEOPLE];
		await a.do({ t: "ask", code: b.me.code });
		assert.equal((await b.do({ t: "accept", id: a.me.id })).t, "ok");
	}
	player = people[0].key;
	for (const p of people) await p.close();
	await sleep(500);
	const before = (await big.admin("")).use;
	for (let i = 0; i < STARTS; i += 10) await Promise.all([...Array(10).keys()].map(async (k) => {
		const p = people[(i + k * 6) % PEOPLE], d = await big.device(p.key), s = await d.do({ t: "login", key: p.key });
		assert.equal(s.friends.length, FRIENDS);
		for (const stage of [1, 2, 3, 4]) await d.do({ t: "doing", kind: "alone", stage });
		await d.close();
	}));
	await sleep(500);
	const now = (await big.admin("")).use, each = Object.fromEntries(Object.keys(now).map((k) => [k, Math.round(((now[k] - before[k]) / STARTS) * 100) / 100]));
	t.diagnostic(`a start with ${FRIENDS} friends, 4 stages played: ${JSON.stringify(each)}`);
	assert.ok(each.requests < 1.5 && each.writes < 8 && each.reads < 300, JSON.stringify(each));
});

test("the day's limit: everyone told until when, nobody let in, the rooms go on", async () => {
	const a = await small.device();
	assert.equal((await a.do({ t: "create", key: a.key, name: "ANN" })).t, "state");
	let i = 0;
	for (; i < 100; i++) try { await small.device(); } catch { break; }
	assert.ok(i > 5 && i < 40, String(i));
	const { until } = await a.next("rest");
	assert.equal(until % 86400e3, 0), assert.ok(until > Date.now() && until - Date.now() <= 86400e3);
	await a.over();
	const f = await small.admin("");
	assert.equal(f.full, true), assert.equal(f.connections - f.online >= 0, true);
	const room = new WebSocket(`ws://127.0.0.1:${small.port}/v1/lobby`);
	const answer = new Promise((ok) => room.addEventListener("message", (e) => ok(JSON.parse(e.data))));
	await new Promise((ok) => room.addEventListener("open", ok));
	room.send(JSON.stringify({ t: "hello", build: "b", name: "Ann" }));
	const w = await answer;
	assert.equal(w.t, "welcome"), assert.equal(w.name_ok, undefined), room.close();
});

test("asleep and awake again: still knows who is connected, and what they play", async (t) => {
	const a = await big.device(), b = await big.device();
	const [x, y] = [await a.do({ t: "create", key: a.key, name: "ANN" }), await b.do({ t: "create", key: b.key, name: "BO" })];
	await a.do({ t: "ask", code: y.me.code }), await b.do({ t: "accept", id: x.me.id });
	await a.do({ t: "doing", kind: "room", stage: 4 });
	await b.next("friend", (m) => m.stage === 4);
	const { woke } = await big.admin("");
	await sleep(15000);
	b.send("ping"); // (answered without waking it)
	const from = Date.now();
	await a.do({ t: "set", pic: 5 });
	assert.ok(Date.now() - from < 1000, `answered after ${Date.now() - from} ms`); // (6 s once, after hundreds had left)
	const f = await b.next("friend", (m) => m.pic === 5);
	assert.deepEqual([f.online, f.kind, f.stage], [true, "room", 4]);
	t.diagnostic(`slept in between: ${(await big.admin("")).woke !== woke}`);
});

test("what was read is still counted after a sleep", async () => {
	const d = await big.device(player);
	await d.do({ t: "login", key: player });
	for (let i = 0; i < 200; i++) await d.do({ t: "doing", kind: "alone", stage: 1 + (i % 9) });
	const before = await big.admin("");
	await sleep(15000);
	const now = await big.admin("");
	assert.notEqual(now.woke, before.woke);
	assert.ok(now.use.reads > before.use.reads - 1500, `${before.use.reads} before, ${now.use.reads} after`);
});

test("a connection cut and replaced by the same game's next stays over when this object wakes", async () => {
	const a = await big.device(), b = await big.device(), run = "0123456789abcdef".repeat(2);
	const ann = (await a.do({ t: "create", key: a.key, name: "ANN", pic: 1 })).me, bo = (await b.do({ t: "create", key: b.key, name: "BO", pic: 1 })).me;
	await a.do({ t: "ask", code: bo.code }), await b.next("request"), await b.do({ t: "accept", id: ann.id }), await a.close();
	const old = await deaf(8795, [{ t: "login", key: a.key, run }, { t: "doing", kind: "room", stage: 0, room: "AAAAAA", taken: 1, seats: 4, started: false }]);
	await b.next("friend", (f) => f.join);
	const now = await big.device(a.key);
	await now.do({ t: "login", key: a.key, run });
	const { woke } = await big.admin("");
	for (let i = 0; (await big.admin("")).woke === woke; i++) assert.ok(i < 3), await sleep(15000); // (a sweep in between keeps it awake)
	assert.equal((await b.do({ t: "join", id: ann.id })).why, "gone");
	await now.close(), await b.next("friend", (f) => !f.online); // (nobody of theirs left)
	old.gone(), await b.close();
});
