// Jitter buffer and resampler. The dongle and the sound card run on different clocks, so the
// playback speed is trimmed by up to 0.5 % to keep the buffer at its target length.
const TAPS = 16, PHASES = 256;

class Player extends AudioWorkletProcessor {
  constructor() {
    super();
    this.size = 1 << 18;
    this.buf = [new Float32Array(this.size), new Float32Array(this.size)];
    this.rate = 0;
    this.target = 0.18;
    this.reset();
    this.port.onmessage = (e) => this.add(e.data);
  }
  reset() { this.w = 0; this.r = 0; this.playing = false; this.fade = 0; this.starved = 0; }
  setRate(rate) {
    this.rate = rate;
    this.reset();
    const cut = Math.min(1, sampleRate / rate) * 0.92;
    this.table = new Float32Array((PHASES + 1) * TAPS);
    for (let p = 0; p <= PHASES; p++) {
      let sum = 0;
      for (let i = 0; i < TAPS; i++) {
        const t = i - TAPS / 2 + 1 - p / PHASES, x = Math.PI * t * cut;
        const win = 0.42 + 0.5 * Math.cos(2 * Math.PI * t / TAPS) + 0.08 * Math.cos(4 * Math.PI * t / TAPS);
        sum += this.table[p * TAPS + i] = (x === 0 ? 1 : Math.sin(x) / x) * win;
      }
      for (let i = 0; i < TAPS; i++) this.table[p * TAPS + i] /= sum;
    }
  }
  add(m) {
    if (m.flush) { this.reset(); return; }
    if (m.rate !== this.rate) this.setRate(m.rate);
    const n = m.n, mask = this.size - 1, [L, R] = this.buf;
    for (let i = 0; i < n; i++) {
      L[(this.w + i) & mask] = m.l ? m.l[i] : 0;
      R[(this.w + i) & mask] = m.r ? m.r[i] : m.l ? m.l[i] : 0;
    }
    this.w += n;
    const extra = this.w - this.r - (this.target + 0.3) * this.rate;
    if (extra > 0) { this.r = this.w - this.target * this.rate; this.fade = 0; }  // far behind: jump to live
  }
  process(_, [out]) {
    const oL = out[0], oR = out[1] || out[0], n = oL.length;
    if (!this.rate) return true;
    let have = this.w - this.r;
    if (!this.playing) {
      if (have < this.target * this.rate) return true;
      this.playing = true;
      this.fade = 0;
    }
    const err = have / this.rate - this.target;
    const step = this.rate / sampleRate * (1 + Math.max(-0.005, Math.min(0.005, err * 0.03)));
    const mask = this.size - 1, [L, R] = this.buf, T = this.table;
    for (let k = 0; k < n; k++) {
      if (this.w - this.r < TAPS) {  // ran dry: wait for a refill with a slightly longer buffer
        this.playing = false;
        if (this.starved++ && this.target < 0.8) this.target += 0.06;
        break;
      }
      const base = Math.floor(this.r), p = Math.round((this.r - base) * PHASES) * TAPS;
      let a = 0, b = 0;
      for (let i = 0; i < TAPS; i++) {
        const c = T[p + i], j = (base + i) & mask;
        a += L[j] * c; b += R[j] * c;
      }
      if (this.fade < 1) { this.fade = Math.min(1, this.fade + 0.004); a *= this.fade; b *= this.fade; }
      oL[k] = a; oR[k] = b;
      this.r += step;
    }
    if (currentTime - (this.said || 0) > 1) {
      this.said = currentTime;
      this.port.postMessage({ buffer: (this.w - this.r) / this.rate, target: this.target, starved: this.starved });
    }
    return true;
  }
}
registerProcessor("player", Player);
