"""Test of signal detection and automatic tuning, run on the Pi: python3 test_detect.py

Plays a made-up 80 m band: two people talking on LSB, one Morse station, and steady carriers of the
kind power supplies produce, which must NOT be reported.
"""
import json
import os
import struct
import subprocess
import sys
import tempfile
import time

import numpy as np
from test_demod import FS, HERE, Ws

PORT, C0, SECS = 9102, 3.7e6, 4
TALK = {3650000: 0.02, 3712400: 0.006}
MORSE = 3520000
CARRIERS = [3680000, 3755300, 3530000]


def synth(path):
    n = FS * SECS
    rng = np.random.default_rng(3)
    spec = np.fft.fft(0.0015 * (rng.standard_normal(n) + 1j * rng.standard_normal(n)))
    t = np.arange(n) / FS
    x = np.fft.ifft(spec)
    f = np.fft.fftfreq(n, 1 / FS)
    for k, (carrier, amp) in enumerate(TALK.items()):
        # speech-like: 300-2700 Hz falling with pitch, syllables 4 times a second, pauses
        s = np.zeros(n, complex)
        sel = (f < -300) & (f > -2700)
        s[sel] = (rng.standard_normal(sel.sum()) + 1j * rng.standard_normal(sel.sum())) * (-f[sel] / 300) ** -0.7
        v = np.fft.ifft(s)
        env = np.clip(np.sin(2 * np.pi * 4 * t + k) + 0.4, 0, 1) * (np.sin(2 * np.pi * t / SECS * 2 + k) > -0.6)
        x += v / np.abs(v).std() * amp * env * np.exp(2j * np.pi * (carrier - C0) * t)
    key = np.repeat(np.tile([1, 0, 1, 1, 1, 0, 1, 0, 0, 0], 7), int(FS * 0.06))[:n]
    x += 0.01 * key * np.exp(2j * np.pi * (MORSE - C0) * t)
    for c in CARRIERS:
        x += 0.01 * np.exp(2j * np.pi * (c - C0) * t)
    out = np.empty(2 * n)
    out[0::2], out[1::2] = x.real, x.imag
    np.clip(np.round(out * 127.5 + 127.5), 0, 255).astype(np.uint8).tofile(path)


def main():
    path = os.path.join(tempfile.gettempdir(), "metrosdr_detect.u8")
    synth(path)
    srv = subprocess.Popen([HERE + "/metrosdr", "--port", str(PORT), "--file", path, "--center", str(C0)], stderr=subprocess.DEVNULL)
    bad = 0

    def check(name, ok, info=""):
        nonlocal bad
        bad += not ok
        print(("OK   " if ok else "BLAD ") + name + "  " + str(info), flush=True)

    def wait_json(kind, secs):
        end, last = time.time() + secs, None
        while time.time() < end:
            op, p = ws.recv()
            if op == 1:
                m = json.loads(p)
                if m["t"] == kind:
                    last = m
                    if kind != "signals":
                        return m
        return last

    try:
        for _ in range(100):
            try:
                ws = Ws(PORT)
                break
            except OSError:
                time.sleep(0.2)
        ws.send("mode LSB 2700")
        ws.send("tune 3600000")
        ws.send("watch 7 2 3500000 3570000 CW 500 100 0 3600000 3800000 LSB 2700 100 0")
        m = wait_json("signals", 9)
        got = {(f, mode) for f, mode, snr, age in m["list"]}
        print("     lista:", m["list"])
        for f in TALK:
            near = [g for g, mode in got if mode == "LSB" and abs(g - f) <= 200]
            check(f"Rozmowa na {f / 1e6:.4f}", len(near) == 1, near)
        check("Telegrafia", any(mode == "CW" and abs(g - MORSE) <= 30 for g, mode in got))
        check("Same nosne pominiete, nic zbednego", len(got) == 3, f"{len(got)} pozycji")
        for off in (-1500, -600, 900):
            ws.send(f"autotune {off + 5000} {3650000 + off} 3000 100 0")
            m = wait_json("tuned", 3)
            check(f"Dostrojenie z {off:+d} Hz", m and abs(m["f"] - 3650000) <= 200, m)
        ws.send("autotune 9 3780000 3000 100 0")
        m = wait_json("tuned", 3)
        check("Pusto: brak dostrojenia", m and m["f"] == 0, m)
        for junk in ("watch", "watch 1 5", "watch 1 1 5 1 LSB 1 1 1", "watch 1 1 0 1e30 LSB 1 1 1", "watch 1 1 1 2 XXX 1 1 1", "autotune 1 2", "autotune 1 1 1 0 0", "scan 0", "scan"):
            ws.send(junk)
        ws.send("ping 1")
        check("Bledne komendy", wait_json("pong", 3) and srv.poll() is None)
        tick = lambda: sum(map(int, open(f"/proc/{srv.pid}/stat").read().rsplit(")", 1)[1].split()[11:13])) / os.sysconf("SC_CLK_TCK")
        a = tick(); time.sleep(3); check("Obciazenie", tick() - a < 3, f"{(tick() - a) / 3 * 100:.0f}% rdzenia")
    finally:
        srv.kill()
        os.remove(path)
    sys.exit(bool(bad))


main()
