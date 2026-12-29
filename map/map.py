"""The listeners' own map of frequencies: one shared file, kept apart from the program.

  GET  /map        everything, as JSON            GET /map.csv, /map.json   download
  POST /map        {"op": "put", "item": {...}}   or {"op": "del", "id": "..."}
                    {"op": "import", "items": [...]}: adds what is not here yet, changes nothing else

Data: /var/lib/metrosdr/map.json; the version before the last change is in map.json.bak.
"""
import csv
import io
import json
import math
import os
import re
import secrets
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

FILE = sys.argv[1] if len(sys.argv) > 1 else "/var/lib/metrosdr/map.json"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 9110
MODES = {"WFM", "NFM", "AM", "USB", "LSB", "CW", "DSB"}
LIMIT = 5000
lock = threading.Lock()


def load():
    try:
        with open(FILE, encoding="utf-8") as f:
            return json.load(f)
    except FileNotFoundError:
        return {"v": 0, "items": []}


def store(d):
    d["v"] += 1
    d["items"].sort(key=lambda i: i["f"])
    with open(FILE + ".tmp", "w", encoding="utf-8") as f:
        json.dump(d, f, ensure_ascii=False, indent=1)
        f.flush()
        os.fsync(f.fileno())
    if os.path.exists(FILE):
        os.replace(FILE, FILE + ".bak")
    os.replace(FILE + ".tmp", FILE)


def text(v, n):
    if not isinstance(v, str):
        raise ValueError("text expected")
    return re.sub(r"\s+", " ", re.sub(r"[\x00-\x1f\x7f]", " ", v)).strip()[:n]


def number(v, lo, hi):
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v) or not lo <= v <= hi:
        raise ValueError("number out of range")
    return round(v)


def clean(i):
    name, mode, heard = text(i.get("name"), 60), i.get("mode"), i.get("heard") or ""
    if not name or mode not in MODES or not re.fullmatch(r"(\d{4}-\d\d-\d\d)?", heard):
        raise ValueError("bad entry")
    uid = i.get("id") or secrets.token_hex(6)
    if not re.fullmatch(r"[\w-]{1,24}", uid):
        raise ValueError("bad id")
    return {"id": uid, "f": number(i.get("f"), 500e3, 1766e6), "name": name, "group": text(i.get("group") or "", 40),
            "note": text(i.get("note") or "", 500), "mode": mode, "bw": number(i.get("bw"), 100, 230e3),
            "step": number(i.get("step"), 1, 1e6), "heard": heard}


def as_csv(items):
    out = io.StringIO()
    w = csv.writer(out, delimiter=";")  # what a Polish Excel expects
    w.writerow(["Częstotliwość MHz", "Nazwa", "Grupa", "Opis", "Tryb", "Filtr Hz", "Krok Hz", "Ostatnio słyszane"])
    safe = lambda s: "'" + s if s[:1] in ("=", "+", "-", "@") else s  # a spreadsheet must not run it
    for i in items:
        w.writerow([f"{i['f'] / 1e6:.6f}".replace(".", ","), safe(i["name"]), safe(i["group"]), safe(i["note"]), i["mode"], i["bw"], i["step"], i["heard"]])
    return ("\ufeff" + out.getvalue()).encode()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 20

    def log_message(self, *a):
        pass

    def reply(self, code, body, kind="application/json; charset=utf-8", name=None):
        if not isinstance(body, bytes):
            body = json.dumps(body, ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        if name:
            self.send_header("Content-Disposition", f'attachment; filename="{name}"')
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        with lock:
            d = load()
        day = time.strftime("%Y-%m-%d")
        if self.path == "/map":
            self.reply(200, d)
        elif self.path == "/map.csv":
            self.reply(200, as_csv(d["items"]), "text/csv; charset=utf-8", f"mapa-czestotliwosci-{day}.csv")
        elif self.path == "/map.json":
            self.reply(200, json.dumps(d["items"], ensure_ascii=False, indent=1).encode(), name=f"mapa-czestotliwosci-{day}.json")
        else:
            self.reply(404, {"error": "not found"})

    def do_POST(self):
        self.close_connection = True
        # Only JSON: a form on a foreign page cannot send that without the browser asking first.
        if self.path != "/map" or self.headers.get_content_type() != "application/json":
            return self.reply(415, {"error": "json only"})
        try:
            n = int(self.headers.get("Content-Length", ""))
            if not 0 < n <= 3000000:
                raise ValueError("size")
            q = json.loads(self.rfile.read(n))
            if n > 20000 and q["op"] != "import":
                raise ValueError("size")
            with lock:
                d = load()
                if q["op"] == "put":
                    i = clean(q["item"])
                    rest = [k for k in d["items"] if k["id"] != i["id"]]
                    if len(rest) >= LIMIT:
                        raise ValueError("full")
                    d["items"] = rest + [i]
                elif q["op"] == "del":
                    d["items"] = [k for k in d["items"] if k["id"] != q["id"]]
                elif q["op"] == "import":
                    if not isinstance(q["items"], list):
                        raise ValueError("list expected")
                    # When somebody else heard it says nothing about here; ids are ours to give.
                    fresh = [clean({**i, "id": None, "heard": ""}) for i in q["items"]]
                    have = {(k["f"], k["name"]) for k in d["items"]}
                    for i in fresh:
                        if (i["f"], i["name"]) not in have:
                            have.add((i["f"], i["name"]))
                            d["items"].append(i)
                    if len(d["items"]) > LIMIT:
                        raise ValueError("full")
                else:
                    raise ValueError("op")
                store(d)
            self.reply(200, d)
        except (ValueError, KeyError, TypeError, AttributeError) as e:
            self.reply(400, {"error": str(e)})


if __name__ == "__main__":
    ThreadingHTTPServer.request_queue_size = 64   # by default only 5 may wait, more are thrown out
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
