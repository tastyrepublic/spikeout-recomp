// A listed game's speed for the player asking, estimated (no traffic to the host): the round trip, ms, from
// how far apart Cloudflare puts them, light in fibre (200 km a ms) over a route half as long again, and 5 ms
// for the routers at each end. -1 when either place is unknown. (The real one shows once in the game.)
export function estimate(a, b) {
	if (![a.lat, a.lon, b.lat, b.lon].every(Number.isFinite)) return -1;
	const rad = Math.PI / 180;
	const h = Math.sin(((b.lat - a.lat) * rad) / 2) ** 2 +
		Math.cos(a.lat * rad) * Math.cos(b.lat * rad) * Math.sin(((b.lon - a.lon) * rad) / 2) ** 2;
	const km = 2 * 6371 * Math.asin(Math.min(1, Math.sqrt(h)));
	return Math.round(5 + (2 * km * 1.5) / 200);
}
