#!/usr/bin/env python3
"""TMDB-Attrappe für HiFlix-Tests: Suche liefert je Titel einen Treffer,
Bilder werden als JPEG mit dem Titel erzeugt.

    mock_tmdb.py [PORT]
HiFlix (PC):  HIFLIX_TMDB_BASE=http://127.0.0.1:PORT/3
              HIFLIX_IMG_BASE=http://127.0.0.1:PORT/t/p/   TMDB_KEY=test
"""
import colorsys, hashlib, io, json, sys, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from PIL import Image, ImageDraw, ImageFont

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8766
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
TITLES = {}

def font(px):
    try:
        return ImageFont.truetype(FONT, px)
    except OSError:
        return ImageFont.load_default()

def picture(kind, key, w, h):
    title = TITLES.get(key, key)
    hue = int(hashlib.md5(title.encode()).hexdigest()[:4], 16) / 65535
    img = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(img)
    for y in range(h):
        r, g, b = colorsys.hsv_to_rgb(hue, 0.65, 0.25 + 0.6 * (1 - y / h))
        d.line([(0, y), (w, y)], fill=(int(r * 255), int(g * 255), int(b * 255)))
    for i in range(6):
        cx = (i * 97 + len(title) * 31) % w
        d.ellipse([cx - w // 3, h // 5 * (i % 5) - w // 3, cx + w // 3, h // 5 * (i % 5) + w // 3],
                  outline=(255, 255, 255, 40), width=3)
    if kind == "poster":
        f = font(max(18, w // 9))
        words, lines, cur = title.split(), [], ""
        for wd in words:
            if d.textlength((cur + " " + wd).strip(), font=f) > w - 30:
                lines.append(cur); cur = wd
            else:
                cur = (cur + " " + wd).strip()
        lines.append(cur)
        y = h - 40 - len(lines) * (w // 8)
        for ln in lines:
            d.text((w // 2, y), ln, font=f, fill="white", anchor="mt")
            y += w // 8
    buf = io.BytesIO()
    img.save(buf, "JPEG", quality=85)
    return buf.getvalue()

class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def do_GET(self):
        u = urllib.parse.urlsplit(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        if u.path.startswith("/3/search/"):
            title = q.get("query", "")
            key = hashlib.md5(title.encode()).hexdigest()[:10]
            TITLES[key] = title
            year = q.get("year", "2000")
            tv = "/tv" in u.path
            res = {"id": int(key[:6], 16), "poster_path": f"/poster_{key}.jpg",
                   "backdrop_path": f"/backdrop_{key}.jpg", "vote_average": 6 + (int(key[:2], 16) % 30) / 10,
                   "overview": f"{title} ist ein Testeintrag aus der TMDB-Attrappe. Hier stünde die Handlung "
                               "in zwei bis drei Sätzen, damit man den Zeilenumbruch und die Kürzung prüfen kann.",
                   "genre_ids": [18, 53] if not tv else [10765, 18]}
            res["first_air_date" if tv else "release_date"] = f"{year}-05-01"
            self.send(200, json.dumps({"results": [res]}).encode(), "application/json")
        elif u.path.startswith("/3/tv/") and "/season/" in u.path:
            n = int(u.path.rsplit("/", 1)[1])
            eps = [{"episode_number": i, "name": f"Folgentitel {n}.{i}", "overview": "", "still_path": None}
                   for i in range(1, 11)]
            self.send(200, json.dumps({"episodes": eps}).encode(), "application/json")
        elif u.path.startswith("/t/p/"):
            name = u.path.rsplit("/", 1)[1]
            kind, key = name[:-4].split("_", 1)
            body = picture(kind, key, 342, 513) if kind == "poster" else picture(kind, key, 1280, 720)
            self.send(200, body, "image/jpeg")
        else:
            self.send(404, b"{}", "application/json")

print(f"TMDB-Attrappe auf http://127.0.0.1:{PORT}", flush=True)
ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
