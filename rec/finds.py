"""Signals the scanner notices that nobody has put on the map yet. Self-test: python3 finds.py"""
import json
import os
import time

import numpy as np

ENOUGH = int(os.environ.get("FIND_LOOKS", 12))   # visits to a range before anything is said about it


def title(f):
    a, b = f"{f / 1e6:.4f}".split(".")
    return a + "," + (b[:3] if b[3] == "0" else b)


class Finds:
    def __init__(self, folder):
        self.file, self.items, self.now = folder + "/finds.json", {}, {}
        try:
            with open(self.file) as f:
                self.items = {int(k): v for k, v in json.load(f).items()}
        except (OSError, ValueError):
            pass

    def save(self):
        if len(self.items) > 500:  # forget what was heard least, but never what somebody hid
            for k in sorted((k for k, v in self.items.items() if not v.get("hid")), key=lambda k: (self.items[k]["n"], self.items[k]["last"]))[:len(self.items) - 400]:
                del self.items[k]
        with open(self.file + ".tmp", "w") as f:
            json.dump(self.items, f)
        os.replace(self.file + ".tmp", self.file)

    def look(self, s, start, span, centre, known):
        """One spectrum in dB. known: frequencies on the map."""
        n, bw = len(s), span / len(s)
        cut = np.arange(0, n + 1, 64)
        base = np.interp(np.arange(n), (cut[:-1] + cut[1:]) / 2, [np.percentile(s[a:b], 30) for a, b in zip(cut, cut[1:])])
        over, left = s - base, s - base
        left = left.copy()
        for _ in range(30):
            k = int(left.argmax())
            if left[k] < 13:
                break
            floor, a, b = max(over[k] - 20, 5), k, k
            while a > 0 and k - a < 40 and over[max(0, a - 3):a].max() > floor:
                a -= 1
            while b < n - 1 and b - k < 40 and over[b + 1:b + 4].max() > floor:
                b += 1
            pad = int(13e3 / bw)
            left[max(0, a - pad):b + pad + 1] = 0
            near = over[max(0, k - int(100e3 / bw)):k + int(100e3 / bw)].max()
            if (b - a) * bw > 22e3 or over[k] < near - 40:
                continue                        # too wide for a voice, or the dirt of a strong neighbour
            w = 10 ** (s[a:b + 1] / 10)
            f = start + (np.arange(a, b + 1) * w).sum() / w.sum() * bw + bw / 2
            step = 25000 / 3 if 118e6 < f < 137e6 else 12500
            f = round(round(f / step) * step)
            if abs(f - centre) < 15e3 or abs(f - centre) > 0.9e6 or any(abs(f - m) < 11e3 for m in known):
                continue
            f = next((o for o in self.now if abs(o - f) < 9e3), None) or next((o for o in self.items if abs(o - f) < 9e3), f)
            c, db = self.now.get(f, (0, 0))
            self.now[f] = (c + 1, max(db, float(over[k])))

    def leave(self, centre):
        """The scanner goes on: count this visit."""
        t = round(time.time())
        for f, (c, db) in self.now.items():
            if c >= 3:
                e = self.items.setdefault(f, {"n": 0, "looks": 0, "first": t, "db": 0})
                e["n"] += 1
                e["last"], e["db"] = t, round(max(e["db"], db))
        for f, e in self.items.items():
            e["looks"] += 15e3 <= abs(f - centre) <= 0.9e6
        self.now = {}

    def list(self, known):
        """[(frequency, entry, steady?)], what is on the map by now or hidden left out."""
        return [(f, e, e["n"] > 0.6 * e["looks"]) for f, e in sorted(self.items.items(), key=lambda i: -i[1]["last"])
                if not e.get("hid") and e["looks"] >= ENOUGH and e["n"] >= 2 and not any(abs(f - m) < 6e3 for m in known)]

    def channels(self, known):
        """Those worth recording, to find out who it is."""
        return [{"f": f, "name": "Nieznany " + title(f), "group": "Spoza mapy", "mode": "AM" if 118e6 < f < 137e6 else "NFM",
                 "bw": 6000 if 118e6 < f < 137e6 else 12500, "step": 8333 if 118e6 < f < 137e6 else 12500}
                for f, e, steady in self.list(known) if not steady][:40]


if __name__ == "__main__":
    import tempfile
    g, d = np.random.default_rng(1), tempfile.mkdtemp()
    q, C, S, N = Finds(d), 150e6, 1.9e6, 2048
    def sig(s, f, db, wide):
        k = (np.arange(N) + 0.5) * S / N + C - S / 2
        return np.maximum(s, -70 + db - 3 * ((k - f) / wide * 2) ** 2 * 3)
    for v in range(60):
        for _ in range(6):
            s = -70 + g.normal(0, 1.5, N) + 4 * np.sin(np.arange(N) / 300)
            if v % 10 == 3: s = sig(s, 150.4125e6, 30, 9000)      # a voice now and then
            if v % 20 == 5: s = sig(s, 149.5e6, 25, 9000)         # known
            s = sig(s, 150.8e6, 20, 2000)                         # endless carrier
            if v % 6 == 1: s = sig(s, 149.7e6, 40, 60000)         # wide
            if v % 9 == 2 and _ == 0: s = sig(s, 150.65e6, 30, 9000)  # a click
            q.look(s, C - S / 2, S, C, [149.5e6])
        q.leave(C)
    q.save(); q = Finds(d); got = [(f, e["n"], e["looks"], st) for f, e, st in q.list([149.5e6])]
    print(got)
    assert [(f, n, st) for f, n, _, st in sorted(got)] == [(150412500, 6, False), (150800000, 60, True)], "BLAD"
    print("OK", q.channels([149.5e6]))
