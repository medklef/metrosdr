"""The scanner: while nobody listens, it goes round the map's voice channels and records what is said.

  GET  /rec   settings, state and the list of recordings (the files themselves are served by nginx)
  POST /rec   {"op": "on", "on": bool}  {"op": "group", "name": "...", "on": bool}
              {"op": "keep", "id": "...", "on": bool}  {"op": "del", "id": "..."}
              {"op": "hide", "f": hertz}  a signal off the map that is of no interest
              {"op": "timer", "f", "mode", "bw", "step", "name", "from": time, "secs": 60-10800, "daily": bool}  {"op": "untimer", "id": "..."}

Data: DIR/index.json and DIR/<id>.opus. Above LIMIT bytes the oldest recordings go, except the kept ones.
Usage: rec.py [DIR] [HTTP port] [radio port] [map file] [limit in bytes]
"""
import base64
import ctypes
import json
import os
import re
import select
import shutil
import socket
import struct
import sys
import threading
import time
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np

import bands
import fax
import finds

arg = lambda n, d: sys.argv[n] if len(sys.argv) > n else d
DIR, PORT, RADIO = arg(1, "/var/lib/metrosdr/rec"), int(arg(2, 9111)), int(arg(3, 9100))
MAP, LIMIT = arg(4, "/var/lib/metrosdr/map.json"), int(arg(5, 2000000000))
GRACE = float(os.environ.get("GRACE", 20))   # seconds without listeners before scanning starts
SPAN, BINS = 1.9e6, 2048
LOOK, HANG = 1.2, 6.0     # s: on a silent range; after the last word, for an answer
LONGEST = 600             # s: one recording
START, SQL = 11, 5        # dB: a signal begins; the receiver's own squelch while recording

lock = threading.RLock()
index = {"on": True, "skip": [], "items": []}
state = {"s": "start", "what": ""}
carry = None              # bands.Bands: how far short waves carry
found = None              # finds.Finds: signals that are not on the map
watch = {}                # "2026-12-29 03" -> minutes of that hour spent scanning: silence only means something then


# ---------------------------------------------------------------- files

def store():
    with open(DIR + "/index.tmp", "w", encoding="utf-8") as f:
        json.dump(index, f, ensure_ascii=False)
        f.flush()
        os.fsync(f.fileno())
    os.replace(DIR + "/index.tmp", DIR + "/index.json")


def load():
    os.makedirs(DIR, exist_ok=True)
    try:
        with open(DIR + "/index.json", encoding="utf-8") as f:
            index.update(json.load(f))
    except FileNotFoundError:
        pass
    try:
        with open(DIR + "/watch.json") as f:
            watch.update(json.load(f))
    except (OSError, ValueError):
        pass
    global found, carry
    found, carry = finds.Finds(DIR), bands.Bands(DIR)
    index["items"] = [i for i in index["items"] if os.path.exists(path(i["id"]))]
    known = {os.path.basename(path(i["id"])) for i in index["items"]}
    for n in os.listdir(DIR):  # half-written at a power cut
        if n.endswith((".opus", ".png")) and n not in known:
            os.remove(f"{DIR}/{n}")


def watched(minutes):
    h = time.strftime("%Y-%m-%d %H")
    with lock:
        watch[h] = round(min(60, watch.get(h, 0) + minutes), 1)
        for k in sorted(watch)[:-24 * 31]:
            del watch[k]
        with open(DIR + "/watch.tmp", "w") as f:
            json.dump(watch, f)
        os.replace(DIR + "/watch.tmp", DIR + "/watch.json")


def path(uid):
    return f"{DIR}/{uid}" + (".png" if uid.endswith("-fax") else ".opus")


def used():
    return sum(i["size"] for i in index["items"])


def drop(i):
    index["items"].remove(i)
    try:
        os.remove(path(i["id"]))
    except FileNotFoundError:
        pass


def make_room(size):
    """Deletes the oldest recordings until `size` more bytes fit. False: only kept ones are left."""
    total = used()
    for i in sorted(index["items"], key=lambda i: i["t"]):
        if total + size <= LIMIT:
            break
        if not i["keep"]:
            total -= i["size"]
            drop(i)
    return total + size <= LIMIT and shutil.disk_usage(DIR).free > size + 500e6


# ---------------------------------------------------------------- sound

opus = ctypes.CDLL("libopus.so.0")
opus.opus_decoder_create.restype = opus.opus_encoder_create.restype = ctypes.c_void_p
opus.opus_decoder_create.argtypes = [ctypes.c_int32, ctypes.c_int, ctypes.c_void_p]
opus.opus_encoder_create.argtypes = [ctypes.c_int32, ctypes.c_int, ctypes.c_int, ctypes.c_void_p]
opus.opus_decode.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32, ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
opus.opus_encode.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_int32]
opus.opus_decoder_destroy.argtypes = [ctypes.c_void_p]


def silent_packet():
    enc, pcm, out = opus.opus_encoder_create(16000, 1, 2048, None), (ctypes.c_int16 * 320)(), ctypes.create_string_buffer(1500)
    for _ in range(5):
        n = opus.opus_encode(enc, pcm, 320, out, 1500)
    return out.raw[:n]


SILENCE = silent_packet()


def levels(packets):
    """Loudness of every 20 ms, in dB."""
    dec, pcm, r = opus.opus_decoder_create(16000, 1, None), np.zeros(1920, np.int16), []
    for p in packets:
        n = opus.opus_decode(dec, p, len(p), pcm.ctypes.data_as(ctypes.c_void_p), 1920, 0)
        r.append(10 * np.log10(np.mean((pcm[:n] / 32768.0) ** 2) + 1e-9) if n > 0 else -90)
    opus.opus_decoder_destroy(dec)
    return np.array(r)


def judge(packets):
    """"mowa" = speech, "inne" = something steady such as data or hum, None = nothing worth keeping."""
    e = levels(packets)
    loud = e[e > max(-42, e.max() - 35)] if len(e) else e
    if len(loud) < 40:
        return None  # a click or a bare carrier
    # Speech goes up and down with every syllable; compare neighbouring 100 ms, so that gaps between
    # transmissions do not count as syllables.
    m = np.array([e[i:i + 5].mean() for i in range(0, len(e) - 4, 5)])
    ok = (m[1:] > -45) & (m[:-1] > -45)
    if ok.sum() < 5:
        return None
    return "mowa" if np.abs(np.diff(m))[ok].mean() > 1.8 else "inne"


CRC = []
for _i in range(256):
    _r = _i << 24
    for _ in range(8):
        _r = (_r << 1 ^ 0x04C11DB7) & 0xFFFFFFFF if _r & 0x80000000 else _r << 1
    CRC.append(_r)


def ogg(packets):
    out, seq = bytearray(), 0

    def page(ps, granule, flags):
        nonlocal seq
        seg = b"".join(b"\xff" * (len(p) // 255) + bytes([len(p) % 255]) for p in ps)
        h = bytearray(struct.pack("<4sBBqIIIB", b"OggS", 0, flags, granule, 1, seq, 0, len(seg)) + seg + b"".join(ps))
        c = 0
        for b in h:
            c = (c << 8 & 0xFFFFFFFF) ^ CRC[c >> 24 ^ b]
        h[22:26] = struct.pack("<I", c)
        out.extend(h)
        seq += 1

    page([struct.pack("<8sBBHIhB", b"OpusHead", 1, 1, 312, 16000, 0, 0)], 0, 2)
    page([struct.pack("<8sI8sI", b"OpusTags", 8, b"metrosdr", 0)], 0, 0)
    for i in range(0, len(packets), 50):
        page(packets[i:i + 50], min(i + 50, len(packets)) * 960, 4 if i + 50 >= len(packets) else 0)
    return bytes(out)


# ---------------------------------------------------------------- weather charts

FAX = "Mapy pogodowe"      # shown among the groups
CHARTS = [(3855000, "Mapa pogody DWD (Hamburg)", 4 * 60 + 15, 4 * 60 + 45)]   # subcarrier, name, from-to in minutes UTC (a chart that has begun is finished)


def charts_due():
    t = time.gmtime()
    now = t.tm_hour * 60 + t.tm_min
    with lock:
        if FAX in index["skip"]:
            return None
    return next((c for c in CHARTS if c[2] <= now < c[3]), None)


def keep_chart(chart, secs, rows):
    clean = fax.contrast(rows)
    print(f"fax {chart[0]}: {secs:.0f} s, {len(rows)} lines, clean {clean:.2f}", flush=True)
    data, t = fax.png(rows), time.time() - secs
    with lock:
        if not make_room(len(data)):
            state["full"] = True
            return
        uid = time.strftime("%Y%m%d-%H%M%S-", time.localtime(t)) + f"{chart[0]}-fax"
        with open(path(uid), "wb") as f:
            f.write(data)
        index["items"].append({"id": uid, "t": round(t), "f": chart[0], "name": chart[1], "group": FAX, "mode": "USB", "bw": 2700, "step": 100,
                               "secs": round(secs), "db": 0, "size": len(data), "keep": False, "kind": "obraz"})
        store()


# ---------------------------------------------------------------- the radio

class Link:
    def __init__(self):
        self.s = socket.create_connection(("127.0.0.1", RADIO), 5)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(f"GET /robot HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nSec-WebSocket-Key: {key}\r\n\r\n".encode())
        self.buf = b""
        while b"\r\n\r\n" not in self.buf:
            self.fill()
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n")[0]:
            raise OSError("refused")
        self.rec = None

    def fill(self):
        d = self.s.recv(262144)
        if not d:
            raise OSError("closed")
        self.buf += d

    def send(self, text):
        d = text.encode()
        self.s.sendall(bytes([0x81, 0x80 | len(d)]) + b"\0\0\0\0" + d)

    def messages(self):
        self.fill()
        at = 0
        while len(self.buf) - at >= 2:
            op, n, h = self.buf[at] & 15, self.buf[at + 1], 2
            if n == 126:
                if len(self.buf) - at < 4:
                    break
                n, h = struct.unpack(">H", self.buf[at + 2:at + 4])[0], 4
            elif n == 127:
                raise OSError("frame")
            if len(self.buf) - at < h + n:
                break
            yield op, self.buf[at + h:at + h + n]
            at += h + n
        self.buf = self.buf[at:]


def ranges(channels):
    """Groups channels into pieces the receiver hears at once: [(centre, [channel, ...]), ...]"""
    out = []
    for c in sorted(channels, key=lambda c: c["f"]):
        if out and c["f"] - out[-1][0]["f"] < SPAN * 0.9:
            out[-1].append(c)
        else:
            out.append([c])
    r = []
    for cs in out:
        mid = (cs[0]["f"] + cs[-1]["f"]) / 2
        while any(abs(c["f"] - mid) < 15e3 for c in cs):
            mid += 5e3  # the very centre is where the receiver hears itself
        r.append((round(mid), cs))
    return r


class Recording:
    def __init__(self, ch, link, db):
        self.ch, self.link, self.db, self.packets = ch, link, db, []
        self.kind = None
        self.t, self.last, self.gap, self.checked, self.tone, self.digi = time.time(), time.time(), 0, False, 0, ""
        for q in (f"mode {ch['mode']} {ch['bw']}", f"tune {ch['f']}", "clean 0 0 0 0 1", "opus 1", f"sql {SQL}",
                  f"view {ch['f']} 12000 64 30", "audio 1"):
            link.send(q)
        link.rec = self

    def feed(self, p):
        if p[0] != 4:
            return
        if len(p) > 8:
            self.gap = 0
            self.packets.append(p[8:])
        else:
            self.gap += 1
            if self.gap <= 20 and self.packets:
                self.packets.append(SILENCE)  # a pause of at most 0.4 s between two transmissions

    def finish(self):
        self.link.rec = None
        try:
            self.link.send("audio 0")
        except OSError:
            pass
        while self.packets and self.packets[-1] is SILENCE:
            self.packets.pop()
        kind, now = judge(self.packets), time.time()
        if self.digi and kind:
            kind = "inne"
        self.kind = kind
        if not kind:
            return
        with lock:
            if kind == "inne":  # one sample of a data signal is enough
                if any(i["f"] == self.ch["f"] and i["kind"] == "inne" and now - i["t"] < 6 * 3600 for i in index["items"]):
                    return
                self.packets = self.packets[:1000]
            data = ogg(self.packets)
            if not make_room(len(data)):
                state["full"] = True
                return
            state["full"] = False
            uid = time.strftime("%Y%m%d-%H%M%S-", time.localtime(self.t)) + str(self.ch["f"])
            with open(path(uid), "wb") as f:
                f.write(data)
            index["items"].append({"id": uid, "t": round(self.t), "f": self.ch["f"], "name": self.ch["name"], "group": self.ch["group"],
                                   "mode": self.ch["mode"], "bw": self.ch["bw"], "step": self.ch["step"], "secs": round(len(self.packets) / 50, 1),
                                   "db": round(self.db), "size": len(data), "keep": False, "kind": kind, **({"tone": self.tone} if self.tone else {}), **({"digi": self.digi} if self.digi else {})})
            store()


def on_map():
    try:
        with open(MAP, encoding="utf-8") as f:
            return json.load(f)["items"]
    except (OSError, ValueError):
        return []


def channels(extra=True):
    items = on_map()
    if extra:
        with lock:
            items = items + found.channels([i["f"] for i in items])
    return [i for i in items if i["mode"] in ("NFM", "AM") and i["f"] > 26e6]


def scan():
    """One connection to the radio, until something breaks or the scanner is switched off."""
    main, spare, busy = Link(), [], {}      # busy: frequency -> Recording
    people, alone, plan, at, stuck, recent = 1, None, [], -1, {}, {}
    dull = {}                               # frequency -> (times without speech, left alone until)
    centre = arrived = quiet = ping = planned = 0
    noted, chart, paper, flink = time.time(), None, None, None
    chans, smooth, idx, names, held = [], None, None, [], 0

    def finish(f):
        r = busy.pop(f)
        r.finish()
        spare.append(r.link)
        # Three times in a row nothing but data: leave the channel alone for an hour, others may be talking.
        n = 0 if r.kind == "mowa" else dull.get(f, (0, 0))[0] + (r.kind == "inne")
        dull[f] = (n, time.time() + 3600 if n >= 3 else 0)

    def chart_end():
        nonlocal chart, paper, flink, centre
        q = paper._finish() if paper.on else None
        if q:
            keep_chart(chart, *q)
        flink.s.close()
        chart = paper = flink = None
        centre = 0

    def move():
        nonlocal at, centre, chans, arrived, smooth, quiet, plan, planned, names
        if centre and not held:
            with lock:
                found.leave(centre)
        if time.time() - planned > 30:  # the map or the settings may have changed
            with lock:
                skip = set(index["skip"])
            names = [i["f"] for i in on_map()]
            plan, planned = ranges([c for c in channels() if (c["group"] or "Inne") not in skip]), time.time()
        if not plan:
            state.update(s="empty", what="")
            return
        if carry.due():
            centre, chans, arrived, smooth = carry.begin(), [], time.time(), None
            quiet = arrived
            main.send(f"roam {centre:.0f}")
            main.send(f"view {centre:.0f} {SPAN:.0f} {BINS} 3")
            state.update(s="scan", what="")
            return
        # After a conversation look at its range every second time for two minutes: people call back.
        hot = [k for k, p in enumerate(plan) if time.time() - recent.get(p[0], 0) < 120 and p[0] != centre]
        if hot and chans and time.time() - recent.get(centre, 0) >= 120:
            k = hot[0]
        else:
            at = (at + 1) % len(plan)
            k = at
        centre, chans = plan[k]
        arrived = quiet = time.time()
        smooth = None
        main.send(f"roam {centre}")
        main.send(f"view {centre} {SPAN:.0f} {BINS} 3")
        state.update(s="scan", what="")

    def spectrum(p):
        nonlocal smooth, quiet, idx, centre, arrived
        start, span = struct.unpack("<dd", p[4:20])
        b = np.frombuffer(p, np.uint8, offset=20)
        now = time.time()
        if abs(start + span / 2 - centre) > 1 or len(b) != BINS or (b == 0).mean() > 0.2 or now - arrived < 0.3:
            return
        if carry.at >= 0:
            go = carry.look(b / 2.0, start, span)
            if go:
                centre, arrived = go, now
                main.send(f"roam {centre:.0f}")
                main.send(f"view {centre:.0f} {SPAN:.0f} {BINS} 3")
            elif go == 0:
                centre = 0
                move()
            smooth = 0
            return
        smooth = b / 2.0 if smooth is None else smooth + (b / 2.0 - smooth) * 0.5
        with lock:
            found.look(b / 2.0, start, span, centre, names)
        level = {}
        for c in chans:
            k = int((c["f"] - start) / span * BINS)
            w = max(2, int(min(c["bw"], 9000) * 0.45 / (span / BINS)))
            base = np.percentile(smooth[max(0, k - 80):k + 80], 30)
            level[c["f"]] = smooth[max(0, k - w):k + w + 1].max() - base
        for c in chans:
            f, db = c["f"], level[c["f"]]
            near = max([level[o["f"]] for o in chans if 0 < abs(o["f"] - f) < 13e3], default=0)
            on = db > (START if f not in busy else START - 4) and db > near - 15
            if not on:
                if now - stuck.get(f, now) > 5:
                    del stuck[f]       # silent again: listen to it next time
                elif f in stuck and f not in busy:
                    stuck[f] = min(stuck[f], now)
                continue
            if f in stuck:
                stuck[f] = now + 1     # still the same endless signal
                continue
            if f not in busy and now < dull.get(f, (0, 0))[1]:
                continue
            quiet = now
            recent[centre] = now
            if f in busy:
                busy[f].last, busy[f].db = now, max(busy[f].db, db)
            elif len(busy) < 4 and smooth is not None and now - arrived > 0.5:
                busy[f] = Recording(c, spare.pop() if spare else Link(), db)
                state.update(s="rec", what=c["name"])
        for f in list(busy):
            r = busy[f]
            empty = not r.checked and now - r.t > 20 and judge(r.packets) != "mowa"
            r.checked = r.checked or now - r.t > 20
            if empty or now - r.t > LONGEST:
                stuck[f] = now + 1
                finish(f)
            elif now - r.last > HANG:
                finish(f)
        if not chart and not held and not busy and now - arrived > LOOK and now - quiet > LOOK:
            move()

    try:
        while True:
            links = [main] + spare + ([flink] if flink else []) + [r.link for r in busy.values()]
            now = time.time()
            if now - noted > 120:
                if chans:
                    watched(2)
                    with lock:
                        found.save()
                noted = now
            if now - ping > 20:
                ping = now
                for k in links:
                    k.send("ping 1")
            ready = select.select([k.s for k in links], [], [], 1)[0]
            for k in links:
                if k.s not in ready:
                    continue
                for op, p in k.messages():
                    if op == 1 and k is main:
                        m = json.loads(p)
                        if m["t"] in ("hello", "state"):
                            people = m["clients"] + bool(m["scan"])
                    elif op == 2 and k is main and p[0] == 1 and not people:
                        spectrum(p)
                    elif op == 1 and k.rec and p.startswith(b'{"t":"tone"'):
                        k.rec.tone = json.loads(p)["hz"] or k.rec.tone
                    elif op == 1 and k.rec and p.startswith(b'{"t":"digi"'):
                        k.rec.digi = json.loads(p)["kind"] or k.rec.digi
                    elif op == 2 and k is flink and p[0] == 5:
                        q = paper.feed(np.frombuffer(p, np.int16, offset=4) / 32768)
                        if q:
                            keep_chart(chart, *q)
                        state.update(s="fax", what=chart[1] if paper.on else "")
                    elif op == 2 and k.rec:
                        k.rec.feed(p)
                    elif op == 8:
                        raise OSError("closed")
            with lock:
                on = index["on"]
            if people or not on:
                for f in list(busy):
                    finish(f)
                carry.at = -1
                if chart:
                    chart_end()
                if alone is not None:
                    main.send("roam 0")
                    main.send("view 97500000 12000 64 30")
                alone, centre, chans, held = None, 0, [], 0
                state.update(s="off" if not on else "wait", what="")
                if not on:
                    return
            elif alone is None:
                alone = now
                state.update(s="wait", what="")
            elif running:                                # a recording at a set time: the receiver stands still for it
                f = next(iter(list(running.values())), 0)
                if f and f != held:
                    for k in list(busy):
                        finish(k)
                    if chart:
                        chart_end()
                    carry.at, held, chans, centre = -1, f, [], f + 150000
                    main.send(f"roam {centre}")
                    main.send("view 97500000 12000 64 30")
                    state.update(s="timer", what="")
            elif held:
                held = centre = 0
            elif not chart and now - alone > GRACE and charts_due():
                for f in list(busy):
                    finish(f)
                chart, paper, flink, chans = charts_due(), fax.Fax(), Link(), []
                centre = chart[0] + 150000
                main.send(f"roam {centre}")
                main.send("view 97500000 12000 64 30")
                for q in ("mode USB 2700", f"tune {chart[0] - 1900}", "clean 0 0 0 0", "fine 0", "raw 1", "audio 1"):
                    flink.send(q)
                state.update(s="fax", what="")
            elif chart and not paper.on and not charts_due():
                chart_end()
            elif not centre and now - alone > GRACE:
                move()
                if not plan:
                    alone = now
            elif centre and not chart and now - arrived > 8 and smooth is None:
                raise OSError("no picture")
    finally:
        for f in list(busy):
            busy.pop(f).finish()
        if chart:
            chart_end()
        for k in [main] + spare:
            k.s.close()


def scanner():
    while True:
        with lock:
            on = index["on"]
        if on:
            try:
                scan()
            except OSError:
                state.update(s="lost", what="")
            except Exception:
                traceback.print_exc()
                state.update(s="lost", what="")
        else:
            state.update(s="off", what="")
        time.sleep(3)


# ---------------------------------------------------------------- recordings at a chosen time

running = {}              # timer id -> [frequency, message]
MODES = {"WFM": 200000, "NFM": 12500, "AM": 9000, "USB": 2700, "LSB": 2700, "CW": 500, "DSB": 9000}


def add_timer(q):
    f, secs, start, bw, step = int(q["f"]), int(q["secs"]), int(q["from"]), int(q["bw"]), int(q["step"])
    if q["mode"] not in MODES or not 5e5 <= f <= 1.766e9 or not 60 <= secs <= 10800 or not 100 <= bw <= 250000 or not 1 <= step <= 1000000:
        raise ValueError("timer")
    if not time.time() - secs < start < time.time() + 40 * 86400 or not isinstance(q["daily"], bool) or not isinstance(q["name"], str) or len(q["name"]) > 60:
        raise ValueError("timer")
    ts = index.setdefault("timers", [])
    if len(ts) >= 20:
        raise ValueError("too many")
    ts.append({"id": os.urandom(4).hex(), "f": f, "mode": q["mode"], "bw": bw, "step": step, "name": q["name"].strip(), "from": start, "secs": secs, "daily": q["daily"]})


def timers():
    while True:
        time.sleep(1)
        now = time.time()
        with lock:
            due = []
            for t in list(index.get("timers", [])):
                if t["id"] in running:
                    continue
                if now >= t["from"] + t["secs"]:       # over, or missed while the machine was off
                    if t["daily"]:
                        while now >= t["from"] + t["secs"]:
                            d = time.localtime(t["from"])
                            t["from"] = round(time.mktime((d.tm_year, d.tm_mon, d.tm_mday + 1, d.tm_hour, d.tm_min, d.tm_sec, 0, 0, -1)))
                    else:
                        index["timers"].remove(t)
                    store()
                elif now >= t["from"]:
                    due.append(dict(t))
                    running[t["id"]] = t["f"]
        for t in due:
            threading.Thread(target=record_timer, args=(t,), daemon=True).start()


def record_timer(t):
    packets, end, link, began = [], t["from"] + t["secs"], None, time.time()
    try:
        while time.time() < end and any(k["id"] == t["id"] for k in list(index.get("timers", []))):
            try:
                if not link:
                    link = Link()
                    for q in (f"mode {t['mode']} {t['bw']}", f"tune {t['f']}", "stereo 0", "clean 0 0 0 0 1", "opus 1", f"view {t['f']} 12000 64 30", "audio 1"):
                        link.send(q)
                    ping = time.time()
                    stand = 0
                if time.time() - ping > 20:
                    ping = time.time()
                    link.send("ping 1")
                if not index["on"] and time.time() - stand > 3:   # otherwise the scanner holds the receiver in place
                    stand = time.time()
                    link.send(f"roam {t['f'] + 150000}")
                if select.select([link.s], [], [], 1)[0]:
                    for op, p in link.messages():
                        if op == 2 and p[0] == 4 and len(p) > 8:
                            packets.append(p[8:])
                        elif op == 8:
                            raise OSError("closed")
            except OSError:
                link = None
                time.sleep(2)
        if link:
            link.s.close()
        if len(packets) < 50:
            print(f"timer {t['f']}: nothing received", flush=True)
            return
        data = ogg(packets)
        with lock:
            if not make_room(len(data)):
                state["full"] = True
                return
            uid = time.strftime("%Y%m%d-%H%M%S-", time.localtime(began)) + str(t["f"])
            while os.path.exists(path(uid)):
                began += 1
                uid = time.strftime("%Y%m%d-%H%M%S-", time.localtime(began)) + str(t["f"])
            with open(path(uid), "wb") as f:
                f.write(data)
            index["items"].append({"id": uid, "t": round(began), "f": t["f"], "name": t["name"] or f"{t['f'] / 1e6:.3f} MHz".replace(".", ","), "group": "Nastawione", "mode": t["mode"],
                                   "bw": t["bw"], "step": t["step"], "secs": round(len(packets) / 50, 1), "db": 0, "size": len(data), "keep": False, "kind": "mowa"})
            store()
    finally:
        with lock:
            for k in list(index.get("timers", [])):
                if k["id"] == t["id"] and not k["daily"]:
                    index["timers"].remove(k)
                    store()
        while time.time() < end:                       # a daily one must not start twice
            time.sleep(1)
        running.pop(t["id"], None)


# ---------------------------------------------------------------- the page

texts = {"at": None, "is": {}}   # what text.py has written down, read again when the file changes


def spoken():
    try:
        at = os.stat(DIR + "/texts.json").st_mtime_ns
        if at != texts["at"]:
            with open(DIR + "/texts.json", encoding="utf-8") as f:
                texts["is"] = json.load(f)
            texts["at"] = at
    except (OSError, ValueError):
        pass
    return texts["is"]


def overview():
    groups = {}
    for c in channels():
        groups[c["group"] or "Inne"] = groups.get(c["group"] or "Inne", 0) + 1
    groups[FAX] = len(CHARTS)
    names = [i["f"] for i in on_map()]
    said = spoken()
    with lock:
        news = [{"f": f, "n": e["n"], "looks": e["looks"], "first": e["first"], "last": e["last"], "db": e["db"], "steady": s} for f, e, s in found.list(names)][:60]
        return {"finds": news, "timers": [{**t, "running": t["id"] in running} for t in sorted(index.get("timers", []), key=lambda t: t["from"])], "on": index["on"], "state": state["s"], "what": state["what"], "full": state.get("full", False), "used": used(), "limit": LIMIT,
                "groups": [{"name": g, "n": n, "on": g not in index["skip"]} for g, n in sorted(groups.items())],
                "items": [{**i, "text": said[i["id"]]} if said.get(i["id"]) else i for n, i in enumerate(sorted(index["items"], key=lambda i: -i["t"])) if n < 3000 or i["keep"]], "count": len(index["items"]), "watch": dict(watch), "bands": {k: dict(v) for k, v in carry.log.items()}}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 20

    def log_message(self, *a):
        pass

    def reply(self, code, body):
        body = json.dumps(body, ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.reply(200, overview()) if self.path == "/rec" else self.reply(404, {"error": "not found"})

    def do_POST(self):
        self.close_connection = True
        # Only JSON: a form on a foreign page cannot send that without the browser asking first.
        if self.path != "/rec" or self.headers.get_content_type() != "application/json":
            return self.reply(415, {"error": "json only"})
        try:
            n = int(self.headers.get("Content-Length", ""))
            if not 0 < n <= 2000:
                raise ValueError("size")
            q = json.loads(self.rfile.read(n))
            with lock:
                if q["op"] in ("on", "group", "keep") and not isinstance(q["on"], bool):
                    raise ValueError("on")
                if q["op"] == "on":
                    index["on"] = q["on"]
                elif q["op"] == "group":
                    g = q["name"]
                    if not isinstance(g, str) or not 0 < len(g) <= 40:
                        raise ValueError("name")
                    index["skip"] = [s for s in index["skip"] if s != g] + ([] if q["on"] else [g])
                elif q["op"] in ("keep", "del"):
                    i = next((i for i in index["items"] if i["id"] == q["id"]), None)
                    if i and q["op"] == "del":
                        drop(i)
                    elif i:
                        i["keep"] = q["on"]
                elif q["op"] == "timer":
                    add_timer(q)
                elif q["op"] == "untimer":
                    index["timers"] = [t for t in index.get("timers", []) if t["id"] != q["id"]]
                elif q["op"] == "hide":
                    found.items[int(q["f"])]["hid"] = True
                    found.save()
                else:
                    raise ValueError("op")
                store()
            self.reply(200, overview())
        except (ValueError, KeyError, TypeError, AttributeError) as e:
            self.reply(400, {"error": str(e)})


if __name__ == "__main__":
    load()
    threading.Thread(target=scanner, daemon=True).start()
    threading.Thread(target=timers, daemon=True).start()
    ThreadingHTTPServer.request_queue_size = 64   # by default only 5 may wait, more are thrown out
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
