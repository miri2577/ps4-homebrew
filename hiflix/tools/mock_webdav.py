#!/usr/bin/env python3
"""Kleiner WebDAV-Server zum Testen von HiFlix ohne echtes HiDrive.

    mock_webdav.py ROOT [PORT] [BENUTZER] [PASSWORT]

Bildet https://webdav.hidrive.strato.com/users/<user>/... nach:
  PROPFIND (Depth 0/1) mit Multistatus-Antwort wie HiDrive,
  GET mit Range (206 + Content-Range), Basic-Auth.
In HiFlix: config.json -> "webdav": "http://127.0.0.1:PORT/users"
"""
import base64
import email.utils
import html
import os
import sys
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = os.path.abspath(sys.argv[1])
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8765
USER = sys.argv[3] if len(sys.argv) > 3 else "test"
PASS = sys.argv[4] if len(sys.argv) > 4 else "geheim"
SLOW = float(os.environ.get("MOCK_SLOW", "0"))  # Sekunden Verzögerung je Anfrage


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.command, urllib.parse.unquote(self.path)))

    def _auth(self):
        want = "Basic " + base64.b64encode(f"{USER}:{PASS}".encode()).decode()
        if self.headers.get("Authorization") != want:
            self.send_response(401)
            self.send_header("WWW-Authenticate", 'Basic realm="HiDrive"')
            self.send_header("Content-Length", "0")
            self.end_headers()
            return False
        return True

    def _local(self):
        path = urllib.parse.unquote(urllib.parse.urlsplit(self.path).path)
        prefix = f"/users/{USER}"
        if not path.startswith(prefix):
            return None, None
        rel = path[len(prefix):] or "/"
        local = os.path.normpath(os.path.join(ROOT, rel.lstrip("/")))
        if not local.startswith(ROOT):
            return None, None
        return rel, local

    def _drain(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n:
            self.rfile.read(n)

    def do_PROPFIND(self):
        self._drain()
        if not self._auth():
            return
        rel, local = self._local()
        if local is None or not os.path.exists(local):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        depth = self.headers.get("Depth", "1")
        entries = [(rel, local)]
        if os.path.isdir(local) and depth != "0":
            for name in sorted(os.listdir(local)):
                entries.append((rel.rstrip("/") + "/" + name, os.path.join(local, name)))
        parts = ['<?xml version="1.0" encoding="utf-8"?>\n<D:multistatus xmlns:D="DAV:">']
        for r, l in entries:
            st = os.stat(l)
            href = urllib.parse.quote(f"/users/{USER}{r}") + ("/" if os.path.isdir(l) else "")
            mod = email.utils.formatdate(st.st_mtime, usegmt=True)
            if os.path.isdir(l):
                props = "<D:resourcetype><D:collection/></D:resourcetype>"
            else:
                props = f"<D:resourcetype/><D:getcontentlength>{st.st_size}</D:getcontentlength>"
            parts.append(
                f"<D:response><D:href>{html.escape(href)}</D:href><D:propstat><D:prop>{props}"
                f"<D:getlastmodified>{mod}</D:getlastmodified></D:prop>"
                f"<D:status>HTTP/1.1 200 OK</D:status></D:propstat></D:response>"
            )
        parts.append("</D:multistatus>")
        body = "\n".join(parts).encode()
        self.send_response(207)
        self.send_header("Content-Type", 'application/xml; charset="utf-8"')
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if not self._auth():
            return
        rel, local = self._local()
        if local is None or not os.path.isfile(local):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if SLOW:
            import time
            time.sleep(SLOW)
        size = os.path.getsize(local)
        start, end = 0, size - 1
        rng = self.headers.get("Range")
        if rng and rng.startswith("bytes="):
            a, _, b = rng[6:].partition("-")
            start = int(a) if a else 0
            end = min(int(b), size - 1) if b else size - 1
            if start >= size:
                self.send_response(416)
                self.send_header("Content-Range", f"bytes */{size}")
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        else:
            self.send_response(200)
        self.send_header("Content-Length", str(end - start + 1))
        self.send_header("Accept-Ranges", "bytes")
        self.end_headers()
        with open(local, "rb") as f:
            f.seek(start)
            left = end - start + 1
            while left > 0:
                chunk = f.read(min(left, 1 << 20))
                if not chunk:
                    break
                try:
                    self.wfile.write(chunk)
                except (BrokenPipeError, ConnectionResetError):
                    return
                left -= len(chunk)


if __name__ == "__main__":
    print(f"WebDAV-Attrappe: {ROOT} unter http://127.0.0.1:{PORT}/users/{USER}", flush=True)
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
