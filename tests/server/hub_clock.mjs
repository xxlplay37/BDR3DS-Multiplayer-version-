// What server/cloudflare/hub.js does as time passes, with a clock turned by hand.
import assert from "node:assert";
import { Hub, VERSION } from "../../server/cloudflare/hub.js";

let now = 0;
const hub = new Hub({ now: () => now });
const seat = () => { const c = { got: [], closed: false, send(m) { this.got.push(m); }, close() { this.closed = true; } }; return c; };
const say = (p, s, ...more) => hub.message(p, Uint8Array.from([...Buffer.from(s), ...more]));
const pass = ms => { for (let t = 0; t < ms; t += 5000) { now += 5000; hub.tidy(); } };

const quiet = seat(), host = seat();
hub.open(quiet, "a");
const h = hub.open(host, "b");
say(h, "H", VERSION);
pass(10000);
assert(quiet.closed && !host.closed);              // said nothing
for (let i = 0; i < 10; i++) { pass(10000); say(h, "P"); }
assert(!host.closed && hub.tables.size === 1);
pass(35000);
assert(host.closed && hub.tables.size === 1);      // silent, but it may come back
pass(65000);
assert(hub.tables.size === 0 && hub.peers.size === 0 && hub.count.size === 0);
console.log("hub_clock ok");
