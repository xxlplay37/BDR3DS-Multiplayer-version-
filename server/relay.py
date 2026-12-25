#!/usr/bin/env python3
"""BR3DS relay: lets consoles play together that can't reach each other.

The host's console runs the match. This program only gives its table a code, lets others in with that code, and passes
packets between them; a table whose host wants that is listed for everybody. It knows nothing of the game, and keeps
nothing: a table is gone once its host has been away for a minute. The messages are listed in src/net/tcp_link.h; each is
preceded by its length (two bytes, little endian), or is one WebSocket message: the same port answers both, so a web host
that passes plain http:// on can run it too. cloudflare/hub.js does the same in JavaScript: change both.

    python relay.py [--port 29321] [--bind 0.0.0.0] [--tables 500] [--per-address 24]

Python 3.9 or later, nothing else to install.
"""
import argparse
import asyncio
import base64
import hashlib
import os
import secrets
import struct
import time

VERSION = 3
LETTERS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"      # no 0 1 I O: they are read wrong
CODE, KEY = 6, 16
NO_TABLE, FULL, BUSY, OTHER_VERSION, HOST_AWAY = 1, 2, 3, 4, 5
MAX_FRAME = 1500
MAX_NAME = 30
LISTED = 30                                       # tables in one answer
GUESTS = 8                                        # at one table: three players, some of them coming back
HELLO_S, SILENT_S, AWAY_S = 8, 30, 60
RATE, BURST = 250, 600                            # messages a second from one connection
WAITING = 128 * 1024                              # bytes a slow receiver may have outstanding
GUESSES, GUESS_S = 20, 60                         # codes one address may try that don't exist


class Table:
    def __init__(self, code):
        self.code, self.key = code, secrets.token_bytes(KEY)
        self.host, self.guests, self.next, self.away_since = None, {}, 2, None
        self.info = None                          # for the list, if its host wants to be there


class Peer:
    def __init__(self, relay, reader, writer):
        self.relay, self.reader, self.writer = relay, reader, writer
        self.address = (writer.get_extra_info("peername") or ("?",))[0]
        self.budget, self.budget_at = float(BURST), time.monotonic()
        self.web, self.first = False, b""

    async def greet(self, proxied):
        """A length, or a browser's kind of request? True: go on."""
        self.first = await self.reader.readexactly(2)
        if self.first != b"GE":                   # (as a length it would be far too long)
            return True
        head = {}
        for line in (await self.reader.readuntil(b"\r\n\r\n")).decode("latin-1").split("\r\n")[1:]:
            k, _, v = line.partition(":")
            head[k.strip().lower()] = v.strip()
        if head.get("upgrade", "").lower() != "websocket" or "sec-websocket-key" not in head:
            self.writer.write(b"HTTP/1.1 200 OK\r\nContent-Length: 12\r\nConnection: close\r\n\r\nBR3DS relay\n")
            return False
        if proxied and head.get("x-forwarded-for"):
            self.address = head["x-forwarded-for"].split(",")[0].strip()[:64]
        accept = base64.b64encode(hashlib.sha1((head["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
        self.writer.write(b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          b"Sec-WebSocket-Accept: " + accept + b"\r\n\r\n")
        self.web, self.first = True, b""
        return True

    async def web_frame(self):
        while True:
            kind, n = await self.reader.readexactly(2)
            masked, n = n & 128, n & 127
            if n == 126:
                (n,) = struct.unpack(">H", await self.reader.readexactly(2))
            if not masked or n > MAX_FRAME:
                raise ValueError("not one of ours")
            mask = await self.reader.readexactly(4)
            data = bytes(b ^ mask[i & 3] for i, b in enumerate(await self.reader.readexactly(n)))
            if kind == 0x82 and n:
                return data
            if kind == 0x89 and n < 126:          # a ping
                self.writer.write(bytes((0x8A, n)) + data)
            elif kind != 0x8A:                    # its end, or nothing a console sends
                raise ValueError("over")

    def send(self, data):
        if self.writer.is_closing():
            return
        if self.writer.transport.get_write_buffer_size() > WAITING:
            self.close()                          # it stopped listening
            return
        n = len(data)
        self.writer.write((struct.pack("<H", n) if not self.web else bytes((0x82, n)) if n < 126 else struct.pack(">BBH", 0x82, 126, n)) + data)

    def close(self):
        if not self.writer.is_closing():
            self.writer.close()

    async def frame(self, timeout):
        async def read():
            if self.web:
                return await self.web_frame()
            first, self.first = self.first, b""
            (n,) = struct.unpack("<H", first or await self.reader.readexactly(2))
            if n < 1 or n > MAX_FRAME:
                raise ValueError("not one of ours")
            return await self.reader.readexactly(n)
        data = await asyncio.wait_for(read(), timeout)
        now = time.monotonic()
        self.budget = min(BURST, self.budget + (now - self.budget_at) * RATE)
        self.budget_at = now
        self.budget -= 1
        if self.budget < 0:
            raise ValueError("too many messages")
        return data


class Relay:
    def __init__(self, tables=500, per_address=24, proxied=False):
        self.most, self.per_address, self.proxied = tables, per_address, proxied
        self.table, self.count, self.wrong = {}, {}, {}

    # ------------------------------------------------------------------------------------------ connections
    async def serve(self, reader, writer):
        p = Peer(self, reader, writer)
        try:
            if not await asyncio.wait_for(p.greet(self.proxied), HELLO_S):
                p.close()
                return
        except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, asyncio.TimeoutError, ConnectionError, OSError, ValueError):
            p.close()
            return
        self.count[p.address] = self.count.get(p.address, 0) + 1
        try:
            if self.count[p.address] > self.per_address:
                self.refuse(p, BUSY)
                return
            hello = await p.frame(HELLO_S)
            if hello[:1] not in (b"H", b"G", b"L") or len(hello) < 2:
                return
            if hello[1] != VERSION:
                self.refuse(p, OTHER_VERSION)
            elif hello[:1] == b"H":
                await self.host(p, hello[2:])
            elif hello[:1] == b"L":
                while hello[:1] == b"L":
                    self.list(p)
                    hello = await p.frame(SILENT_S)
            else:
                await self.guest(p, hello[2:])
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionError, OSError, ValueError):
            pass
        finally:
            self.count[p.address] -= 1
            if not self.count[p.address]:
                del self.count[p.address]
            p.close()

    @staticmethod
    def refuse(p, why):
        p.send(b"E" + bytes([why]))

    async def host(self, p, rest):
        if rest:                                  # coming back to its table
            code, key = rest[:CODE].decode("ascii", "replace"), rest[CODE:]
            t = self.table.get(code)
            if not t or not secrets.compare_digest(t.key, key):
                self.refuse(p, NO_TABLE)
                return
            old, t.host = t.host, p
            if old:
                old.close()
            for g in list(t.guests.values()):     # they come back by themselves, to a host that knows the new links
                g.close()
            t.guests.clear()
        else:
            if len(self.table) >= self.most:
                self.refuse(p, BUSY)
                return
            code = ""
            while not code or code in self.table:
                code = "".join(secrets.choice(LETTERS) for _ in range(CODE))
            t = self.table[code] = Table(code)
            t.host = p
        t.away_since = None
        p.send(b"R" + t.code.encode() + t.key)
        try:
            while True:
                m = await p.frame(SILENT_S)
                kind = m[:1]
                if kind == b"P":
                    p.send(b"P")
                elif kind == b"T":
                    t.info = self.info(m)
                elif kind in (b"D", b"X") and len(m) >= 3:
                    (link,) = struct.unpack_from("<H", m, 1)
                    g = t.guests.get(link)
                    if g and kind == b"D":
                        g.send(b"D\0\0" + m[3:])
                    elif g:
                        g.close()
        finally:
            if t.host is p:
                t.host, t.away_since = None, time.monotonic()
                for g in list(t.guests.values()):
                    g.close()
                t.guests.clear()

    @staticmethod
    def info(m):
        """T players limit playing listed version name: what a host says of its table. Kept only if all may see it."""
        if len(m) < 7:
            return None
        players, limit, playing, listed, version, n = m[1:7]
        name = m[7:]
        if listed != 1 or n != len(name) or n > MAX_NAME or players > 4 or limit > 4 or playing > 1:
            return None
        return bytes((players, limit, playing, version, n)) + bytes(c if 32 <= c < 127 else 63 for c in name)

    def list(self, p):
        """The tables anybody may join, those with a free seat first."""
        seen = [t for t in self.table.values() if t.host and t.info]
        seen.sort(key=lambda t: t.info[2] or t.info[0] >= t.info[1])
        p.send(b"T" + bytes((min(len(seen), LISTED),)) + b"".join(t.code.encode() + t.info for t in seen[:LISTED]))

    def guessing(self, address):
        """Has this address tried too many codes that don't exist?"""
        now = time.monotonic()
        tries = [at for at in self.wrong.get(address, ()) if now - at < GUESS_S]
        if tries:
            self.wrong[address] = tries
        else:
            self.wrong.pop(address, None)
        return len(tries) >= GUESSES

    async def guest(self, p, rest):
        if self.guessing(p.address):
            self.refuse(p, BUSY)
            return
        t = self.table.get(rest.decode("ascii", "replace"))
        if not t:
            self.wrong.setdefault(p.address, []).append(time.monotonic())
            self.refuse(p, NO_TABLE)
            return
        if not t.host:
            self.refuse(p, HOST_AWAY)
            return
        if len(t.guests) >= GUESTS:
            self.refuse(p, FULL)
            return
        link, t.next = t.next, t.next + 1 if t.next < 65535 else 2
        while link in t.guests:                   # only after 65534 of them
            link += 1
        t.guests[link] = p
        host, number = t.host, struct.pack("<H", link)
        p.send(b"O")
        host.send(b"J" + number)
        try:
            while True:
                m = await p.frame(SILENT_S)
                if m[:1] == b"D" and len(m) > 3 and t.host is host:
                    host.send(b"D" + number + m[3:])
        finally:
            if t.guests.get(link) is p:
                del t.guests[link]
                if t.host is host:
                    host.send(b"L" + number)

    async def tidy(self):
        while True:
            await asyncio.sleep(5)
            now = time.monotonic()
            for code, t in list(self.table.items()):
                if t.away_since and now - t.away_since > AWAY_S:
                    del self.table[code]
            for address in list(self.wrong):
                self.guessing(address)


async def main():
    a = argparse.ArgumentParser(description="BR3DS relay")
    a.add_argument("--port", type=int, default=int(os.environ.get("PORT", 29321)))
    a.add_argument("--bind", default="0.0.0.0")
    a.add_argument("--tables", type=int, default=500, help="the most there can be at once")
    a.add_argument("--per-address", type=int, default=24, help="connections from one internet address")
    a.add_argument("--proxied", action="store_true", default="PORT" in os.environ,
                   help="a web host's proxy is in front: believe what it says of who connects (on where $PORT is set)")
    a = a.parse_args()
    relay = Relay(a.tables, a.per_address, a.proxied)
    server = await asyncio.start_server(relay.serve, a.bind, a.port, limit=16 * 1024)
    print("BR3DS relay on port", server.sockets[0].getsockname()[1], flush=True)
    async with server:
        await asyncio.gather(server.serve_forever(), relay.tidy())


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
