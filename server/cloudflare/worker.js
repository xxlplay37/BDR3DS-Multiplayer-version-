// BR3DS relay on Cloudflare Workers (see README.md). All tables live in one Durable Object, in memory only.
import { DurableObject } from "cloudflare:workers";
import { Hub } from "./hub.js";

export class Relay extends DurableObject {
  hub = new Hub();
  timer = null;

  async fetch(request) {
    const [client, server] = Object.values(new WebSocketPair());
    server.binaryType = "arraybuffer";
    server.accept();
    const p = this.hub.open({ send: m => server.send(m), close: () => server.close(1000) }, request.headers.get("CF-Connecting-IP") ?? "?");
    server.addEventListener("message", e => {
      if (typeof e.data === "string") this.hub.close(p); else this.hub.message(p, new Uint8Array(e.data));
    });
    for (const end of ["close", "error"]) server.addEventListener(end, () => this.hub.close(p));
    this.timer ??= setInterval(() => {
      this.hub.tidy();
      if (!this.hub.peers.size && !this.hub.tables.size) { clearInterval(this.timer); this.timer = null; }   // then it may sleep
    }, 5000);
    return new Response(null, { status: 101, webSocket: client });
  }
}

export default {
  fetch(request, env) {
    if (request.headers.get("Upgrade")?.toLowerCase() !== "websocket") return new Response("BR3DS relay\n");
    return env.RELAY.get(env.RELAY.idFromName("all")).fetch(request);
  }
};
