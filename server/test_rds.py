"""RDS against made-up stations. On a PC: python3 test_rds.py --synth FILE; on the Pi: python3 test_rds.py FILE"""
import json, os, subprocess, sys, time
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
FS, SECS, C0, B = 2048000, 8, 100e6, 256000
# offset, name, text, RDS deviation (kHz), noise, stereo sound
ST = [(-800e3, "RADIO 1", "Teraz gramy: \"Test\" - Zażółć"[:40], 3.0, 0.0), (-400e3, "RADIO 2", "Wiadomosci o kazdej godzinie, pogoda i sport w naszym radiu 24h!", 2.0, 0.0),
      (0, "TROJKA", "Slaba stacja", 3.0, 0.065), (400e3, "", "", 0, 0), (800e3, "BLISKO", "Stacja lekko odstrojona", 3.0, 0.03)]
EBU = {"ć": 0xFB, "ż": 0x7A, "ł": 0x6C, "ó": 0x86}


def crc(d):
    w = d << 10
    for i in range(25, 9, -1):
        if w >> i & 1: w ^= 0x5B9 << (i - 10)
    return w & 1023


def bits(pi, ps, rt, n):
    enc = lambda t, k: bytes(EBU.get(c, ord(c)) for c in t).ljust(k)
    ps, r = enc(ps, 8), enc(rt, 0) + (b"\r" if len(rt) < 64 else b""); r = r.ljust(-(-len(r) // 4) * 4)
    g, k, m = [], 0, 0
    while len(g) * 104 < n:
        if len(g) % 2 == 0: g.append((pi, 10 << 5 | k, 0xE0E0, ps[2 * k] << 8 | ps[2 * k + 1])); k = (k + 1) % 4
        else: q = r[4 * m:4 * m + 4]; g.append((pi, 2 << 12 | 10 << 5 | m, q[0] << 8 | q[1], q[2] << 8 | q[3])); m = (m + 1) % (len(r) // 4)
    o = []
    for b in g:
        for d, off in zip(b, (0x0FC, 0x198, 0x168, 0x1B4)): w = d << 10 | crc(d) ^ off; o += [w >> i & 1 for i in range(25, -1, -1)]
    return np.array(o[:n])


def synth(path):
    rng = np.random.default_rng(3); n = SECS * B; t = np.arange(n) / B; N = SECS * FS
    x = np.zeros(N, np.complex64); tt = np.arange(N) / FS
    G = np.zeros(N, np.complex64)
    for j, (f, ps, rt, dev, noise) in enumerate(ST):
        pilot = 2 * np.pi * (19000 + 0.4 * j) * t + j
        au = lambda s: np.convolve(rng.standard_normal(n), np.hanning(25) / 4, "same") * 0.12 * s
        m, d = au(1), au(0.7); mpx = (m + d * np.sin(2 * pilot)) + 0.09 * np.sin(pilot)
        if dev:
            ph = pilot / (2 * np.pi) / 16 + 0.3 * j; k = ph.astype(int); b = bits(0x3200 + j, ps, rt, k[-1] + 1)
            dif = np.cumsum(b) & 1; fr = ph - k
            mpx += dev / 75 * (2 * dif[k] - 1) * np.sin(2 * np.pi * fr) * np.sin(3 * pilot + 0.7 * j)
        y = 0.1 * np.exp(2j * np.pi * 75000 * np.cumsum(mpx) / B)
        if noise: y = y + noise * 0.1 * (rng.standard_normal(n) + 1j * rng.standard_normal(n)) * 3
        Y = np.fft.fft(y) * N / n; kk = np.fft.fftfreq(n, 1 / n).astype(int)
        G[(kk + int((f + (5000 if ps == "BLISKO" else 0)) * SECS)) % N] += Y.astype(np.complex64)
    x = np.fft.ifft(G).astype(np.complex64)
    x += 0.004 * (rng.standard_normal(N) + 1j * rng.standard_normal(N)).astype(np.complex64)
    o = np.empty(2 * N, np.float32); o[0::2], o[1::2] = x.real, x.imag
    np.clip(np.round(o * 127.5 + 127.5), 0, 255).astype(np.uint8).tofile(path)


def main():
    from test_demod import Ws
    state = "/tmp/wr_rds"; subprocess.run(["cp", "/var/lib/metrosdr/state.fftw", state + ".fftw"])
    srv = subprocess.Popen([HERE + "/metrosdr", "--port", "9230", "--file", sys.argv[1], "--state", state, "--center", str(C0)], stderr=subprocess.DEVNULL); bad = 0
    try:
        for _ in range(100):
            try: Ws(9230).s.close(); break
            except OSError: time.sleep(.2)
        ws = [Ws(9230) for _ in ST]; got = [{} for _ in ST]; first = [{} for _ in ST]; t0 = time.time()
        for w, s in zip(ws, ST):
            for m in ("mode WFM 200000", f"tune {C0 + s[0]:.0f}", "opus 1", "audio 1", "view 0 0 0 0"): w.send(m)
        while time.time() - t0 < 22:
            for w, g, fi in zip(ws, got, first):
                op, p = w.recv()
                if op == 1:
                    j = json.loads(p)
                    if j["t"] == "rds":
                        g.update(j)
                        for k in ("ps", "rt"):
                            if j[k]: fi.setdefault(k, round(time.time() - t0, 1))
        for i, (s, g, fi) in enumerate(zip(ST, got, first)):
            want = s[2].replace("ż", "z").replace("ł", "l").replace("Z", "Z")
            ok = (g.get("ps"), g.get("rt"), g.get("pi")) == (s[1], want, f"{0x3200 + i:04X}") if s[3] else not g
            bad += not ok; print("OK  " if ok else "BLAD", s[1] or "bez RDS", g, "po s:", fi)
        # another station: the old name must not stay
        ws[0].send(f"tune {C0 + ST[1][0]:.0f}"); t0 = time.time(); g = []
        while time.time() - t0 < 6:
            op, p = ws[0].recv()
            if op == 1 and json.loads(p)["t"] == "rds": g.append(json.loads(p))
        ok = g and g[-1]["ps"] == "RADIO 2" and all(x["ps"] != "RADIO 1" for x in g if x["f"] == C0 + ST[1][0]); bad += not ok; print("OK  " if ok else "BLAD", "Zmiana stacji", len(g))
        t = lambda: sum(map(int, open(f"/proc/{srv.pid}/stat").read().rsplit(")", 1)[1].split()[11:13])) / 100
    finally: srv.kill(); subprocess.run(["rm", "-f", state, state + ".fftw"])
    sys.exit(bool(bad))


if __name__ == "__main__": synth(sys.argv[2]) if sys.argv[1] == "--synth" else main()
