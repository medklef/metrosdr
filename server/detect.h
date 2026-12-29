// Finds transmissions in the spectrum: "who is on the air in this band", and fine tuning.
//
// A window as wide as one channel slides over the averaged spectrum. Peaks well above the local
// noise become candidates; each is then checked for looking like the wanted kind of signal
// (speech, keyed Morse, a modulated carrier...) because every receiver also hears steady
// carriers from power supplies and from itself, and nobody wants those in the list.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

struct Zone { double lo, hi; Mode mode; double bw, step, go; };
struct Found { double f; float snr; double left, right; };  // left/right: occupied range

struct Detector {
    static constexpr int SEG = 1024, NSEG = NS / SEG;
    static constexpr double HZ = double(FS) / NS;
    std::vector<float> fast, slow, low;   // ~0.2 s average, ~1 s average, recent minimum
    std::vector<double> sf, ss;           // running sums
    static constexpr int KHZ = 32;        // bins in a 1 kHz slot
    float m1[NS / KHZ], m2[NS / KHZ];     // mean power and mean square of every slot, ~1.5 s
    float floor_[NSEG], quiet = 0;
    double center = 0;
    int frames = 0;

    void reset(double c) { center = c; frames = 0; }

    void add(const std::vector<float>& P) {
        if (!frames) { fast.resize(NS); slow.resize(NS); low.resize(NS); }
        float a = std::max(0.25f, 1.f / (frames + 1)), b = std::max(0.04f, 1.f / (frames + 1));
        for (int i = 0; i < NS; i++) {
            float p = P[(i + NS / 2) & (NS - 1)];  // ascending frequency
            fast[i] += (p - (frames ? fast[i] : 0)) * a - (frames ? 0 : fast[i]);
            slow[i] += (p - (frames ? slow[i] : 0)) * b - (frames ? 0 : slow[i]);
            low[i] = frames ? std::min(p, low[i] * 1.05f) : p;
        }
        float d = std::max(0.02f, 1.f / (frames + 1));
        for (int k = 0; k < NS / KHZ; k++) {
            float v = 0;
            for (int i = k * KHZ; i < (k + 1) * KHZ; i++) v += P[(i + NS / 2) & (NS - 1)];
            if (!frames) m1[k] = m2[k] = 0;
            m1[k] += (v - m1[k]) * d;
            m2[k] += (v * v - m2[k]) * d;
        }
        frames++;
    }

    // Speech comes in syllables, so its power jumps about; the hum of a power supply is steady.
    // Noise alone gives about 0.06, speech well above 1 unless it is buried in noise.
    float restless(long a, long b) const {
        float top = 0;
        for (long k = std::max(0L, a / KHZ); k <= std::min(b / KHZ, long(NS / KHZ) - 1); k++)
            top = std::max(top, m2[k] / (m1[k] * m1[k] + 1e-30f) - 1);
        return top;
    }

    void prepare() {
        sf.resize(NS + 1); ss.resize(NS + 1);
        sf[0] = ss[0] = 0;
        for (int i = 0; i < NS; i++) { sf[i + 1] = sf[i] + fast[i]; ss[i + 1] = ss[i] + slow[i]; }
        float raw[NSEG];
        std::vector<float> t(SEG);
        for (int s = 0; s < NSEG; s++) {
            std::copy_n(slow.begin() + s * SEG, SEG, t.begin());
            std::nth_element(t.begin(), t.begin() + SEG / 4, t.end());
            raw[s] = t[SEG / 4] / 0.85f + 1e-16f;
        }
        for (int s = 0; s < NSEG; s++) {  // a busy segment borrows the noise level of its neighbours
            std::vector<float> n(raw + std::max(0, s - 3), raw + std::min(NSEG, s + 4));
            std::nth_element(n.begin(), n.begin() + n.size() / 2, n.end());
            floor_[s] = std::min(raw[s], n[n.size() / 2]);
        }
        std::sort(raw, raw + NSEG);
        quiet = raw[NSEG / 8];
    }

    double sum(const std::vector<double>& s, long a, long b) const {
        a = std::clamp(a, 0L, long(NS)); b = std::clamp(b, 0L, long(NS));
        return b > a ? s[b] - s[a] : 0;
    }
    double freq(double bin) const { return center + (bin - NS / 2) * HZ; }
    double bin(double f) const { return (f - center) / HZ + NS / 2; }

    static double raster(double f, const Zone& z, double tol, double fine) {
        if (z.step > 0) {
            double r = z.go + std::round((f - z.go) / z.step) * z.step;
            if (fabs(r - f) < z.step * tol) return r;
        }
        return std::round(f / fine) * fine;
    }

    // Speech has no carrier to lock on: find its low-pitch edge, which sits ~250 Hz from the dial frequency.
    bool speech_edge(long a, long w, bool usb, float noise, double& edge) const {
        long from = std::max(6L, a - w / 2), to = std::min(long(NS) - 40, a + w * 3 / 2);
        double top = 0;
        for (long i = from; i < to; i++) top = std::max(top, sum(ss, i - 4, i + 5) / 9);
        double thr = std::max(4.0 * noise, top / 200);
        for (long k = 0; k < to - from; k++) {
            long i = usb ? from + k : to - k;
            double near = sum(ss, i - 4, i + 5) / 9;
            double on = usb ? sum(ss, i, i + 12) : sum(ss, i - 12, i);
            if (near > thr && on / 12 > thr) { edge = i; return true; }
        }
        return false;
    }

    // strict: only things worth listing. Otherwise also accept bare carriers (used for fine tuning).
    std::vector<Found> find(const Zone& z, bool strict) const {
        std::vector<Found> out;
        if (frames < 3) return out;
        bool ssb = z.mode == USB || z.mode == LSB, fm = z.mode == NFM || z.mode == WFM;
        long w = std::max(8L, long((z.mode == CW ? 250 : z.mode == WFM ? 180000 : z.bw) / HZ));
        long lo = std::max(long(NS * 0.02), long(bin(z.lo)) - (z.mode == LSB ? w : w / 2));
        long hi = std::min(long(NS * 0.98), long(bin(z.hi)) + (z.mode == USB ? w : w / 2)) - w;
        if (hi <= lo) return out;
        float need = z.mode == WFM ? 10 : ssb ? 3 : z.mode == CW ? 4 : 4;

        std::vector<std::pair<float, long>> c;
        long st = std::max(1L, w / 16);
        auto noise_at = [&](long i) { return z.mode == WFM ? quiet : floor_[std::clamp(i / SEG, 0L, long(NSEG) - 1)]; };
        auto level = [&](long i) { return float(sum(sf, i, i + w) / (noise_at(i + w / 2) * w)); };
        float prev = 0, cur = level(lo);
        for (long i = lo; i <= hi; i += st) {  // local maxima only
            float next = i + st <= hi ? level(i + st) : 0;
            if (cur > need && cur >= prev && cur >= next) c.push_back({cur, i});
            prev = cur; cur = next;
        }
        std::sort(c.rbegin(), c.rend());
        std::vector<long> used;
        for (auto& [snr, a] : c) {
            if (std::any_of(used.begin(), used.end(), [&](long u) { return labs(u - a) < w * 0.85; })) continue;
            used.push_back(a);
            if (used.size() > 120) break;
            float noise = noise_at(a + w / 2);
            long pk = std::max_element(slow.begin() + a, slow.begin() + a + w) - slow.begin();
            double total = std::max(1e-20, sum(ss, a, a + w) - noise * w);
            double line = sum(ss, pk - 4, pk + 5) / total;  // share of the power in one thin line

            // Inside a wide hump of noise both sides are as loud as the middle.
            double in = sum(ss, a, a + w) / w, q = std::max(1L, w / 2);
            double side = std::min(sum(ss, a - w * 3 / 4, a - w * 3 / 4 + q), sum(ss, a + w * 5 / 4, a + w * 5 / 4 + q)) / q;
            if (in < side * 2 && z.mode != CW) continue;

            double f;
            if (fm) {
                double m = 0, p = 0;
                for (long i = a; i < a + w; i++) { double v = std::max(0.f, slow[i] - noise * 2); m += v * i; p += v; }
                if (p <= 0) continue;
                double mid = m / p;
                if (fabs(mid - (a + w / 2)) > w * 0.25) continue;  // only the skirt of a neighbour
                if (strict && line > (z.mode == WFM ? 0.5 : 0.85)) continue;
                f = z.mode == WFM ? raster(freq(mid), z, 0.51, 1000) : raster(freq(mid), z, 0.3, 500);
            } else if (ssb) {
                if (strict && (line > 0.6 || restless(a, a + w) < 0.3f)) continue;
                double e;
                if (!speech_edge(a, w, z.mode == USB, noise, e)) continue;
                f = freq(e) + (z.mode == USB ? -250 : 250);
            } else {
                double l = slow[pk - 1], m = slow[pk], r = slow[pk + 1];
                if (m < noise * (z.mode == CW ? 12 : 8)) continue;
                if (strict && z.mode == CW) {  // a thin line, not the top of a hump of noise
                    auto beside = [&](long from) {
                        std::vector<float> t(slow.begin() + from, slow.begin() + from + 32);
                        std::nth_element(t.begin(), t.begin() + 16, t.end());
                        return t[16];
                    };
                    if (m < 7 * std::max(beside(pk - 40), beside(pk + 9))) continue;
                }
                if (strict && z.mode == CW) {  // Morse goes on and off, interference does not
                    float mn = *std::max_element(low.begin() + pk - 2, low.begin() + pk + 3);
                    if (fast[pk] < mn * 6 && slow[pk] < mn * 6) continue;
                }
                if (strict && z.mode != CW) {  // a carrier without sidebands carries no sound
                    long h = w / 2;
                    double sb = sum(ss, pk - h, pk - 6) + sum(ss, pk + 7, pk + h);
                    if (sb < noise * 2.0 * 1.25 * (h - 6) || sb < m * 0.01) continue;
                }
                f = freq(pk + 0.5 * (l - r) / (l - 2 * m + r + 1e-30));
                f = z.mode == CW ? std::round(f / 10) * 10 : raster(f, z, 0.15, 100);
            }
            if (strict && (f < z.lo - 1 || f > z.hi + 1)) continue;
            if (std::any_of(out.begin(), out.end(), [&](Found& o) { return fabs(o.f - f) < z.bw * 0.6; })) continue;
            out.push_back({f, 10 * log10f(snr), freq(a), freq(a + w)});
        }
        return out;
    }

    // Exact frequency of the signal at or nearest to f, or 0.
    double tune(double f, double range, Zone z, float* snr) const {
        z.lo = f - range - z.bw; z.hi = f + range + z.bw;
        double best = 0; float score = -1e9;
        for (auto& s : find(z, false)) {
            double d = std::max({0.0, s.left - f, f - s.right});
            if (d > range) continue;
            float v = s.snr - 25 * d / range;
            if (v > score) { score = v; best = s.f; *snr = s.snr; }
        }
        return best;
    }
};

static double tidy_ssb(double f) {  // people talk on round kilohertz far more often than in between
    double k = std::round(f / 1000) * 1000;
    return fabs(k - f) < 160 ? k : std::round(f / 100) * 100;
}
