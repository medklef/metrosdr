"""Morse decoder test, run on the Pi: python3 test_cw.py
Four stations with known text, different speeds, strengths and sloppy timing, two of them close together."""
import difflib
import json
import os
import subprocess
import sys
import tempfile
import time

import numpy as np
from test_demod import FS, HERE, Ws

PORT, C0, SECS = 9103, 3.7e6, 24
M = dict(zip("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/?=", ".- -... -.-. -.. . ..-. --. .... .. .--- -.- .-.. -- -. --- .--. --.- .-. ... - ..- ...- .-- -..- -.-- --.. ----- .---- ..--- ...-- ....- ..... -.... --... ---.. ----. -..-. ..--.. -...-".split()))
#        offset, wpm, amplitude, timing error, text        (noise in 500 Hz is about -73 dBFS, the weakest station is 7 dB above it)
STATIONS = [(-180000, 20, 0.004, 0.0, "CQ CQ DE SP5ABC SP5ABC PSE K "), (-175300, 28, 0.0015, 0.08, "DL1XYZ DE OK2QRP UR RST 599 599 = "),
            (-175150, 16, 0.0015, 0.12, "CQ TEST DE SM7KLM "), (-160000, 24, 0.0005, 0.05, "NAME IS JAN QTH WARSZAWA HW? ")]


def synth(path):
    rng = np.random.default_rng(5)
    keys = []
    for off, wpm, amp, err, text in STATIONS:
        dot, k = 1.2 / wpm, []
        while sum(d for _, d in k) < SECS:
            for ch in text:
                if ch == " ":
                    k.append((0, 4 * dot)); continue
                for e in M[ch]:
                    k.append((1, dot * (1 if e == "." else 3) * (1 + err * rng.standard_normal())))
                    k.append((0, dot * (1 + err * rng.standard_normal())))
                k.append((0, 2 * dot))
        edges = np.cumsum([d for _, d in k]); keys.append((off, amp, edges, np.array([v for v, _ in k])))
    with open(path, "wb") as f:
        for s in range(SECS):
            t = s + np.arange(FS) / FS
            x = 0.01 * (rng.standard_normal(FS) + 1j * rng.standard_normal(FS)).astype(np.complex64)
            for off, amp, edges, val in keys:
                x += (amp * val[np.minimum(np.searchsorted(edges, t), len(val) - 1)] * np.exp(2j * np.pi * off * (t - s))).astype(np.complex64)
            o = np.empty(2 * FS, np.float32); o[0::2], o[1::2] = x.real, x.imag
            np.clip(np.round(o * 127.5 + 127.5), 0, 255).astype(np.uint8).tofile(f)


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(tempfile.gettempdir(), "metrosdr_cw.u8")
    if not os.path.exists(path):
        synth(path)
    if "--synth" in sys.argv:
        return
    srv = subprocess.Popen([HERE + "/metrosdr", "--port", str(PORT), "--file", path, "--center", str(C0)], stderr=subprocess.DEVNULL)
    bad = 0
    try:
        for _ in range(100):
            try:
                ws = Ws(PORT); break
            except OSError:
                time.sleep(0.2)
        ws.send("watch 1 1 3500000 3570000 CW 500 10 0"); ws.send("decode 1")
        end, last = time.time() + 21, {}
        while time.time() < end:
            op, p = ws.recv()
            if op == 1:
                m = json.loads(p)
                if m["t"] == "cw":
                    last = {f: (w, t) for f, w, t in m["list"]}
        for off, wpm, amp, err, text in STATIONS:
            f = C0 + off
            got = min(last, key=lambda g: abs(g - f), default=0)
            w, t = last.get(got, (0, ""))
            if abs(got - f) > 60:
                w, t = 0, ""
            body = t[6:-1]  # the first letters may start in the middle of a word
            ref = text * 12
            score = max((difflib.SequenceMatcher(None, body, ref[i:i + len(body)], autojunk=False).ratio() for i in range(len(text))), default=0) if body else 0
            ok = score > (0.93 if amp > 0.001 else 0.75)
            bad += not ok
            print(("OK   " if ok else "BLAD ") + f"{f / 1e3:.2f} kHz, {wpm} slow/min: odczytano {w}, zgodnosc {score * 100:.0f}%  |{t[-60:]}|")
        extra = [g for g in last if min(abs(g - C0 - s[0]) for s in STATIONS) > 60]
        print("nadmiarowe:", extra)
    finally:
        srv.kill()
    sys.exit(bool(bad))


main()
