// server/cloudflare/hub.js behind a small WebSocket server on this PC, for the tests: node web_relay.mjs [port] [tables] [per address]
import { createHash } from "node:crypto";
import { createServer } from "node:http";
import { Hub } from "../../server/cloudflare/hub.js";

const [port = 0, tables = 500, perAddress = 24] = process.argv.slice(2).map(Number);
const hub = new Hub({ tables, perAddress });
setInterval(() => hub.tidy(), 5000);
const server = createServer((_, res) => res.end("BR3DS relay\n"));
server.on("upgrade", (req, socket) => {
  socket.setNoDelay(true);
  const accept = createHash("sha1").update(req.headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  const p = hub.open({
    send: m => socket.write(Buffer.concat([Buffer.from(m.length < 126 ? [0x82, m.length] : [0x82, 126, m.length >> 8, m.length & 255]), m])),
    close: () => socket.end(Buffer.from([0x88, 0])),
  }, req.socket.remoteAddress);
  let had = Buffer.alloc(0);
  socket.on("data", d => {
    had = Buffer.concat([had, d]);
    for (;;) {
      if (had.length < 2) return;
      let n = had[1] & 127, at = 2;
      if (n === 126) { if (had.length < 4) return; n = had.readUInt16BE(2); at = 4; }
      if (!(had[1] & 128) || n === 127) return hub.close(p);
      if (had.length < at + 4 + n) return;
      const m = Uint8Array.from(had.subarray(at + 4, at + 4 + n), (b, i) => b ^ had[at + (i & 3)]);
      const kind = had[0] & 15;
      had = had.subarray(at + 4 + n);
      if (kind === 8) return hub.close(p);
      if (kind === 2) hub.message(p, m);
    }
  });
  for (const e of ["end", "close", "error"]) socket.on(e, () => hub.close(p));
});
server.listen(port, "127.0.0.1", () => console.log("BR3DS relay on port", server.address().port));
