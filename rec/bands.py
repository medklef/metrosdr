"""How far short waves carry right now: how many signals every band holds, a look every quarter of an hour.
Self-test: python3 bands.py"""
import json
import os
import time

import numpy as np

EVERY = float(os.environ.get("BANDS_EVERY", 900))   # s
# where the receiver stands: [(name, from, to), ...]
LOOKS = [
    (3.62e6, [("80 m", 3.5e6, 3.8e6), ("75 m", 3.9e6, 4.0e6)]),
    (5.45e6, [("60 m", 4.75e6, 5.06e6), ("49 m", 5.9e6, 6.2e6)]),
    (7.58e6, [("40 m", 7.0e6, 7.2e6), ("41 m", 7.2e6, 7.45e6)]),
    (9.98e6, [("31 m", 9.4e6, 9.9e6), ("30 m", 10.1e6, 10.15e6)]),
    (12.5e6, [("25 m", 11.6e6, 12.1e6)]),
    (14.46e6, [("22 m", 13.57e6, 13.87e6), ("20 m", 14.0e6, 14.35e6), ("19 m", 15.1e6, 15.35e6)]),
    (18.2e6, [("16 m", 17.48e6, 17.9e6), ("17 m", 18.068e6, 18.168e6)]),
    (21.7e6, [("15 m", 21.0e6, 21.45e6), ("13 m", 21.45e6, 21.68e6)]),
    (27.2e6, [("11 m (CB)", 26.96e6, 27.17e6)]),
    (28.6e6, [("10 m", 28.0e6, 28.5e6)]),
]


def count(s, start, span, a, b):
    """Signals between a and b in an averaged spectrum (dB): peaks that stand out from what surrounds them."""
    n, bw = len(s), span / len(s)
    i, j = max(0, int((a - start) / bw)), min(n, int((b - start) / bw))
    base = np.array([np.percentile(s[max(0, k - 60):k + 60], 25) for k in range(i, j)])
    left, got = s[i:j] - base, []
    while len(left):
        k = int(left.argmax())
        if left[k] < 9:
            break
        got.append(float(left[k]))
        left[max(0, k - 4):k + 5] = 0
    return len(got), round(max(got, default=0))


class Bands:
    def __init__(self, folder):
        self.file, self.log, self.last, self.at, self.sum, self.n = folder + "/bands.json", {}, 0, -1, None, 0
        try:
            with open(self.file) as f:
                self.log = json.load(f)       # {"2026-12-29 03": {"80 m": [looks, signals in all, strongest]}}
        except (OSError, ValueError):
            pass

    def due(self):
        return time.time() - self.last > EVERY

    def begin(self):
        self.at, self.sum, self.n = 0, None, 0
        return LOOKS[0][0]

    def look(self, s, start, span):
        """Takes one spectrum in dB. Returns the next centre, 0 at the end, None to stay."""
        p = 10 ** (np.asarray(s) / 10)
        self.sum, self.n = p if self.sum is None else self.sum + p, self.n + 1
        if self.n < 8:
            return None
        h, mean = self.log.setdefault(time.strftime("%Y-%m-%d %H"), {}), 10 * np.log10(self.sum / self.n)
        for name, a, b in LOOKS[self.at][1]:
            c, top = count(mean, start, span, a, b)
            e = h.setdefault(name, [0, 0, 0])
            e[0], e[1], e[2] = e[0] + 1, e[1] + c, max(e[2], top)
        self.at, self.sum, self.n = self.at + 1, None, 0
        if self.at < len(LOOKS):
            return LOOKS[self.at][0]
        self.at, self.last = -1, time.time()
        for k in sorted(self.log)[:-24 * 8]:
            del self.log[k]
        with open(self.file + ".tmp", "w") as f:
            json.dump(self.log, f)
        os.replace(self.file + ".tmp", self.file)
        return 0


if __name__ == "__main__":
    g, S, N = np.random.default_rng(1), 1.9e6, 2048
    s = -80 + g.normal(0, 0.7, N) + 5 * np.sin(np.arange(N) / 200)
    f0 = 7.58e6 - S / 2
    for k in range(7):
        s[int((7.21e6 + k * 30e3 - f0) / S * N)] += 25
    print(count(s, f0, S, 7.2e6, 7.45e6), count(s, f0, S, 7.0e6, 7.2e6))
    assert count(s, f0, S, 7.2e6, 7.45e6)[0] == 7 and count(s, f0, S, 7.0e6, 7.2e6)[0] == 0
    for c, bs in LOOKS:
        for name, a, b in bs:
            assert c - 0.95e6 <= a and b <= c + 0.95e6 and not a - 5e3 < c < b + 5e3 or name in ("80 m",), name
    print("OK")
