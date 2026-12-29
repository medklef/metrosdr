// CTCSS and DCS: the quiet tone, or the slow 23-bit code, below the voice by which walkie-talkies and repeaters recognise their own.
#pragma once
#include <vector>
#include <cmath>
#include <algorithm>
#include <map>
#include <cstdint>

struct Ctcss {
    static constexpr int WIN = 1000, HOPS = 250;    // at 1 kHz: a second, looked at four times a second
    std::vector<float> buf, win;
    float acc = 0, box = 0, last = 0;
    int k = 0, since = 0, cand = -1, same = 0, miss = 0;
    float tone = 0;          // Hz, 0 = none
    int dcs = 0, dcand = 0, dsame = 0, dmiss = 0;    // the code's number as in the radio's menu (023 is octal 23), 0 = none
    bool changed = false;

    static const float* list(int& n) {
        static const float T[] = {67.0,69.3,71.9,74.4,77.0,79.7,82.5,85.4,88.5,91.5,94.8,97.4,100.0,103.5,107.2,110.9,114.8,118.8,123.0,127.3,131.8,136.5,141.3,146.2,
            151.4,156.7,159.8,162.2,165.5,167.9,171.3,173.8,177.3,179.9,183.5,186.2,189.9,192.8,196.6,199.5,203.5,206.5,210.7,218.1,225.7,229.1,233.6,241.8,250.3,254.1};
        n = sizeof T / sizeof *T;
        return T;
    }
    void quiet() {           // no signal: whatever comes next starts afresh
        if (tone && ++miss < 500) return;   // 2 s
        if (dcs && ++dmiss < 500) return;
        if (tone || dcs) { tone = 0; dcs = 0; changed = true; }
        buf.clear(); since = 0; cand = -1; same = 0; dcand = 0; dsame = 0;
    }
    void feed(const std::vector<float>& a) {        // 16 kHz, before the voice filters
        for (float v : a) {
            acc += v;
            if (++k < 16) continue;
            float b = acc / 16, y = (b + box) / 2;   // two averages: enough against the voice above 700 Hz
            box = b; acc = 0; k = 0;
            buf.push_back(y);
            if (++since >= HOPS && int(buf.size()) >= WIN) { since = 0; look(); code(); }
        }
        if (buf.size() > 4 * WIN) buf.erase(buf.begin(), buf.end() - WIN);
    }

    static uint32_t word(int c) {     // 9 bits of the code, 100, 11 bits of Golay parity; the lowest bit goes first
        uint32_t d = 0x800 | c, r = d;
        for (int i = 0; i < 12; i++) r = r & 1 ? (r ^ 0xC75) >> 1 : r >> 1;
        return r << 12 | d;
    }
    static const std::map<uint32_t, int>& words() {   // every turn of every code in use
        static const std::map<uint32_t, int> M = [] {
            std::map<uint32_t, int> m;
            for (int c : {0023,0025,0026,0031,0032,0036,0043,0047,0051,0053,0054,0065,0071,0072,0073,0074,0114,0115,0116,0122,0125,0131,0132,0134,0143,0145,0152,0155,0156,0162,0165,0172,0174,
                          0205,0212,0223,0225,0226,0243,0244,0245,0246,0251,0252,0255,0261,0263,0265,0266,0271,0274,0306,0311,0315,0325,0331,0332,0343,0346,0351,0356,0364,0365,0371,
                          0411,0412,0413,0423,0431,0432,0445,0446,0452,0454,0455,0462,0464,0465,0466,0503,0506,0516,0523,0526,0532,0546,0565,0606,0612,0624,0627,0631,0632,0654,0662,0664,
                          0703,0712,0723,0731,0732,0734,0743,0754}) {
                uint32_t w = word(c);
                for (int i = 0; i < 23; i++) { m.emplace(w, c); w = w >> 1 | (w & 1) << 22; }
            }
            return m;
        }();
        return M;
    }

private:
    void code() {            // the last second laid over itself every 23 bits, then read
        float sum[184] = {}, cnt[184] = {};
        const float* x = &buf[buf.size() - WIN];
        for (int i = 0; i < WIN; i++) { int b = int(fmodf(i * 0.1344f, 23) * 8) % 184; sum[b] += x[i]; cnt[b]++; }
        float best = 0; uint32_t w = 0;
        for (int q = 0; q < 8; q++) {
            float v[23], lo = 1e9f, hi = -1e9f;
            for (int k = 0; k < 23; k++) {
                float s = 0, n = 0;
                for (int j = 1; j < 7; j++) { int b = (k * 8 + q + j) % 184; s += sum[b]; n += cnt[b]; }
                v[k] = s / n; lo = std::min(lo, v[k]); hi = std::max(hi, v[k]);
            }
            float mid = (lo + hi) / 2, a = 0, b = 0, na = 0, nb = 0, var = 0;
            for (int t = 0; t < 4; t++) {
                a = b = na = nb = 0;
                for (float u : v) if (u > mid) { a += u; na++; } else { b += u; nb++; }
                if (!na || !nb) return;
                a /= na; b /= nb; mid = (a + b) / 2;
            }
            uint32_t bits = 0;
            for (int k = 0; k < 23; k++) { bool one = v[k] > mid; bits |= uint32_t(one) << k; float d = v[k] - (one ? a : b); var += d * d / 23; }
            float amp = (a - b) / 2, good = amp / (sqrtf(var) + 1e-9f);
            if (amp > 0.03f && good > best) { best = good; w = bits; }
        }
        int found = 0;
        if (best > 2.5f) { auto it = words().find(w); if (it != words().end()) found = it->second; }
        dsame = found && found == dcand ? dsame + 1 : 0;
        dcand = found;
        if (found && dcs == found) dmiss = 0;
        else if (dsame >= 2) { dcs = found; changed = true; dmiss = 0; }
        else if (dcs && (dmiss += 60) > 500) { dcs = 0; changed = true; }
    }
    float power(const std::vector<float>& x, float f) {   // Goertzel
        float c = 2 * cosf(2 * float(M_PI) * f / 1000), s1 = 0, s2 = 0;
        for (float v : x) { float s = v + c * s1 - s2; s2 = s1; s1 = s; }
        return s1 * s1 + s2 * s2 - c * s1 * s2;
    }
    void look() {
        if (win.empty()) for (int i = 0; i < WIN; i++) win.push_back(1 - cosf(2 * float(M_PI) * (i + .5f) / WIN));
        std::vector<float> x(buf.end() - WIN, buf.end());
        float mean = 0;
        for (float v : x) mean += v / WIN;
        for (int i = 0; i < WIN; i++) x[i] = (x[i] - mean) * win[i];
        float P[205], all = 1e-12f;       // 60..264 Hz, every Hz
        int top = 0;
        for (int i = 0; i < 205; i++) { P[i] = power(x, 60 + i); all += P[i]; if (P[i] > P[top]) top = i; }
        int found = -1;
        if (top > 1 && top < 203) {
            float a = sqrtf(P[top - 1]), b = sqrtf(P[top]), c = sqrtf(P[top + 1]);
            float f = 60 + top + (c - a) / (2 * (2 * b - a - c) + 1e-9f);     // a parabola through the peak
            float part = (P[top - 1] + P[top] + P[top + 1]) / all, amp = 2 * b / WIN;
            int n; const float* T = list(n);
            int m = 0;
            for (int i = 1; i < n; i++) if (fabsf(T[i] - f) < fabsf(T[m] - f)) m = i;
            if (part > 0.45f && amp > 0.03f && fabsf(T[m] - f) < 0.9f) found = m;
        }
        same = found >= 0 && found == cand ? same + 1 : 0;
        cand = found;
        int n; const float* T = list(n);
        if (found >= 0 && tone == T[found]) miss = 0;
        else if (same >= 2) { tone = T[found]; changed = true; miss = 0; }
        else if (tone && (miss += 60) > 500) { tone = 0; changed = true; }
    }
};
