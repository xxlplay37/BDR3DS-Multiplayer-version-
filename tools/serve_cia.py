"""Serve br3ds.cia on the local network for FBI's "Remote Install -> Scan QR code".

Serves exactly one file (no directory listing, nothing else on disk is reachable) and writes a QR
code PNG with its URL. The CIA contains the user's game assets, so it is only ever served on the
LAN from their own PC, never uploaded anywhere.

Usage: python tools/serve_cia.py [--cia br3ds.cia] [--port 8080] [--qr docs/evidence/local/cia-qr.png]
"""
import argparse
import http.server
import os
import socket
import socketserver


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))  # no packet is sent; picks the outgoing interface
        return s.getsockname()[0]
    finally:
        s.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cia", default="br3ds.cia")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--qr", default="docs/evidence/local/cia-qr.png")
    ap.add_argument("--qr-only", action="store_true")
    a = ap.parse_args()

    cia = os.path.abspath(a.cia)
    size = os.path.getsize(cia)
    ip = lan_ip()
    url = f"http://{ip}:{a.port}/br3ds.cia"

    import qrcode  # tools/.venv
    os.makedirs(os.path.dirname(a.qr) or ".", exist_ok=True)
    qrcode.make(url, box_size=10, border=4).save(a.qr)
    print(f"URL: {url}  ({size / 1048576:.1f} MiB)\nQR:  {a.qr}", flush=True)
    if a.qr_only:
        return

    class OneFile(http.server.BaseHTTPRequestHandler):
        def _head(self):
            if self.path.split("?")[0] != "/br3ds.cia":
                self.send_error(404)
                return False
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(size))
            self.end_headers()
            return True

        def do_HEAD(self):
            self._head()

        def do_GET(self):
            if not self._head():
                return
            sent = 0
            with open(cia, "rb") as f:
                while chunk := f.read(1 << 20):
                    self.wfile.write(chunk)
                    sent += len(chunk)
            print(f"sent {sent / 1048576:.1f} MiB to {self.client_address[0]}", flush=True)

    socketserver.ThreadingTCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer((ip, a.port), OneFile) as srv:
        print("serving; Ctrl+C to stop", flush=True)
        srv.serve_forever()


if __name__ == "__main__":
    main()
