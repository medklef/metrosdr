// SSTV: still pictures sent by radio amateurs as sound. Black is 1500 Hz, white 2300 Hz, line sync 1200 Hz.
// A picture announces itself and its format with a header (VIS); from there on everything is timing.
#pragma once
#include <vector>
#include <complex>
#include <cmath>
#include <cstdint>
#include <algorithm>

struct Sstv {
    enum Kind { MARTIN, SCOTTIE, ROBOT36, ROBOT72, PD };
    struct Mode { int vis; const char* name; Kind kind; int w, h; double line, scan; };  // ms: a line (PD: two), one colour
    static const Mode* find(int vis) {
        static const Mode M[] = {
            {44, "Martin 1", MARTIN, 320, 256, 446.446, 146.432}, {40, "Martin 2", MARTIN, 320, 256, 226.798, 73.216},
            {60, "Scottie 1", SCOTTIE, 320, 256, 428.22, 138.24}, {56, "Scottie 2", SCOTTIE, 320, 256, 277.692, 88.064}, {76, "Scottie DX", SCOTTIE, 320, 256, 1050.3, 345.6},
            {8, "Robot 36", ROBOT36, 320, 240, 150, 88}, {12, "Robot 72", ROBOT72, 320, 240, 300, 138},
            {93, "PD 50", PD, 320, 256, 388.16, 91.52}, {99, "PD 90", PD, 320, 256, 703.04, 170.24}, {95, "PD 120", PD, 640, 496, 508.48, 121.6},
            {98, "PD 160", PD, 512, 400, 804.416, 195.584}, {96, "PD 180", PD, 640, 496, 754.24, 183.04}, {97, "PD 240", PD, 640, 496, 1000, 244.48}, {94, "PD 290", PD, 800, 616, 937.28, 228.8}};
        for (auto& m : M) if (m.vis == vis) return &m;
        return nullptr;
    }
    static constexpr int FS = 16000, TAPS = 33;
    // what the page gets
    const Mode* mode = nullptr;       // picture being received
    std::vector<uint8_t> rgb;         // finished rows
    int rows = 0;                     // how many of them are ready
    bool news = false, done = false;

    std::vector<float> f;             // frequency of every sample, Hz
    std::vector<std::complex<float>> hist = std::vector<std::complex<float>>(TAPS - 1);
    std::complex<float> last{1, 0};
    double ph = 0;
    size_t looked = 0;

    void feed(const std::vector<float>& a) {   // sound straight from the SSB or FM demodulator
        static const std::vector<float> h = [] {
            std::vector<float> h(TAPS); float s = 0;
            for (int i = 0; i < TAPS; i++) {
                float t = i - TAPS / 2, x = 2 * 1000.f / FS;
                h[i] = (t == 0 ? x : sinf(M_PI * x * t) / (M_PI * t)) * (0.54f + 0.46f * cosf(2 * M_PI * t / (TAPS - 1)));
                s += h[i];
            }
            for (auto& v : h) v /= s;
            return h;
        }();
        for (float v : a) {
            hist.push_back({v * cosf(ph), v * sinf(ph)});
            ph -= 2 * M_PI * 1750 / FS;
            if (ph < -M_PI) ph += 2 * M_PI;
        }
        size_t n = a.size();
        for (size_t i = 0; i < n; i++) {
            std::complex<float> y = 0;
            for (int k = 0; k < TAPS; k++) y += hist[i + k] * h[k];
            f.push_back(1750 + std::arg(y * std::conj(last)) * FS / (2 * float(M_PI)));
            last = y;
        }
        hist.erase(hist.begin(), hist.end() - (TAPS - 1));
        if (!mode) {
            while (looked + ms(960) < f.size()) { if (header(looked)) return; looked += 32; }   // 2 ms steps
            if (f.size() > size_t(FS * 3)) { size_t cut = f.size() - ms(1000); f.erase(f.begin(), f.begin() + cut); looked = looked > cut ? looked - cut : 0; }
        } else advance();
    }

private:
    static int ms(double t) { return lround(t * FS / 1000); }
    float mean(double from, double to) const {   // samples; the average frequency there
        long a = std::max(0L, lround(from)), b = std::min<long>(f.size(), std::max(a + 1, lround(to)));
        float s = 0;
        for (long i = a; i < b; i++) s += std::clamp(f[i], 1000.f, 2500.f);
        return b > a ? s / (b - a) : 0;
    }
    // Leader, break, leader, start bit, seven bits, parity, stop bit: 910 ms in all.
    bool header(size_t s) {
        float l1 = mean(s + ms(20), s + ms(140)), l1b = mean(s + ms(160), s + ms(290)), l2 = mean(s + ms(330), s + ms(460)), l2b = mean(s + ms(470), s + ms(600));
        float mid = (l1 + l1b + l2 + l2b) / 4, off = mid - 1900;      // the station may be a little off tune
        if (fabsf(off) > 120) return false;
        for (float v : {l1, l1b, l2, l2b}) if (fabsf(v - mid) > 25) return false;
        double b0 = s + ms(610);
        auto bit = [&](int k) { return mean(b0 + ms(30 * k + 6), b0 + ms(30 * k + 24)) - off; };
        if (fabsf(bit(0) - 1200) > 40 || fabsf(bit(9) - 1200) > 40) return false;
        int code = 0, ones = 0;
        for (int k = 0; k < 8; k++) {
            float v = bit(k + 1);
            if (v > 1360 || v < 1040) return false;
            int one = v < 1200; ones += one;
            if (k < 7) code |= one << k;
        }
        const Mode* m = find(code);
        if ((ones & 1) || !m) return false;
        // The exact end of the header: the edge from the leader to the start bit.
        size_t e = s + ms(590);
        while (e < size_t(b0 + ms(25)) && mean(e, e + 24) - off > 1550) e++;
        begin(m, e + 12 + ms(300), off);
        return true;
    }
    double t0 = 0;      // sample at which the first line starts
    float shift = 0;
    void begin(const Mode* m, size_t at, float off) {
        mode = m; shift = off; rows = 0; done = false; news = true;
        f.erase(f.begin(), f.begin() + std::min(at, f.size()));
        t0 = m->kind == SCOTTIE ? ms(9) : 0;
        rgb.assign(size_t(m->w) * m->h * 3, 0);
    }
    int step() const { return mode->kind == PD || mode->kind == ROBOT36 ? 2 : 1; }
    double length() const { return (mode->kind == ROBOT36 ? 2 : 1) * mode->line * FS / 1000; }   // samples a step

    void advance() {
        while (rows < mode->h && t0 + (rows / step() + 1) * length() + ms(5) < f.size()) { draw(rows / step(), t0, length()); rows += step(); if (rows % 8 == 0) news = true; }
        if (rows < mode->h) return;
        straighten();
        done = news = true;
    }
public:
    void finish() { mode = nullptr; done = false; f.clear(); looked = 0; }
    // Has the signal gone? Between stations there is only noise, and no line sync in it.
    bool lost() const {
        if (!mode || rows < 40) return false;
        int n = 0, all = 0;
        for (int k = std::max(0, rows / step() - 24); k < rows / step(); k++, all++) n += fabsf(sync(t0 + k * length() + where()) - 1200) < 150;
        return n < all / 5;
    }
private:
    double where() const { return mode->kind == SCOTTIE ? (2 * mode->scan + 3) * FS / 1000 : 0; }   // of the sync in the line
    double width() const { return (mode->kind == PD ? 20 : mode->kind == MARTIN ? 4.862 : 9) * FS / 1000; }
    float sync(double a) const { return mean(a + 0.15 * width(), a + 0.85 * width()) - shift; }

    // The sender's clock is never quite ours, which makes the picture lean. Find where the sync really
    // is in every line, put a line through those points and draw everything once more.
    void straighten() {
        const int n = mode->h / step(), wide = ms(8), narrow = ms(3);
        double c = 0, k = 0;                             // correction: the start, and per line
        for (int pass = 0; pass < 3; pass++) {
            std::vector<double> x, y;
            double drift = 0;                            // first pass: follow the sync down the picture
            for (int i = 0; i < n; i++) {
                double p = t0 + i * length() + where() + c + k * i + drift, best = 1e9, at = 0;
                const int reach = pass ? narrow : wide;
                const long w = lround(width()), from = std::max(0L, lround(p) - reach), to = std::min<long>(lround(p) + reach, long(f.size()) - w - 1);
                double sum = 0;                          // a sliding mean, lowest exactly on the sync
                for (long a = from; a < from + w && a < long(f.size()); a++) sum += std::clamp(f[a], 1000.f, 2500.f);
                for (long a = from; a <= to; a++) {
                    if (sum / w < best) { best = sum / w; at = a - p; }
                    sum += std::clamp(f[a + w], 1000.f, 2500.f) - std::clamp(f[a], 1000.f, 2500.f);
                }
                if (fabs(best - shift - 1200) > 120) continue;
                x.push_back(i); y.push_back(drift + at);
                if (!pass) drift += std::clamp(at, -6.0, 6.0);
            }
            if (int(x.size()) < n / 3) break;
            std::vector<double> q;                       // a robust line: the median of slopes
            size_t half = x.size() / 2;
            for (size_t i = 0; i + half < x.size(); i++) q.push_back((y[i + half] - y[i]) / (x[i + half] - x[i]));
            std::nth_element(q.begin(), q.begin() + q.size() / 2, q.end());
            double dk = q[q.size() / 2];
            q.clear();
            for (size_t i = 0; i < x.size(); i++) q.push_back(y[i] - dk * x[i]);
            std::nth_element(q.begin(), q.begin() + q.size() / 2, q.end());
            k += dk; c += q[q.size() / 2];
        }
        for (int i = 0; i < n; i++) draw(i, t0 + c, length() + k);
    }

    static uint8_t byte(float v) { return uint8_t(std::clamp(v, 0.f, 255.f)); }
    void draw(int k, double start, double len) {
        const double u = FS / 1000.0 * len / length();   // samples in one of the sender's milliseconds
        const int W = mode->w;
        auto scan = [&](double at, double dur, int i, int n) {  // brightness of pixel i of n in a stretch of the line
            double a = start + k * len + (at + dur * i / n) * u, b = a + dur / n * u;
            if (b - a < 4) { double c = (a + b) / 2; a = c - 2; b = c + 2; }
            return (mean(a, b) - shift - 1500) / 800 * 255;
        };
        auto put = [&](int row, int x, float r, float g, float b) { uint8_t* p = &rgb[(size_t(row) * W + x) * 3]; p[0] = byte(r); p[1] = byte(g); p[2] = byte(b); };
        auto yuv = [&](int row, int x, float y, float ry, float by) {
            ry -= 128; by -= 128;
            put(row, x, y + 1.402f * ry, y - 0.714f * ry - 0.344f * by, y + 1.772f * by);
        };
        const double s = mode->scan;
        for (int x = 0; x < W; x++) switch (mode->kind) {
            case MARTIN: put(k, x, scan(5.434 + 2 * (s + 0.572), s, x, W), scan(5.434, s, x, W), scan(5.434 + s + 0.572, s, x, W)); break;
            case SCOTTIE: put(k, x, scan(2 * s + 13.5, s, x, W), scan(1.5, s, x, W), scan(s + 3, s, x, W)); break;
            case ROBOT36: {
                float ry = scan(106, 44, x, W), by = scan(256, 44, x, W);
                yuv(2 * k, x, scan(12, 88, x, W), ry, by); yuv(2 * k + 1, x, scan(162, 88, x, W), ry, by); break;
            }
            case ROBOT72: yuv(k, x, scan(12, 138, x, W), scan(156, 69, x, W), scan(231, 69, x, W)); break;
            case PD: {
                float ry = scan(22.08 + s, s, x, W), by = scan(22.08 + 2 * s, s, x, W);
                yuv(2 * k, x, scan(22.08, s, x, W), ry, by); yuv(2 * k + 1, x, scan(22.08 + 3 * s, s, x, W), ry, by); break;
            }
        }
    }
};
