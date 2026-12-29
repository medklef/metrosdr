"""Weather charts sent by radio fax: 120 lines a minute, black 1500 Hz, white 2300 Hz (as an USB receiver hears it).

Feed it raw 16 kHz sound; every finished picture comes back as (seconds since its start, rows of grey bytes).
A transmission: 300 Hz flicker for some seconds, half a minute of phasing lines, the picture, 450 Hz flicker.
"""
import struct
import zlib

import numpy as np

RATE, DEC = 16000, 4
FR = RATE // DEC                # 4000 samples of brightness a second
LINE, WIDTH = FR // 2, 1810     # half a second a line
PHASING = 20
FIR = np.sinc((np.arange(65) - 32) * 1400 / RATE) * np.hamming(65)
FIR /= FIR.sum()
WEIGHT = np.array([0.5, 1, 0.5])
SMOOTH = len(WEIGHT)


class Fax:
    def __init__(self):
        self.tail, self.pos, self.hist = np.zeros(64, complex), 0, np.zeros(SMOOTH, complex)
        self.grey = np.zeros(0)       # brightness not yet used, 0 black .. 1 white
        self.on, self.lines, self.phase, self.good, self.stop = False, [], None, 0, 0
        self.start = 0
        self.cut = self.edge = 0      # where the paper begins in a line, as the phasing lines say
        self.recent = []              # the last lines, to find the phasing lines when the flicker was lost in noise

    def _demod(self, pcm):
        n = np.arange(self.pos, self.pos + len(pcm))
        self.pos += len(pcm)
        z = np.concatenate([self.tail, pcm * np.exp(-2j * np.pi * 1900 / RATE * n)])
        self.tail = z[-64:]
        y = np.convolve(z, FIR, "valid")[::DEC]
        # Where the signal dips the angle is only noise, so neighbours are averaged with their strength as weight.
        c = np.concatenate([self.hist, y])
        self.hist = c[-SMOOTH:]
        c = np.convolve(c[1:] * np.conj(c[:-1]), WEIGHT, "valid")
        return np.clip(np.angle(c) * FR / (2 * np.pi) / 800 + 0.5, 0, 1)

    @staticmethod
    def _flicker(x):
        """Share of the 300 and 450 Hz flicker in half a second of brightness."""
        x = x - x.mean()
        p = np.abs(np.fft.rfft(x * np.hanning(len(x)))) ** 2
        s = p[4:].sum() + 1e-9 if x.std() > 0.15 else 1e9
        k = len(x) / FR
        return [p[int(f * k) - 2:int(f * k) + 3].sum() / s for f in (300, 450)]

    def _phasing(self):
        """Ten seconds of lines laid on one another: black all over but for one white pulse of 25 ms?"""
        if len(self.recent) < PHASING:
            return False
        y = np.mean(self.recent, 0)
        y = np.convolve(np.concatenate([y, y[:99]]), np.ones(100) / 100, "valid")
        k = y.argmax()
        rest = np.delete(y, np.arange(k - 130, k + 130) % LINE)
        self.edge = k + 50
        return y[k] - rest.mean() > 0.3 and rest.mean() < 0.45 and y[k] - rest.mean() > 5 * np.ptp(rest) / 2

    def feed(self, pcm):
        """pcm: float array, a multiple of 4 samples long. Returns a finished picture or None."""
        self.grey = np.concatenate([self.grey, self._demod(pcm)])
        done = None
        while len(self.grey) >= LINE:
            x, self.grey = self.grey[:LINE], self.grey[LINE:]
            a, b = self._flicker(x)
            if a > 0.35:
                self.start += 1
                if self.start == 3:         # a second and a half of it: here comes a picture
                    done = done or self._finish()
                    self.on, self.lines, self.stop, self.cut = True, [], 0, 0
                continue
            self.start = 0
            self.recent = self.recent[-(PHASING - 1):] + [x]
            if (not self.on or len(self.lines) > 240) and self._phasing():
                done = done or self._finish(PHASING)
                self.on, self.lines, self.stop, self.cut = True, self.recent, 0, self.edge
                self.recent = []
                continue
            if not self.on:
                continue
            self.stop = self.stop + 1 if b > 0.35 else 0
            self.lines.append(x)
            if self.stop >= 3 or len(self.lines) > 120 * 25:
                self.lines = self.lines[:-self.stop or None]
                done = self._finish()
        return done

    def seconds(self):
        return len(self.lines) / 2 if self.on else 0

    def _finish(self, drop=0):
        lines, self.on, self.lines = self.lines[:-drop or None], False, []
        if len(lines) < 120:                # under a minute: noise, or the signal was lost at once
            return None
        m = np.array(lines)
        # Phasing lines are all one colour but for a short pulse, which marks the edge of the paper.
        votes = []
        for x in m[:70]:
            white = x.mean() > 0.5
            y = np.convolve(np.concatenate([x, x[:50]]), np.ones(50) / 50, "valid")[:LINE]   # the pulse lasts 25 ms
            k = y.argmin() if white else y.argmax()
            rest = np.delete(x, np.arange(k - 60, k + 110) % LINE)
            if abs(y[k] - x.mean()) > 0.45 and (rest.mean() > 0.85 or rest.mean() < 0.15):
                votes.append(k)
        cut = self.cut % LINE
        if len(votes) >= 8:
            v = np.exp(2j * np.pi * np.array(votes) / LINE)
            edge = np.angle(v.mean()) / (2 * np.pi) * LINE + 25
            if abs(v.mean()) > 0.8:
                cut = int(round(edge)) % LINE
        flat = m.reshape(-1)[cut:]
        flat = flat[:len(flat) // LINE * LINE]
        # Average onto the pixels, then two lines are kept as they are: 1810 pixels a line.
        at = (np.arange(WIDTH) + 0.5) * LINE / WIDTH - 0.5
        rows = flat.reshape(-1, LINE)
        k = np.clip(at.astype(int), 0, LINE - 2)
        rows = rows[:, k] * (1 - (at - k)) + rows[:, k + 1] * (at - k)
        first = 0
        while first < min(64, len(rows) - 1) and (rows[first].mean() > 0.82 or rows[first].mean() < 0.18):
            first += 1                      # leave the phasing lines out
        return len(lines) / 2, (np.clip((rows[max(0, first - 2):] - 0.1) / 0.8, 0, 1) * 255).astype(np.uint8)


def contrast(rows):
    """How much of a drawing it is: 1 = clean black and white, 0 = noise all over."""
    return float(np.mean((rows < 50) | (rows > 205)))


def png(rows):
    chunk = lambda k, d: struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d))
    h, w = rows.shape
    raw = b"".join(b"\0" + r.tobytes() for r in rows)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")


def test():
    """A made-up chart through noise: python3 fax.py OUT.png [noise]"""
    import sys
    rng, noise = np.random.default_rng(1), float(sys.argv[2]) if len(sys.argv) > 2 else 0.3
    y, x = np.mgrid[0:300, 0:WIDTH]
    img = 1.0 - ((np.hypot(x - 900, (y - 150) * 3) % 90 < 6) | (x < 12) | (x > WIDTH - 12) | (y % 100 < 2))
    img[100:200, 200:500] = (x[100:200, 200:500] // 30 % 2)
    line = lambda r: r[np.minimum((np.arange(LINE) * WIDTH / LINE).astype(int), WIDTH - 1)]
    t = np.arange(FR * 5) / FR
    ph = np.ones(LINE); ph[:100] = 0
    g = np.concatenate([np.zeros(3000), (np.sin(2 * np.pi * 300 * t) > 0) * 1.0, np.tile(ph, 60), np.concatenate([line(r) for r in img]), (np.sin(2 * np.pi * 450 * t) > 0) * 1.0, np.zeros(9000)])
    f = np.repeat(1500 + 800 * g, DEC)
    s = np.sin(2 * np.pi * np.cumsum(f) / RATE) + noise * rng.standard_normal(len(f)) * 2
    fax, got = Fax(), []
    s = s[1237:]
    for i in range(0, len(s) - 320, 320):
        r = fax.feed(s[i:i + 320])
        if r:
            got.append(r)
    print(len(got), [(q[0], q[1].shape, round(contrast(q[1]), 2)) for q in got])
    q = got[0][1][-300:]
    e = np.abs(q[:, :1810] / 255.0 - img[:len(q)]).mean()
    print("sredni blad jasnosci", round(e, 3))
    open(sys.argv[1], "wb").write(png(got[0][1]))
    # noise alone must give nothing
    fax = Fax(); n = [fax.feed(rng.standard_normal(320)) for _ in range(50 * 90)]
    print("sam szum:", sum(r is not None for r in n))


if __name__ == "__main__":
    test()
