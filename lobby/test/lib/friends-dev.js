// The lobby run here for the friends' tests (wrangler dev), and a device of a player.
import { spawn } from "node:child_process";
import { connect } from "node:net";
import { randomBytes } from "node:crypto";
import { tmpdir } from "node:os";
import { join } from "node:path";

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// (persist: a folder, for a lobby stopped and started again with what it kept)
export async function lobby(port, inspector, vars, persist = join(tmpdir(), `spikeout-friends-test-${port}-${Date.now()}`)) {
	const all = { ADMIN_TOKEN: "test-admin", FRIENDS_TEST: "1", ...vars };
	const dev = spawn("npx", ["wrangler", "dev", "--port", String(port), "--inspector-port", String(inspector), "--ip", "127.0.0.1", ...Object.entries(all).flatMap(([k, v]) => ["--var", `${k}:${v}`]),
		"--persist-to", persist], { cwd: new URL("../..", import.meta.url), shell: true, stdio: ["ignore", "pipe", "pipe"] });
	let said = "";
	await new Promise((resolve, reject) => {
		const timer = setTimeout(() => reject(new Error("wrangler dev didn't start: " + said)), 60000);
		const look = (c) => ((said += c), /Ready on/.test(said) && (clearTimeout(timer), resolve()));
		dev.stdout.on("data", look), dev.stderr.on("data", look);
	});
	const admin = async (path, method = "GET") => (await fetch(`http://127.0.0.1:${port}/v1/admin/friends${path}`, { method, headers: { Authorization: "Bearer test-admin" } })).json();
	return {
		admin, port, persist, said: () => said,
		tables: async () => (await admin("")).tables,
		device: (key, address) => device(port, key, address),
		stop: () => (process.platform === "win32" ? spawn("taskkill", ["/pid", String(dev.pid), "/T", "/F"]) : dev.kill()),
		gone: () => (dev.exitCode !== null || dev.signalCode ? null : new Promise((r) => dev.once("exit", r))),
	};
}

export const newKey = () => randomBytes(32).toString("hex");

// A device, connected. do(message): its answer (ok, error or the message's own); next(type): the next such message;
// none(type): none came (the lobby asked something after, so whatever it had sent is here).
export async function device(port, key = newKey(), address) {
	const ws = new WebSocket(`ws://127.0.0.1:${port}/v1/friends`, address ? { headers: { "CF-Connecting-IP": address } } : undefined);
	const inbox = [], waiting = [];
	// (closing seen from its state: wrangler dev takes 10 s to end a connection for good, the rooms' too)
	const closed = () => ws.readyState >= WebSocket.CLOSING;
	const over = async () => {
		for (let i = 0; !closed(); i++) if (i > 400) throw new Error("not sent away"); else await sleep(20);
	};
	ws.addEventListener("message", (e) => {
		if (e.data === "pong") return;
		const m = JSON.parse(e.data), w = waiting.findIndex((x) => x.is(m));
		if (w >= 0) waiting.splice(w, 1)[0].resolve(m);
		else inbox.push(m);
	});
	await new Promise((resolve, reject) => (ws.addEventListener("open", resolve), ws.addEventListener("error", () => reject(new Error("refused")))));
	const take = (what, is) => new Promise((resolve, reject) => {
		const i = inbox.findIndex(is);
		if (i >= 0) return resolve(inbox.splice(i, 1)[0]);
		const timer = setTimeout(() => reject(new Error(`no ${what}; had ${JSON.stringify(inbox).slice(0, 600)}`)), 6000);
		waiting.push({ is, resolve: (m) => (clearTimeout(timer), resolve(m)) });
	});
	const it = {
		key, ws, inbox, over, closed,
		send: (m) => ws.send(typeof m === "string" ? m : JSON.stringify(m)),
		next: (t, more = () => true) => take(t, (m) => m.t === t && more(m)),
		do: async (m) => {
			const own = m.t === "answer" && m.yes ? "room" : { create: "state", login: "state", enter: "state", find: "found", blocked: "blocked", recovery: "recovery", ticket: "state", discord: "discord", join: "room" }[m.t];
			it.send(m);
			return take(`answer to ${m.t}`, (r) => (r.t === "ok" && r.to === m.t) || (r.t === "error" && (r.to === m.t || r.to === undefined)) || (own && r.t === own));
		},
		none: async (t) => {
			await it.do({ t: "blocked" });
			const had = inbox.filter((m) => m.t === t);
			if (had.length) throw new Error(`unexpected ${JSON.stringify(had)}`);
		},
		clear: () => (inbox.length = 0),
		close: async () => (ws.close(1000), sleep(100)),
	};
	return it;
}

// A connection as one cut without a word leaves it: it logs in and tells what it is told to, then never answers again, not
// even our closing. gone(): the program ends.
export async function deaf(port, messages) {
	const s = connect(port, "127.0.0.1");
	s.on("error", () => {});
	let said = "";
	s.on("data", (d) => (said += d.toString("latin1")));
	const until = async (is) => { for (let i = 0; !is(); i++) if (i > 300) throw new Error("no answer: " + said.slice(0, 300)); else await sleep(20); };
	s.write(`GET /v1/friends HTTP/1.1\r\nHost: 127.0.0.1:${port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ${randomBytes(16).toString("base64")}\r\nSec-WebSocket-Version: 13\r\n\r\n`);
	await until(() => said.includes("\r\n\r\n"));
	for (const m of messages) {
		const text = Buffer.from(JSON.stringify(m)), head = text.length < 126 ? [0x81, 0x80 | text.length] : [0x81, 0xfe, text.length >> 8, text.length & 255];
		s.write(Buffer.concat([Buffer.from([...head, 0, 0, 0, 0]), text])); // (a mask of zeros)
		if (m.t === "login") await until(() => said.includes('"t":"state"'));
	}
	return { gone: () => s.destroy() };
}
