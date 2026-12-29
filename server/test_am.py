"""AM through a fading carrier: test_am.py [server binary]. A 1 kHz tone must stay a 1 kHz tone."""
import os, shutil, subprocess, sys, time
import numpy as np
from test_demod import Ws, listen
H, FS, S = os.path.dirname(os.path.abspath(__file__)), 2048000, 4
N = FS * S; t = np.arange(N) / FS; rng = np.random.default_rng(3)
fade = 1 - 0.85 * (0.5 - 0.5 * np.cos(2 * np.pi * t / 2)) ** 3          # the carrier alone sinks to 15 % every 2 s
CH = [("czyste", -300e3, 1.0, 0, 0.5), ("zanik nosnej", -100e3, fade, 0, 0.5), ("zle dostrojenie 120 Hz", 100e3, 1.0, 120, 0.5), ("przemodulowane", 300e3, 0.5, 0, 0.7), ("slabe", 420e3, 1.0, 40, 0.5)]
x = 0.012 * (rng.standard_normal(N) + 1j * rng.standard_normal(N))
for n, f, c, off, m in CH: x += (0.012 if n == "slabe" else 0.1) * (c + m * np.sin(2 * np.pi * 1000 * t)) * np.exp(2j * np.pi * (((f + off) * t) % 1))
o = np.empty(2 * N, np.uint8); o[::2] = np.clip(x.real * 127 + 127.5, 0, 255); o[1::2] = np.clip(x.imag * 127 + 127.5, 0, 255); o.tofile("/tmp/wr_am.u8"); del x, t
shutil.copy("/var/lib/metrosdr/state.fftw", "/tmp/wr_am.fftw")
srv = subprocess.Popen([sys.argv[1] if len(sys.argv) > 1 else H + "/metrosdr", "--port", "9210", "--file", "/tmp/wr_am.u8", "--state", "/tmp/wr_am", "--center", "6000000"], stderr=subprocess.DEVNULL)
try:
    time.sleep(2.5)
    for n, f, *_ in CH:
        w = Ws(9210); w.send("clean 0 0 0 0"); w.send("audio 1"); w.send("opus 0"); r = listen(w, ["mode AM 9000", f"tune {6e6 + f:.0f}"], secs=4.2, settle=2.5); rate, a = r[0], r[1]; w.s.close()
        a = np.asarray(a, float); a = a[0] if a.ndim == 2 and a.shape[0] < 3 else a[:, 0] if a.ndim == 2 else a
        out = []
        for k in range(0, len(a) - rate // 4, rate // 4):                 # quarter-second pieces: the worst one matters
            q = a[k:k + rate // 4]; P = abs(np.fft.rfft(q * np.hanning(len(q)))) ** 2; b = 1000 * len(q) // rate; s = P[b - 3:b + 4].sum(); out.append(10 * np.log10(s / (P[20:].sum() - s + 1e-9)))
        print(f"{n:26s} czystosc tonu: srednio {np.mean(out):5.1f} dB, najgorsza chwila {min(out):5.1f} dB")
finally: srv.kill(); os.remove("/tmp/wr_am.u8"); os.remove("/tmp/wr_am.fftw")
