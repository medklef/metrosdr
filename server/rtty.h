// Radio teleprinter (Baudot, 7.5 bits a character): the German weather service (50 baud, 450 Hz) and radio amateurs (45.45 baud, 170 Hz).
// Every two seconds the last twelve are read as a whole: the best chain of characters wins, so one fade does not lose the rhythm.
#pragma once
#include <vector>
#include <string>
#include <complex>
#include <cmath>
#include <algorithm>

struct Rtty {
    static constexpr int SR = 8000, WIN = 12 * SR, HOP = 2 * SR, Q = 500, STEP = SR / Q;
    struct Kind { const char* name; float baud, shift; };
    std::vector<float> buf;
    long long total = 0;          // samples (8 kHz) that ever came in
    double last = -1;             // where the last character given out began, in seconds
    float half = 0; bool odd = false, figs = false;
    int since = 0, kind = -1, good = 0;
    std::string out;              // new text, for the caller to take
    float conf = 0, centre = 0;

    static const Kind& kinds(int i) { static const Kind K[] = {{"50/450", 50, 450}, {"45/170", 45.45f, 170}}; return K[i]; }
    void reset() { *this = Rtty(); }
    void feed(const std::vector<float>& a) {      // 16 kHz
        for (float v : a) {
            if (!odd) { half = v; odd = true; continue; }
            odd = false; buf.push_back((half + v) / 2); total++; since++;
        }
        if (int(buf.size()) > WIN + HOP) buf.erase(buf.begin(), buf.end() - WIN);
        if (since >= HOP && int(buf.size()) >= WIN) { since = 0; look(); }
    }

private:
    typedef std::complex<float> cf;
    static void fft(std::vector<cf>& x) {
        size_t n = x.size();
        for (size_t i = 1, j = 0; i < n; i++) { size_t b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap(x[i], x[j]); }
        for (size_t len = 2; len <= n; len <<= 1) {
            std::vector<cf> w(len / 2);
            for (size_t k = 0; k < len / 2; k++) w[k] = std::polar(1.f, float(-2 * M_PI * k / len));
            for (size_t i = 0; i < n; i += len) for (size_t k = 0; k < len / 2; k++) { cf u = x[i + k], v = x[i + k + len / 2] * w[k]; x[i + k] = u + v; x[i + k + len / 2] = u - v; }
        }
    }
    std::vector<float> env(const float* x, float f, int n) {       // strength of one tone over the length of a bit
        std::vector<std::complex<double>> s(WIN + 1);
        cf r(1), d = std::polar(1.f, float(-2 * M_PI * f / SR));
        for (int i = 0; i < WIN; i++) { s[i + 1] = s[i] + std::complex<double>(r * x[i]); r *= d; if (i % 512 == 0) r /= std::abs(r); }
        std::vector<float> e;
        for (int i = 0; i + n <= WIN; i += STEP) e.push_back(float(std::abs(s[i + n] - s[i])));
        return e;
    }
    static std::vector<float> level(const std::vector<float>& e, float nz) {   // follows a tone through its fades
        int n = e.size(), h = Q * 6 / 10; std::vector<double> s(n + 1); std::vector<float> o(n);
        for (int i = 0; i < n; i++) s[i + 1] = s[i] + double(e[i]) * e[i];
        for (int i = 0; i < n; i++) { int a = std::max(0, i - h), b = std::min(n, i + h); o[i] = sqrtf(std::max(0.f, 2 * (float((s[b] - s[a]) / (b - a)) - 2 * nz * nz))); }
        return o;
    }
    void look() {
        const float* x = &buf[buf.size() - WIN];
        std::vector<cf> F(65536);
        for (int i = 0; i < 65536; i++) F[i] = x[WIN - 65536 + i] * (1 - cosf(2 * float(M_PI) * i / 65536));
        fft(F);
        const float hz = float(SR) / 65536; const int top = int(3000 / hz);
        std::vector<double> cs(top + 1);
        for (int i = 0; i < top; i++) cs[i + 1] = cs[i] + std::norm(F[i]);
        auto band = [&](float c, float w) { int a = std::clamp(int((c - w) / hz), 0, top), b = std::clamp(int((c + w) / hz), 0, top); return float(cs[b] - cs[a]) / std::max(1, b - a); };
        int bk = -1; float bc = 0, bs = 0;
        for (int k = 0; k < 2; k++) {
            float h = kinds(k).shift / 2;
            for (float c = 300 + h; c < 2900 - h; c += 4) {
                float lo = band(c - h, 14), hi = band(c + h, 14);
                float side = std::max({band(c - h - 70, 14), band(c - h + 70, 14), band(c + h - 70, 14), band(c + h + 70, 14)}) + 1e-12f;
                float s = std::min(lo, hi) / side;
                if (s > bs) { bs = s; bk = k; bc = c; }
            }
        }
        if (bs < 2.5f) { lose(); return; }
        const Kind& K = kinds(bk);
        int n = int(SR / K.baud + .5f); float h = K.shift / 2;
        for (float c = bc - 6, m = 0, at = bc; c <= bc + 7; c += 2) { float v = std::min(band(c - h, 12), band(c + h, 12)); if (v > m) { m = v; bc = at = c; } }
        auto a = env(x, bc - h, n), b = env(x, bc + h, n);
        std::vector<float> ns;
        for (float o : {-90.f, 90.f}) for (float f : {bc - h + o, bc + h + o}) { auto e = env(x, f, n); std::nth_element(e.begin(), e.begin() + e.size() / 2, e.end()); ns.push_back(e[e.size() / 2]); }
        std::sort(ns.begin(), ns.end());
        float nz = (ns[1] + ns[2]) / 2 / 1.18f + 1e-9f;
        auto A = level(a, nz), B = level(b, nz);
        int N = a.size(); std::vector<float> d(N);
        auto ll = [&](float e, float S) { float z = S * e / (nz * nz); return S > 0 ? z - S * S / (2 * nz * nz) - .5f * logf(1 + 6.28f * z) : 0.f; };
        for (int i = 0; i < N; i++) d[i] = std::clamp(ll(a[i], A[i]) - ll(b[i], B[i]), -12.f, 12.f);
        int p[8]; for (int i = 0; i < 8; i++) p[i] = int(i * Q / K.baud + .5f);
        int T = int(7.5f * Q / K.baud + .5f);
        float cf0 = 0, cf1 = 0; std::vector<std::pair<int, int>> ch, best;
        for (int f = 0; f < 2; f++) {           // the lower sideband turns the tones over
            auto c = chain(d, p, T, K.baud, cf0);
            if (!f || cf0 > cf1) { cf1 = cf0; best = c; }
            for (float& v : d) v = -v;
        }
        conf = cf1; centre = bc;
        if (cf1 < 2.2f || best.size() < 12) { lose(); return; }
        if (kind != bk) { kind = bk; good = 0; }
        good++;
        double t0 = double(total - WIN) / SR, edge = double(total) / SR - 3, w = 7.5 / K.baud;
        if (last < t0) last = edge - 6;          // a new text: begin a little way back
        if (good < 2) return;                    // twice in a row, or it may be anything
        for (auto& q : best) {
            double t = t0 + double(q.first) / Q;
            if (t < last + .6 * w || t > edge) continue;
            last = t; put(q.second);
        }
    }
    void lose() { if (good && --good == 0) { kind = -1; } }
    std::vector<std::pair<int, int>> chain(const std::vector<float>& d, const int* p, int T, float baud, float& sure) {
        int N = int(d.size()) - T - 2; std::vector<float> s(N + T + 2, -1e9f); std::vector<int> from(N + T + 2);
        s[0] = 0;
        for (int i = 0; i <= N + T; i++) {
            float v = s[i] + (i < int(d.size()) ? d[i] * baud / Q : 0) - .02f;
            if (v > s[i + 1]) { s[i + 1] = v; from[i + 1] = i; }
            if (i >= N) continue;
            v = s[i] - d[i] + d[i + p[6]] - 1.5f;
            for (int k = 1; k < 6; k++) v += fabsf(d[i + p[k]]);
            for (int e : {i + T, i + T - 1}) if (v > s[e]) { s[e] = v; from[e] = i; }     // half a step does not add up
        }
        std::vector<std::pair<int, int>> c; double sum = 0; int n = 0;
        for (int i = N + T + 1; i > 0; i = from[i]) {
            int j = from[i]; if (i - j < 2) continue;
            int v = 0; float weak = 99;
            for (int k = 0; k < 5; k++) { float b = d[j + p[k + 1]]; v |= (b > 0) << k; weak = std::min(weak, fabsf(b)); }
            weak = std::min({weak, -d[j], d[j + p[6]]});       // a start and a stop that are not there count against
            sum += weak; n++; c.push_back({j, v});
        }
        std::reverse(c.begin(), c.end());
        sure = n ? float(sum / n) : 0;
        return c;
    }
    void put(int v) {
        static const char L[] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV", F[] = "\0003\n- '87\r\0004\0,!:(5+)2#6019?&\0./=";
        if (v == 31) figs = false; else if (v == 27) figs = true;
        else { char c = (figs ? F : L)[v]; if (c && c != '\r') out += c; if (c == ' ' && kind == 1) figs = false; }   // amateurs: a space brings the letters back
    }
};
