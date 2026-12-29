// FT8: short messages of radio amateurs, 15 seconds each, readable far below the noise. Eight tones 6.25 Hz apart, 79 symbols of 0.16 s.
// The sound of a whole slot is kept; when the slot is over, a thread of low priority finds and reads everything in it.
#pragma once
#include <vector>
#include <string>
#include <complex>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <memory>
#include <mutex>
#include <thread>
#include <atomic>
#include <chrono>
#include <map>
#include <utility>
#include <unistd.h>
#include "ft8_tables.h"

namespace ft8 {
typedef std::complex<float> cf;
constexpr int SR = 8000, NS = 1280, LEN = 15 * SR, BIG = 131072, SMALL = 4096, SPS = 40;   // 250 Hz = 40 samples a symbol after narrowing
constexpr float DF = float(SR) / BIG, FB = 250.f;
static const int COSTAS[7] = {3, 1, 4, 0, 6, 5, 2}, GRAY[8] = {0, 1, 3, 2, 5, 6, 4, 7};
constexpr double PI2 = 2 * M_PI;

struct Heard { float f, snr, dt; std::string text; };

inline void fft(std::vector<cf>& x, bool back = false) {
    size_t n = x.size();
    static thread_local std::map<size_t, std::vector<cf>> tw;
    auto& w = tw[n];
    if (w.empty()) { w.resize(n / 2); for (size_t k = 0; k < n / 2; k++) w[k] = cf(std::polar(1.0, -PI2 * k / n)); }
    for (size_t i = 1, j = 0; i < n; i++) { size_t b = n >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap(x[i], x[j]); }
    for (size_t len = 2; len <= n; len <<= 1) {
        size_t h = len / 2, st = n / len;
        for (size_t i = 0; i < n; i += len) for (size_t k = 0; k < h; k++) {
            cf t = w[k * st]; if (back) t = std::conj(t);
            cf u = x[i + k], q = x[i + k + h], v(q.real() * t.real() - q.imag() * t.imag(), q.real() * t.imag() + q.imag() * t.real());
            x[i + k] = u + v; x[i + k + h] = u - v;
        }
    }
}

// ---- the error-correcting code

inline int crc14(const uint8_t* b) {         // 77 bits of message, padded to 82
    int r = 0;
    for (int i = 0; i < 96; i++) { int in = i < 77 ? b[i] : 0; int top = r >> 13 & 1; r = (r << 1 | in) & 0x3fff; if (top) r ^= 0x2757; }
    return r;
}
inline void encode(const uint8_t* msg, uint8_t* c) {      // 77 bits -> 174
    memcpy(c, msg, 77);
    int k = crc14(msg); for (int i = 0; i < 14; i++) c[77 + i] = k >> (13 - i) & 1;
    for (int r = 0; r < 83; r++) { int s = 0; for (int i = 0; i < 91; i++) s ^= c[i] & (kFTX_LDPC_generator[r][i / 8] >> (7 - i % 8) & 1); c[91 + r] = s; }
}
inline void tones(const uint8_t* c, int* t) {
    for (int b = 0; b < 3; b++) for (int i = 0; i < 7; i++) t[36 * b + i] = COSTAS[i];
    for (int i = 0; i < 58; i++) t[i + (i < 29 ? 7 : 14)] = GRAY[c[3 * i] * 4 + c[3 * i + 1] * 2 + c[3 * i + 2]];
}
inline bool ldpc(const float* llr, uint8_t* c, int rounds = 30) {      // positive = the bit is one
    float up[83][7], down[83][7] = {}, all[174];
    for (int it = 0; it <= rounds; it++) {
        memcpy(all, llr, sizeof all);
        for (int r = 0; r < 83; r++) for (int k = 0; k < 7; k++) if (int v = kFTX_LDPC_Nm[r][k]) all[v - 1] += down[r][k];
        for (int i = 0; i < 174; i++) c[i] = all[i] > 0;
        int bad = 0;
        for (int r = 0; r < 83; r++) { int s = 0; for (int k = 0; k < 7; k++) if (int v = kFTX_LDPC_Nm[r][k]) s ^= c[v - 1]; bad += s; }
        if (!bad) {
            int k = 0, any = 0; for (int i = 0; i < 14; i++) k = k << 1 | c[77 + i];
            for (int i = 0; i < 77; i++) any |= c[i];
            return any && k == crc14(c);
        }
        if (it == 8 && bad > 28) return false;      // it is not getting anywhere
        for (int r = 0; r < 83; r++) {
            for (int k = 0; k < 7; k++) if (int v = kFTX_LDPC_Nm[r][k]) up[r][k] = tanhf(std::clamp((all[v - 1] - down[r][k]) * -.5f, -9.f, 9.f)); else up[r][k] = 1;
            for (int k = 0; k < 7; k++) {
                float p = 1; for (int j = 0; j < 7; j++) if (j != k) p *= up[r][j];
                p = std::clamp(p, -.999999f, .999999f); down[r][k] = -logf((1 + p) / (1 - p));
            }
        }
    }
    return false;
}

// ---- what the 77 bits say

struct Names {               // call signs heard in full, to resolve the shortened ones
    std::mutex mx; std::map<int, std::string> by22;
    static int hash(const std::string& c) {
        static const char A[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ/"; uint64_t n = 0;
        for (int i = 0; i < 11; i++) { const char* p = i < int(c.size()) ? strchr(A, c[i]) : A; n = n * 38 + (p ? p - A : 0); }
        return int(47055833459ull * n >> 42);
    }
    void add(const std::string& c) { if (c.size() < 3) return; std::lock_guard<std::mutex> g(mx); if (by22.size() > 5000) by22.clear(); by22[hash(c)] = c; }
    std::string find(int h, int bits) {
        std::lock_guard<std::mutex> g(mx);
        for (auto& q : by22) if (q.first >> (22 - bits) == h) return "<" + q.second + ">";
        return "<...>";
    }
};
inline uint64_t take(const uint8_t* b, int at, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v = v << 1 | b[at + i]; return v; }
inline std::string trim(std::string s) { size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' '); return a == std::string::npos ? "" : s.substr(a, b - a + 1); }
inline bool callsign(uint32_t n, int extra, int kind, Names& names, std::string& out) {
    constexpr uint32_t TOKENS = 2063592, HASHES = 4194304;
    if (n < TOKENS) {
        if (n < 3) { out = n == 0 ? "DE" : n == 1 ? "QRZ" : "CQ"; return true; }
        if (n <= 1002) { char t[12]; snprintf(t, sizeof t, "CQ %03u", n - 3); out = t; return true; }
        if (n > 532443) return false;
        n -= 1003; std::string s(4, ' ');
        for (int i = 3; i >= 0; i--) { s[i] = n % 27 ? 'A' + n % 27 - 1 : ' '; n /= 27; }
        s = trim(s); if (s.find(' ') != std::string::npos) return false;
        out = "CQ " + s; return true;
    }
    n -= TOKENS;
    if (n < HASHES) { out = names.find(n, 22); return true; }
    n -= HASHES;
    static const char A[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ", L[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    std::string s(6, ' ');
    for (int i = 5; i > 2; i--) { s[i] = L[n % 27]; n /= 27; }
    s[2] = '0' + n % 10; n /= 10; s[1] = A[1 + n % 36]; n /= 36;
    if (n > 36) return false;
    s[0] = A[n]; s = trim(s);
    if (s.size() < 3 || s.find(' ') != std::string::npos) return false;
    if (s.compare(0, 3, "3D0") == 0 && s.size() > 3) s = "3DA0" + s.substr(3);
    else if (s[0] == 'Q' && s.size() > 1 && isalpha(s[1])) s = "3X" + s.substr(1);
    names.add(s);
    if (extra) s += kind == 1 ? "/R" : "/P";
    out = s; return true;
}
inline bool read(const uint8_t* b, Names& names, std::string& out) {
    int i3 = take(b, 74, 3), n3 = take(b, 71, 3);
    if (i3 == 1 || i3 == 2) {
        std::string to, from;
        if (!callsign(take(b, 0, 28), b[28], i3, names, to) || !callsign(take(b, 29, 28), b[57], i3, names, from)) return false;
        if (from.compare(0, 2, "CQ") == 0 || from == "DE" || from == "QRZ") return false;
        int R = b[58], g = take(b, 59, 15); char t[12] = "";
        if (g <= 32400) {
            if (g == 32400) return false;
            snprintf(t, sizeof t, "%s%c%c%d%d", R ? "R " : "", 'A' + g / 1800, 'A' + g / 100 % 18, g / 10 % 10, g % 10);
        } else {
            int r = g - 32400;
            if (r == 2) strcpy(t, "RRR"); else if (r == 3) strcpy(t, "RR73"); else if (r == 4) strcpy(t, "73");
            else if (r > 4) { r -= 35; if (r > 60) return false; snprintf(t, sizeof t, "%s%+03d", R ? "R" : "", r); }
        }
        out = to + " " + from + (*t ? " " : "") + t; return true;
    }
    if (i3 == 4) {
        static const char A[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ/"; uint64_t n = take(b, 12, 58); std::string s(11, ' ');
        for (int i = 10; i >= 0; i--) { s[i] = A[n % 38]; n /= 38; }
        s = trim(s); if (s.size() < 3 || s.find(' ') != std::string::npos) return false;
        names.add(s);
        std::string other = names.find(take(b, 0, 12), 12); int r = take(b, 71, 2);
        if (b[73]) out = "CQ " + s;
        else out = (b[70] ? s + " " + other : other + " " + s) + (r == 1 ? " RRR" : r == 2 ? " RR73" : r == 3 ? " 73" : "");
        return true;
    }
    if (i3 == 0 && n3 == 0) {
        static const char A[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ+-./?"; unsigned __int128 n = 0; for (int i = 0; i < 71; i++) n = n << 1 | b[i];
        std::string s(13, ' '); for (int i = 12; i >= 0; i--) { s[i] = A[int(n % 42)]; n /= 42; }
        if (n) return false;
        out = trim(s); return !out.empty();
    }
    return false;            // contests and telemetry: not needed here
}

// ---- finding the signals in the sound of a slot

inline void wave(const int* t, float f, std::vector<cf>& o) {          // 79 symbols with softened steps
    static const std::vector<float> P = [] { std::vector<float> p(3 * NS); const double k = M_PI * sqrt(2 / log(2.)); for (int i = 0; i < 3 * NS; i++) { double x = double(i) / NS - 1.5; p[i] = float((erf(k * 2 * (x + .5)) - erf(k * 2 * (x - .5))) / 2); } return p; }();
    std::vector<float> d(81 * NS + NS, 0.f);
    for (int s = -1; s <= 79; s++) { int q = t[std::clamp(s, 0, 78)]; for (int i = 0; i < 3 * NS; i++) { int j = s * NS + i; if (j >= 0) if (j < int(d.size())) d[j] += q * P[i]; } }
    o.resize(79 * NS); double ph = 0;
    for (int i = 0; i < 79 * NS; i++) { o[i] = cf(std::polar(1.0, ph)); ph += PI2 * (f + 6.25 * d[i + NS]) / SR; if (ph > PI2) ph -= PI2; }
}
inline void remove(std::vector<float>& x, const int* t, float f, float at) {
    std::vector<cf> w; wave(t, f, w); const int n = w.size(), s0 = lroundf(at * SR), h = 1000;
    std::vector<std::complex<double>> s(n + 1); std::vector<cf> a(n);
    for (int i = 0; i < n; i++) a[i] = s0 + i >= 0 && s0 + i < LEN ? x[s0 + i] * std::conj(w[i]) : cf(0);
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) s[i + 1] = s[i] + std::complex<double>(a[i]);
        for (int i = 0; i < n; i++) { int l = std::max(0, i - h), r = std::min(n, i + h); a[i] = cf((s[r] - s[l]) / double(r - l)); }
    }
    for (int i = 0; i < n; i++) if (s0 + i >= 0 && s0 + i < LEN) x[s0 + i] -= 2 * (a[i].real() * w[i].real() - a[i].imag() * w[i].imag());
}

struct Cand { float f, t, s; };
inline std::vector<Cand> look(const std::vector<float>& x) {
    constexpr int N = 4096, ST = 320; const float hz = float(SR) / N; const int T = (LEN - NS) / ST + 1, top = int(3050 / hz) + 30;
    std::vector<std::vector<float>> p(T, std::vector<float>(top));
    std::vector<cf> F(N);
    for (int t = 0; t < T; t += 2) {               // two real pieces in one complex transform
        std::fill(F.begin(), F.end(), cf(0));
        for (int i = 0; i < NS; i++) F[i] = cf(x[t * ST + i], t + 1 < T ? x[(t + 1) * ST + i] : 0.f);
        fft(F);
        for (int k = 1; k < top; k++) { cf a = F[k], b = std::conj(F[N - k]); p[t][k] = std::norm(a + b); if (t + 1 < T) p[t + 1][k] = std::norm(a - b); }
    }
    int off[7]; for (int i = 0; i < 7; i++) off[i] = lroundf(i * 6.25f / hz);
    std::vector<Cand> c;
    for (int k = int(150 / hz); k < int(2950 / hz); k++) {
        float best = 0; int bl = 0;
        for (int l = -15; l <= 85; l++) {          // the first symbol from 0.6 s before to 3.4 s after the start of the kept sound
            float s[3] = {}, a[3] = {};
            for (int b = 0; b < 3; b++) for (int i = 0; i < 7; i++) {
                int t = l + 4 * (36 * b + i); if (t < 0 || t >= T) continue;
                for (int j = 0; j < 7; j++) a[b] += p[t][k + off[j]];
                s[b] += p[t][k + off[COSTAS[i]]];
            }
            float v = 6 * (s[0] + s[1] + s[2]) / (a[0] + a[1] + a[2] - s[0] - s[1] - s[2] + 1e-20f), w = 6 * (s[1] + s[2]) / (a[1] + a[2] - s[1] - s[2] + 1e-20f);
            v = std::max(v, w); if (v > best) { best = v; bl = l; }
        }
        c.push_back({k * hz, bl * float(ST) / SR, best});
    }
    std::sort(c.begin(), c.end(), [](const Cand& a, const Cand& b) { return a.s > b.s; });
    std::vector<Cand> o;
    for (auto& q : c) {
        if (q.s < 1.6f || o.size() >= 220) break;
        bool near = false; for (auto& r : o) near |= fabsf(r.f - q.f) < 3.5f && fabsf(r.t - q.t) < .06f;
        if (!near) o.push_back(q);
    }
    return o;
}

inline std::vector<Heard> decode(std::vector<float> x, Names& names, double budget = 9) {
    auto t0 = std::chrono::steady_clock::now(); auto spent = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    x.resize(LEN); std::vector<Heard> out;
    for (int pass = 0; pass < 3; pass++) {
        auto cand = look(x); std::vector<cf> F(BIG); for (int i = 0; i < LEN; i++) F[i] = x[i];
        fft(F); size_t had = out.size();
        for (auto& q : cand) {
            if (spent() > budget) return out;
            std::vector<cf> z(SMALL); const int k0 = lroundf(q.f / DF), lo = int(12 / DF), hi = int(58 / DF), e = int(4 / DF);
            for (int k = -lo; k <= hi; k++) { int i = k0 + k; if (i < 1) continue; float g = std::min({1.f, float(k + lo) / e, float(hi - k) / e}); z[(k + SMALL) % SMALL] = F[i] * g; }
            fft(z, true);
            const int N = int(LEN * FB / SR); float bs = -1, bf = 0; int bt = 0;
            const int c0 = lroundf(q.t * FB);
            for (float d = -3; d <= 3.01f; d += .5f) {
                cf w[7][SPS]; for (int i = 0; i < 7; i++) for (int j = 0; j < SPS; j++) w[i][j] = cf(std::polar(1.0, -PI2 * ((COSTAS[i] * 6.25 + d) * j + d * i * SPS) / FB));
                for (int t = c0 - 8; t <= c0 + 8; t++) {
                    float s = 0;
                    for (int b = 0; b < 3; b++) { cf a(0); for (int i = 0; i < 7; i++) { int at = t + (36 * b + i) * SPS; if (at < 0 || at + SPS > N) continue; for (int j = 0; j < SPS; j++) a += z[at + j] * w[i][j]; } s += std::norm(a); }
                    if (s > bs) { bs = s; bf = d; bt = t; }
                }
            }
            for (int i = 0; i < N; i++) z[i] *= cf(std::polar(1.0, -PI2 * bf * i / FB));
            static const std::vector<cf> W = [] { std::vector<cf> w(8 * SPS); for (int t = 0; t < 8; t++) for (int j = 0; j < SPS; j++) w[t * SPS + j] = cf(std::polar(1.0, -PI2 * t * 6.25 * j / FB)); return w; }();
            cf C[79][8] = {}; int right = 0;
            for (int s = 0; s < 79; s++) {
                int at = bt + s * SPS; if (at < 0 || at + SPS > N) continue;
                for (int t = 0; t < 8; t++) for (int j = 0; j < SPS; j++) C[s][t] += z[at + j] * W[t * SPS + j];
                int r = s % 36; if (r < 7) { int m = 0; for (int t = 1; t < 8; t++) if (std::norm(C[s][t]) > std::norm(C[s][m])) m = t; right += m == COSTAS[r]; }
            }
            if (right < 6) continue;
            uint8_t code[174]; bool ok = false;
            for (int ns = 1; ns <= 3 && !ok; ns++) {        // one symbol at a time, then two and three together while the phase holds
                float L[174] = {};
                for (int half = 0; half < 2; half++) for (int s = 0; s < 29; s += ns) {
                    const int n = std::min(ns, 29 - s), nb = 3 * n, at = 7 + half * 36 + s; float one[9], nul[9]; std::fill(one, one + 9, 0.f); std::fill(nul, nul + 9, 0.f);
                    for (int v = 0; v < 1 << nb; v++) {
                        cf a(0); for (int i = 0; i < n; i++) a += C[at + i][GRAY[v >> 3 * (n - 1 - i) & 7]];
                        float m = std::abs(a);
                        for (int b = 0; b < nb; b++) { float& r = (v >> (nb - 1 - b) & 1 ? one : nul)[b]; if (m > r) r = m; }
                    }
                    for (int b = 0; b < nb; b++) L[(half * 29 + s) * 3 + b] = one[b] - nul[b];
                }
                double m = 0, m2 = 0; for (float v : L) { m += v; m2 += v * v; }
                float sd = sqrt(std::max(1e-30, m2 / 174 - m * m / 174 / 174)); for (float& v : L) v *= 2.83f / sd;
                ok = ldpc(L, code);
                if (ok) { int wrong = 0; for (int i = 0; i < 174; i++) wrong += (L[i] > 0) != code[i]; ok = wrong <= 40; }
            }
            if (!ok) continue;
            std::string text; int t[79]; tones(code, t);
            bool known = read(code, names, text);
            double sig = 0, noi = 0; for (int s = 0; s < 79; s++) { sig += std::norm(C[s][t[s]]); noi += std::norm(C[s][(t[s] + 4) % 8]); }
            float f = k0 * DF + bf, at = bt / FB;
            remove(x, t, f, at);
            if (!known) continue;
            bool twice = false; for (auto& h : out) twice |= h.text == text;
            if (!twice) out.push_back({f, float(std::max(-24.0, 10 * log10(std::max(.001, sig / (noi + 1e-30) - 1)) - 26)), at, text});
        }
        if (out.size() == had) break;
    }
    return out;
}

// The usual places, where everybody sends. Dial frequency, upper sideband.
inline bool place(double f) {
    for (double k : {1840., 3573., 5357., 7074., 10136., 14074., 18100., 21074., 24915., 28074., 50313., 144174.}) if (fabs(f - k * 1000) < 50) return true;
    return false;
}

class Listener {
    struct Shared { std::mutex mx; Names names; std::vector<std::string> out; std::atomic<bool> busy{false}; };
    std::shared_ptr<Shared> sh = std::make_shared<Shared>();
    std::vector<float> ring = std::vector<float>(LEN); size_t at = 0, filled = 0; float half = 0; bool odd = false; long long slot = 0; double f = 0;
public:
    void feed(const std::vector<float>& a, double vfo) {           // 16 kHz
        if (!place(vfo)) { filled = 0; f = 0; return; }
        if (fabs(vfo - f) > 5) { filled = 0; f = vfo; }
        for (float v : a) { if (!odd) { half = v; odd = true; continue; } odd = false; ring[at] = (half + v) / 2; at = (at + 1) % LEN; filled++; }
        double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        long long s = (long long)floor((now - 14.6) / 15);
        if (s == slot) return;
        bool first = !slot; slot = s;
        if (first || filled < size_t(LEN) * 9 / 10 || sh->busy.exchange(true)) return;
        std::vector<float> x(LEN); for (int i = 0; i < LEN; i++) x[i] = ring[(at + i) % LEN];
        if (filled < size_t(LEN)) std::fill(x.begin(), x.begin() + (LEN - filled), 0.f);
        std::thread([sh = sh, x = std::move(x), s, vfo = f]() mutable {
            if (nice(10) == -1) {}                                  // on Linux this is for the thread alone
            auto h = decode(std::move(x), sh->names);
            std::string m = "{\"t\":\"ft8\",\"f\":" + std::to_string((long long)llround(vfo)) + ",\"at\":" + std::to_string(s * 15) + ",\"list\":[";
            for (size_t i = 0; i < h.size(); i++) m += std::string(i ? "," : "") + "[" + std::to_string(lroundf(h[i].f)) + "," + std::to_string(lroundf(h[i].snr)) + ",\"" + h[i].text + "\"]";   // letters, digits and +-./?<> only
            { std::lock_guard<std::mutex> g(sh->mx); sh->out.push_back(m + "]}"); }
            sh->busy = false;
        }).detach();
    }
    std::vector<std::string> take() { std::lock_guard<std::mutex> g(sh->mx); return std::exchange(sh->out, {}); }
};
}
