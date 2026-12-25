"""Tests for the relays: a table's life over real connections, the list, and what they do with bad guests. The same tests
for server/relay.py, plain and as a WebSocket, and for server/cloudflare/hub.js (with Node).

    python -I tests/server/test_relay.py
"""
import asyncio
import importlib.util
import os
import shutil
import struct
import unittest

spec = importlib.util.spec_from_file_location("relay", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "server", "relay.py"))
relay = importlib.util.module_from_spec(spec)
spec.loader.exec_module(relay)


class End:
    """One console's connection."""
    async def open(self, port, hello, web):
        self.web = web
        self.r, self.w = await asyncio.open_connection("127.0.0.1", port)
        if web:
            self.w.write(b"GET / HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                         b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
            answer = await asyncio.wait_for(self.r.readuntil(b"\r\n\r\n"), 5)
            assert answer.startswith(b"HTTP/1.1 101") and b"s3pPLMBiTxaQ9kYGzzhZRbK+xOo=" in answer
        self.send(hello)
        return self

    def send(self, data):
        n = len(data)
        if self.web:
            self.w.write((bytes((0x82, 128 | n)) if n < 126 else struct.pack(">BBH", 0x82, 254, n)) + b"\1\2\3\4"
                         + bytes(b ^ (i & 3) + 1 for i, b in enumerate(data)))
        else:
            self.w.write(struct.pack("<H", n) + data)

    async def get(self):
        head = await asyncio.wait_for(self.r.readexactly(2), 3)
        (n,) = struct.unpack("<H", head)
        if self.web:
            if head[0] == 0x88:
                raise ConnectionError("closed")
            n = head[1] if head[1] < 126 else struct.unpack(">H", await self.r.readexactly(2))[0]
        return await self.r.readexactly(n)

    async def closed(self):
        try:
            while True:
                await self.get()
        except (asyncio.IncompleteReadError, ConnectionError):
            return True
        except asyncio.TimeoutError:
            return False


class RelayTest(unittest.IsolatedAsyncioTestCase):
    web = False

    async def asyncSetUp(self):
        self.relay = relay.Relay(tables=3, per_address=20)
        self.server = await asyncio.start_server(self.relay.serve, "127.0.0.1", 0, limit=16 * 1024)
        self.port = self.server.sockets[0].getsockname()[1]
        self.ends = []

    async def asyncTearDown(self):
        for e in self.ends:
            e.w.close()
        self.server.close()
        await asyncio.sleep(.05)

    async def end(self, hello):
        self.ends.append(await End().open(self.port, hello, self.web))
        return self.ends[-1]

    async def table(self):
        h = await self.end(b"H\3")
        m = await h.get()
        self.assertEqual((m[:1], len(m)), (b"R", 1 + relay.CODE + relay.KEY))
        return h, m[1:1 + relay.CODE], m[1 + relay.CODE:]

    async def guest(self, h, code):
        g = await self.end(b"G\3" + code)
        self.assertEqual(await g.get(), b"O")
        j = await h.get()
        self.assertEqual(j[:1], b"J")
        return g, j[1:]

    async def test_packets_reach_only_whom_they_are_for(self):
        h, code, _ = await self.table()
        self.assertTrue(set(code.decode()) <= set(relay.LETTERS))
        a, la = await self.guest(h, code)
        b, lb = await self.guest(h, code)
        self.assertNotEqual(la, lb)
        a.send(b"D\0\0hello")
        self.assertEqual(await h.get(), b"D" + la + b"hello")
        a.send(b"D" + lb + b"as b")                   # a guest can't pass for another
        self.assertEqual(await h.get(), b"D" + la + b"as b")
        h.send(b"D" + lb + b"for b")
        self.assertEqual(await b.get(), b"D\0\0for b")
        h.send(b"P")
        self.assertEqual(await h.get(), b"P")
        h.send(b"X" + la)
        self.assertTrue(await a.closed())
        self.assertEqual(await h.get(), b"L" + la)

    async def test_host_comes_back(self):
        h, code, key = await self.table()
        g, _ = await self.guest(h, code)
        h.w.close()
        self.assertTrue(await g.closed())
        self.assertEqual(await (await self.end(b"G\3" + code)).get(), b"E" + bytes([relay.HOST_AWAY]))
        thief = await self.end(b"H\3" + code + bytes(relay.KEY))
        self.assertEqual(await thief.get(), b"E" + bytes([relay.NO_TABLE]))
        again = await self.end(b"H\3" + code + key)
        self.assertEqual(await again.get(), b"R" + code + key)
        await self.guest(again, code)

    async def test_refusals(self):
        self.assertEqual(await (await self.end(b"H\x63")).get(), b"E" + bytes([relay.OTHER_VERSION]))
        self.assertTrue(await (await self.end(b"GET / HTTP/1.1")).closed())
        for _ in range(3):
            h, code, _k = await self.table()
        self.assertEqual(await (await self.end(b"H\3")).get(), b"E" + bytes([relay.BUSY]))
        for _ in range(relay.GUESTS):
            await self.guest(h, code)
        self.assertEqual(await (await self.end(b"G\3" + code)).get(), b"E" + bytes([relay.FULL]))

    async def test_guessing_is_stopped(self):
        _h, code, _ = await self.table()
        for _ in range(relay.GUESSES):
            e = await self.end(b"G\3AAAAA0")
            self.assertEqual(await e.get(), b"E" + bytes([relay.NO_TABLE]))
            self.assertTrue(await e.closed())
        self.assertEqual(await (await self.end(b"G\3" + code)).get(), b"E" + bytes([relay.BUSY]))

    async def test_floods_and_giants_are_cut_off(self):
        h, code, _ = await self.table()
        g, link = await self.guest(h, code)
        for _ in range(relay.BURST * 2):
            g.send(b"D\0\0x")
        self.assertTrue(await g.closed())
        while (m := await h.get())[:1] == b"D":
            pass
        self.assertEqual(m, b"L" + link)
        big, _ = await self.guest(h, code)
        big.send(bytes(relay.MAX_FRAME + 1))
        self.assertTrue(await big.closed())
        h.send(b"P")                                   # nobody else noticed
        self.assertEqual((await h.get())[:1], b"L")
        self.assertEqual(await h.get(), b"P")

    async def test_the_list(self):
        about = lambda players, limit, playing, listed, name: b"T" + bytes((players, limit, playing, listed, 7, len(name))) + name
        full, c1, _ = await self.table()
        full.send(about(2, 2, 0, 1, b"FULL"))
        shy, c2, _ = await self.table()
        shy.send(about(1, 4, 0, 0, b"SHY"))
        free, c3, _ = await self.table()
        free.send(about(1, 4, 0, 1, b"FR\xff\nE"))
        for h in (full, shy, free):
            h.send(b"P")
            self.assertEqual(await h.get(), b"P")
        v = await self.end(b"L\3")
        one, two = c3 + bytes((1, 4, 0, 7, 5)) + b"FR??E", c1 + bytes((2, 2, 0, 7, 4)) + b"FULL"
        self.assertEqual(await v.get(), b"T\2" + one + two)
        free.send(about(1, 4, 0, 0, b"FREE"))          # friends only again
        full.send(b"T\1\4\0\1\7\x20short")           # nonsense isn't listed
        for h in (full, free):
            h.send(b"P")
            await h.get()
        v.send(b"L")
        self.assertEqual(await v.get(), b"T\0")
        full.send(about(1, 2, 0, 1, b"FULL"))
        full.send(b"P")
        await full.get()
        full.w.close()                                 # away: nobody could join
        await asyncio.sleep(.2)
        v.send(b"L")
        self.assertEqual(await v.get(), b"T\0")

    async def test_table_goes_after_its_host(self):
        h, code, _ = await self.table()
        h.w.close()
        await asyncio.sleep(.1)
        self.relay.table[code.decode()].away_since -= relay.AWAY_S + 1
        t = asyncio.create_task(self.relay.tidy())
        await asyncio.sleep(5.3)
        t.cancel()
        self.assertFalse(self.relay.table)


class WebTest(RelayTest):
    """The same port, spoken to as a web host's proxy does."""
    web = True

    async def test_a_browser_gets_an_answer(self):
        r, w = await asyncio.open_connection("127.0.0.1", self.port)
        w.write(b"GET / HTTP/1.1\r\nHost: x\r\n\r\n")
        self.assertIn(b"200 OK", await asyncio.wait_for(r.readline(), 3))
        w.close()


@unittest.skipUnless(shutil.which("node"), "needs Node")
class HubTest(RelayTest):
    """server/cloudflare/hub.js"""
    web = True

    async def asyncSetUp(self):
        here = os.path.dirname(os.path.abspath(__file__))
        self.node = await asyncio.create_subprocess_exec(shutil.which("node"), os.path.join(here, "web_relay.mjs"), "0", "3", "20",
                                                         stdout=asyncio.subprocess.PIPE)
        self.port = int((await asyncio.wait_for(self.node.stdout.readline(), 10)).split()[-1])
        self.ends = []

    async def asyncTearDown(self):
        for e in self.ends:
            e.w.close()
        self.node.kill()
        await self.node.wait()

    async def test_table_goes_after_its_host(self):
        self.skipTest("its clock can't be turned from here: see hub_clock.mjs")


if __name__ == "__main__":
    unittest.main()
