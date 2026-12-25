// BR3DS relay for a web host: the same as ../relay.py, message for message, over WebSockets. Everything here is plain
// JavaScript; worker.js gives it Cloudflare's connections, and the tests give it others (tests/server/web_relay.mjs).
//
// The host's console runs the match. This only gives its table a code, lets others in with it, lists the tables whose
// hosts want that, and passes packets on. The messages are listed in src/net/tcp_link.h; one WebSocket message each.

export const VERSION = 3;
const LETTERS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // no 0 1 I O: they are read wrong
const CODE = 6, KEY = 16;
const NO_TABLE = 1, FULL = 2, BUSY = 3, OTHER_VERSION = 4, HOST_AWAY = 5;
const MAX_FRAME = 1500, MAX_NAME = 30, LISTED = 30;
const GUESTS = 8;                                     // at one table: three players, some of them coming back
const HELLO_MS = 8000, SILENT_MS = 30000, AWAY_MS = 60000;
const RATE = 250, BURST = 600;                        // messages a second from one connection
const GUESSES = 20, GUESS_MS = 60000;                 // codes one address may try that don't exist

const is = (m, letter) => m[0] === letter.charCodeAt(0);
const text = b => String.fromCharCode(...b);
const link = n => [n & 255, n >> 8];
const bytes = (letter, ...parts) => Uint8Array.from([letter.charCodeAt(0), ...parts.flatMap(p => [...p])]);

export class Hub {
  constructor({ tables = 500, perAddress = 24, random = n => crypto.getRandomValues(new Uint8Array(n)), now = () => Date.now() } = {}) {
    Object.assign(this, { most: tables, perAddress, random, now });
    this.tables = new Map();
    this.peers = new Set();
    this.count = new Map();
    this.wrong = new Map();
  }

  // A new connection. conn: { send(Uint8Array), close() }. Call message() with what arrives and gone() at its end.
  open(conn, address) {
    const now = this.now();
    const p = { conn, address, since: now, heard: now, budget: BURST, budgetAt: now, role: null, table: null, link: 0, over: false };
    this.peers.add(p);
    this.count.set(address, (this.count.get(address) ?? 0) + 1);
    if (this.count.get(address) > this.perAddress) this.refuse(p, BUSY);
    return p;
  }

  send(p, data) {
    if (p.over) return;
    try { p.conn.send(data); } catch { this.close(p); }
  }
  refuse(p, why) { this.send(p, bytes("E", [why])); this.close(p); }
  close(p) {
    if (p.over) return;
    this.gone(p);
    try { p.conn.close(); } catch { /* it is closed already */ }
  }

  gone(p) {
    if (p.over) return;
    p.over = true;
    this.peers.delete(p);
    const left = this.count.get(p.address) - 1;
    if (left) this.count.set(p.address, left); else this.count.delete(p.address);
    const t = p.table;
    if (p.role === "host" && t.host === p) {
      t.host = null;
      t.away = this.now();
      this.clear(t);
    } else if (p.role === "guest" && t.guests.get(p.link) === p) {
      t.guests.delete(p.link);
      if (t.host) this.send(t.host, bytes("L", link(p.link)));
    }
  }
  clear(t) {                                          // they come back by themselves, to a host that knows the new links
    const all = [...t.guests.values()];
    t.guests.clear();
    for (const g of all) this.close(g);
  }

  message(p, m) {
    if (p.over) return;
    const now = this.now();
    p.heard = now;
    p.budget = Math.min(BURST, p.budget + (now - p.budgetAt) * RATE / 1000) - 1;
    p.budgetAt = now;
    if (m.length < 1 || m.length > MAX_FRAME || p.budget < 0) return this.close(p);
    if (!p.role) return this.hello(p, m);
    const t = p.table;
    if (p.role === "host") {
      if (is(m, "P")) this.send(p, bytes("P"));
      else if (is(m, "T")) t.info = this.info(m);
      else if ((is(m, "D") || is(m, "X")) && m.length >= 3) {
        const g = t.guests.get(m[1] | m[2] << 8);
        if (g && is(m, "D")) this.send(g, bytes("D", [0, 0], m.subarray(3)));
        else if (g) this.close(g);
      }
    } else if (p.role === "guest") {
      if (is(m, "D") && m.length > 3 && t.host) this.send(t.host, bytes("D", link(p.link), m.subarray(3)));
    } else if (is(m, "L")) this.list(p);
  }

  hello(p, m) {
    if (m.length < 2 || !(is(m, "H") || is(m, "G") || is(m, "L"))) return this.close(p);
    if (m[1] !== VERSION) return this.refuse(p, OTHER_VERSION);
    const rest = m.subarray(2);
    if (is(m, "L")) { p.role = "list"; this.list(p); }
    else if (is(m, "H")) this.host(p, rest);
    else this.guest(p, rest);
  }

  host(p, rest) {
    let t;
    if (rest.length) {                                // coming back to its table
      t = this.tables.get(text(rest.subarray(0, CODE)));
      const key = rest.subarray(CODE);
      let differs = !t || key.length !== KEY ? 1 : 0;
      if (!differs) for (let i = 0; i < KEY; i++) differs |= t.key[i] ^ key[i];
      if (differs) return this.refuse(p, NO_TABLE);
      const old = t.host;
      t.host = p;
      if (old) this.close(old);
      this.clear(t);
    } else {
      if (this.tables.size >= this.most) return this.refuse(p, BUSY);
      let code;
      do code = [...this.random(CODE)].map(b => LETTERS[b & 31]).join(""); while (this.tables.has(code));
      t = { code, key: this.random(KEY), host: p, guests: new Map(), next: 2, away: 0, info: null };
      this.tables.set(code, t);
    }
    t.away = 0;
    p.role = "host";
    p.table = t;
    this.send(p, bytes("R", [...t.code].map(c => c.charCodeAt(0)), t.key));
  }

  guessing(address) {                                 // has it tried too many codes that don't exist?
    const now = this.now(), tries = (this.wrong.get(address) ?? []).filter(at => now - at < GUESS_MS);
    if (tries.length) this.wrong.set(address, tries); else this.wrong.delete(address);
    return tries.length >= GUESSES;
  }
  guest(p, rest) {
    if (this.guessing(p.address)) return this.refuse(p, BUSY);
    const t = this.tables.get(text(rest));
    if (!t) {
      this.wrong.set(p.address, [...(this.wrong.get(p.address) ?? []), this.now()]);
      return this.refuse(p, NO_TABLE);
    }
    if (!t.host) return this.refuse(p, HOST_AWAY);
    if (t.guests.size >= GUESTS) return this.refuse(p, FULL);
    do { p.link = t.next; t.next = t.next < 65535 ? t.next + 1 : 2; } while (t.guests.has(p.link));
    p.role = "guest";
    p.table = t;
    t.guests.set(p.link, p);
    this.send(p, bytes("O"));
    this.send(t.host, bytes("J", link(p.link)));
  }

  // T players limit playing listed version name: what a host says of its table. Kept only if everybody may see it.
  info(m) {
    const [players, limit, playing, listed, version, n] = m.subarray(1, 7), name = m.subarray(7);
    if (m.length < 7 || listed !== 1 || n !== name.length || n > MAX_NAME || players > 4 || limit > 4 || playing > 1) return null;
    return [players, limit, playing, version, n, ...name.map(c => c >= 32 && c < 127 ? c : 63)];
  }
  list(p) {
    const seen = [...this.tables.values()].filter(t => t.host && t.info);
    const open = t => !t.info[2] && t.info[0] < t.info[1];
    const best = [...seen.filter(open), ...seen.filter(t => !open(t))].slice(0, LISTED);
    this.send(p, bytes("T", [best.length], ...best.map(t => [...[...t.code].map(c => c.charCodeAt(0)), ...t.info])));
  }

  tidy() {                                            // every few seconds
    const now = this.now();
    for (const p of [...this.peers]) if (p.role ? now - p.heard > SILENT_MS : now - p.since > HELLO_MS) this.close(p);
    for (const [code, t] of this.tables) if (!t.host && now - t.away > AWAY_MS) this.tables.delete(code);
    for (const a of [...this.wrong.keys()]) this.guessing(a);
  }
}
