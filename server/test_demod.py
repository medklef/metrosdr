"""Objective test of every demodulator, run on the Pi: python3 test_demod.py

Synthesises an IQ recording holding one known signal per mode, plays it through the real
server (--file) and measures the audio that comes back over the WebSocket.
"""
import base64
import ctypes
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time

import numpy as np

FS, SECS, C0, PORT = 2048000, 2, 100e6, 9101
HERE = os.path.dirname(os.path.abspath(__file__))


def synth(path):
    n = FS * SECS
    t = np.arange(n) / FS
    tone = lambda f: np.sin(2 * np.pi * f * t)
    fm = lambda audio, dev: np.exp(2j * np.pi * dev * np.cumsum(audio) / FS)
    at = lambda f: np.exp(2j * np.pi * f * t)
    rng = np.random.default_rng(1)
    left, right = tone(1000), tone(2500)
    comp = 0.45 * (left + right) + 0.45 * (left - right) * tone(38000) + 0.1 * tone(19000)
    x = 0.12 * fm(comp, 75000) * at(300000)
    x += 0.05 * fm(tone(1000), 2500) * at(-200000)
    x += 0.05 * fm(tone(700), 2500) * at(-187500)          # equally strong neighbour channel
    x += 0.05 * (1 + 0.6 * tone(800)) * at(-500000)
    x += 0.03 * at(601200) + 0.03 * at(648500) + 0.03 * at(-700000)
    x += 0.002 * (rng.standard_normal(n) + 1j * rng.standard_normal(n))
    out = np.empty(2 * n)
    out[0::2], out[1::2] = x.real, x.imag
    np.clip(np.round(out * 127.5 + 127.5), 0, 255).astype(np.uint8).tofile(path)


class Ws:
    def __init__(self, port, origin=None):
        self.s = socket.create_connection(("127.0.0.1", port), 5)
        key = base64.b64encode(os.urandom(16)).decode()
        o = f"Origin: {origin}\r\n" if origin else ""
        self.s.sendall(f"GET /ws HTTP/1.1\r\nHost: x\r\n{o}Upgrade: websocket\r\nSec-WebSocket-Key: {key}\r\n\r\n".encode())
        head = b""
        while not head.endswith(b"\r\n\r\n"):
            head += self.s.recv(1)
        self.status = int(head.split()[1])

    def read(self, n):
        b = b""
        while len(b) < n:
            k = self.s.recv(n - len(b))
            if not k:
                raise EOFError
            b += k
        return b

    def send(self, text):
        d, m = text.encode(), os.urandom(4)
        self.s.sendall(bytes([0x81, 0x80 | len(d)]) + m + bytes(c ^ m[i & 3] for i, c in enumerate(d)))

    def recv(self):
        a, n = self.read(2)
        if n == 126:
            n = struct.unpack(">H", self.read(2))[0]
        elif n == 127:
            n = struct.unpack(">Q", self.read(8))[0]
        return a & 15, self.read(n)


STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
        118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
        1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
        6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


class Opus:
    """Stereo 48 kHz decoder, the way the browser uses it."""
    def __init__(self):
        self.lib = ctypes.CDLL("libopus.so.0")
        self.lib.opus_decoder_create.restype = ctypes.c_void_p
        self.dec = ctypes.c_void_p(self.lib.opus_decoder_create(48000, 2, None))

    def decode(self, d):
        out = (ctypes.c_int16 * 11520)()
        n = self.lib.opus_decode(self.dec, d, len(d), out, 5760, 0)
        assert n > 0, n
        return np.frombuffer(out, np.int16)[:2 * n].reshape(-1, 2).T / 32768


OPUS = Opus()


def decode_audio(p):
    if p[0] == 4:
        n, rate = struct.unpack("<HI", p[2:8])
        return 48000, np.zeros((2, n * 48000 // rate)) if p[1] & 16 else OPUS.decode(p[8:])
    ch, (n, rate) = p[1] & 15, struct.unpack("<HI", p[2:8])
    if p[1] & 16:
        return rate, np.zeros((ch, n))
    out, pos = np.empty((ch, n)), 8 + 4 * ch
    for k in range(ch):
        pred, idx = struct.unpack("<hB", p[8 + 4 * k:11 + 4 * k])
        for i in range(n):
            b = p[pos + i // 2]
            c = b >> 4 if i & 1 else b & 15
            s = STEP[idx]
            v = (s >> 3) + (s if c & 4 else 0) + (s >> 1 if c & 2 else 0) + (s >> 2 if c & 1 else 0)
            pred = max(-32768, min(32767, pred - v if c & 8 else pred + v))
            idx = max(0, min(88, idx + INDEX[c & 7]))
            out[k, i] = pred / 32768
        pos += n // 2
    return rate, out


def listen(ws, cmds, secs=1.0, settle=1.2):
    for c in cmds:
        ws.send(c)
    end, chunks, rate, meter = time.time() + settle, [], 0, None
    while time.time() < end:
        ws.recv()
    end += secs
    while time.time() < end:
        op, p = ws.recv()
        if op == 2 and p[0] in (2, 4):
            rate, a = decode_audio(p)
            chunks.append(a)
        elif op == 2 and p[0] == 3:
            meter = (p[1], struct.unpack("<f", p[4:8])[0])
    ch = min(c.shape[0] for c in chunks)
    return rate, np.concatenate([c[:ch] for c in chunks], axis=1), meter


def tone_snr(x, rate, f):
    """Level of the wanted tone against everything else, in dB."""
    w = np.abs(np.fft.rfft((x - x.mean()) * np.hanning(len(x)))) ** 2
    fr = np.fft.rfftfreq(len(x), 1 / rate)
    sel = abs(fr - f) < 15
    return 10 * np.log10(w[sel].sum() / (w[~sel].sum() + 1e-20)), fr[w.argmax()]


def stereo_test(ws, codec, check):
    rate, a, meter = listen(ws, [f"opus {int(codec == 'Opus')}", "mode WFM 200000", f"tune {C0 + 300000:.0f}"], settle=2.0)
    check(f"WFM stereo wykryte ({codec})", a.shape[0] == 2 and meter[0] & 4, f"kanaly {a.shape[0]}, {rate} Hz")
    for side, x, f, other in (("lewy", a[0], 1000, 2500), ("prawy", a[-1], 2500, 1000)):
        snr, peak = tone_snr(x, rate, f)
        w = np.abs(np.fft.rfft(x * np.hanning(len(x))))
        fr = np.fft.rfftfreq(len(x), 1 / rate)
        sep = 20 * np.log10(w[abs(fr - f) < 15].max() / w[abs(fr - other) < 15].max())
        check(f"WFM {side} ({codec})", snr > 25 and sep > 25 and abs(peak - f) < 3,
              f"ton {peak:.0f} Hz, czystosc {snr:.1f} dB, separacja {sep:.1f} dB")


def main():
    path = os.path.join(tempfile.gettempdir(), "metrosdr_test.u8")
    synth(path)
    srv = subprocess.Popen([HERE + "/metrosdr", "--port", str(PORT), "--file", path, "--center", str(C0)])
    bad = 0

    def check(name, ok, info):
        nonlocal bad
        bad += not ok
        print(("OK   " if ok else "BLAD ") + name + "  " + info, flush=True)

    try:
        for _ in range(100):
            try:
                ws = Ws(PORT)
                break
            except OSError:
                time.sleep(0.2)
        ws.send("audio 1")
        for name, off, mode, bw, f, need in [
            ("NFM", -200000, "NFM", 12500, 1000, 25), ("AM", -500000, "AM", 8000, 800, 25),
            ("USB", 600000, "USB", 2700, 1200, 25), ("LSB", 650000, "LSB", 2700, 1500, 25),
            ("CW", -700000, "CW", 500, 700, 25), ("DSB/AM obok", -500037, "AM", 8000, 800, 25),
        ]:
            rate, a, meter = listen(ws, [f"mode {mode} {bw}", f"tune {C0 + off:.0f}"])
            snr, peak = tone_snr(a[0], rate, f)
            check(name, snr > need and abs(peak - f) < 3,
                  f"ton {peak:.0f} Hz (ma byc {f}), czystosc {snr:.1f} dB, szczyt {abs(a).max():.2f}, {meter[1]:.1f} dB nad szumem")
        for codec in ("ADPCM", "Opus"):
            stereo_test(ws, codec, check)
        rate, a, meter = listen(ws, ["mode NFM 12500", f"tune {C0 - 200000:.0f}"])
        snr, peak = tone_snr(a[0], rate, 1000)
        check("NFM przez Opus", snr > 25, f"czystosc {snr:.1f} dB")
        ws.send("opus 0")
        rate, a, meter = listen(ws, ["mode WFM 200000", f"tune {C0 + 300000:.0f}"], settle=2.0)
        rate, a, _ = listen(ws, ["stereo 0"])
        check("WFM mono", a.shape[0] == 1, f"kanaly {a.shape[0]}")
        # Audio must arrive in real time, without gaps or drift
        rate, a, _ = listen(ws, [], secs=3, settle=0)
        check("Ciaglosc dzwieku", abs(a.shape[1] / rate - 3) < 0.1, f"{a.shape[1] / rate:.2f} s z 3 s")
        rate, a, m = listen(ws, ["mode NFM 12500", f"tune {C0 + 100000:.0f}", "sql 10"])
        check("Squelch zamkniety na pustym kanale", abs(a).max() == 0, f"szczyt {abs(a).max():.3f}")
        rate, a, m = listen(ws, [f"tune {C0 - 200000:.0f}"])
        check("Squelch otwarty na sygnale", abs(a).max() > 0.1, f"szczyt {abs(a).max():.3f}")
        rate, a, m = listen(ws, [f"tune {C0 + 5e6:.0f}"])
        check("Poza pasmem: cisza i znacznik", abs(a).max() == 0 and m[0] & 2, str(m))

        # Spectrum: the CW carrier (0.03 = -30.5 dBFS) must show up at the right place and level
        ws.send(f"view {C0 - 700000:.0f} 64000 1024 1")
        for _ in range(60):
            op, p = ws.recv()
            if op == 2 and p[0] == 1 and struct.unpack("<d", p[12:20])[0] == 64000:
                break
        b = np.frombuffer(p[20:], np.uint8)
        start, = struct.unpack("<d", p[4:12])
        f, lvl = start + (b.argmax() + 0.5) * 62.5, b.max() / 2 - 120
        check("Widmo", abs(f - (C0 - 700000)) < 70 and abs(lvl + 30.5) < 1.5, f"nosna {f - C0:.0f} Hz, {lvl} dBFS, tlo {np.median(b) / 2 - 120} dBFS")

        for junk in ("tune nan", "tune 1e999", "tune", "bw -5", "view x", "view 1 2 999999 0", "mode XYZ", "gain abc", "gain 99999", "center -1", ""):
            ws.send(junk)
        ws.send("ping 42")
        while True:
            op, p = ws.recv()
            if op == 1 and json.loads(p)["t"] == "pong":
                break
        check("Bledne komendy nie psuja serwera", True, "")
        check("Obca strona odrzucona", Ws(PORT, "https://evil.example").status == 403, "")
        others = [Ws(PORT) for _ in range(8)]
        check("Limit polaczen", [o.status for o in others].count(101) == 7 and others[-1].status == 503, str([o.status for o in others]))
        for o in others[:7]:
            o.send("audio 1"); o.send("mode WFM 200000"); o.send(f"tune {C0 + 300000:.0f}")
        time.sleep(1)
        tick = lambda: sum(map(int, open(f"/proc/{srv.pid}/stat").read().rsplit(")", 1)[1].split()[11:13])) / os.sysconf("SC_CLK_TCK")
        c0 = tick(); time.sleep(3); many = (tick() - c0) / 3
        for o in others[:7]:
            o.s.close()
        time.sleep(1)
        c0 = tick(); time.sleep(3); one = (tick() - c0) / 3
        check("Obciazenie", many < 2, f"1 sluchacz {one * 100:.0f}% rdzenia, 8 sluchaczy {many * 100:.0f}% (z 400%)")
        check("Serwer zyje", srv.poll() is None, "")
    finally:
        srv.kill()
        os.remove(path)
    sys.exit(bool(bad))


if __name__ == "__main__":
    main()
