// g++ -std=c++17 -O3 -ffast-math -fno-finite-math-only test_ft8.cpp -o /tmp/test_ft8 -lpthread; /tmp/test_ft8 [SOUND.s16, 16 kHz, cut into slots by hand: start second]
#include <cstdio>
#include <random>
#include "ft8.h"
using namespace ft8;
static void pack(const char* A, const char* B, int g15, uint8_t* b) {     // "CQ"/call, call, last field
    auto call = [](const char* s) -> uint32_t {
        if (!strcmp(s, "CQ")) return 2;
        std::string c = s; if (!isdigit(c[2]) && isdigit(c[1])) c = " " + c; c.resize(6, ' ');
        auto a = [](char x) { return x == ' ' ? 0 : isdigit(x) ? x - '0' + 1 : x - 'A' + 11; }; auto l = [](char x) { return x == ' ' ? 0 : x - 'A' + 1; };
        uint32_t n = a(c[0]); n = n * 36 + a(c[1]) - 1; n = n * 10 + c[2] - '0'; for (int i = 3; i < 6; i++) n = n * 27 + l(c[i]);
        return n + 2063592 + 4194304;
    };
    uint32_t x = call(A), y = call(B); memset(b, 0, 77);
    for (int i = 0; i < 28; i++) { b[i] = x >> (27 - i) & 1; b[29 + i] = y >> (27 - i) & 1; }
    for (int i = 0; i < 15; i++) b[59 + i] = g15 >> (14 - i) & 1;
    b[76] = 1;
}
static int grid(const char* g) { return ((g[0] - 'A') * 18 + g[1] - 'A') * 100 + (g[2] - '0') * 10 + g[3] - '0'; }
int main(int n, char** v) {
    Names names; int bad = 0;
    if (n > 2) {
        FILE* f = fopen(v[1], "rb"); std::vector<int16_t> p(16000 * 3600); p.resize(fread(p.data(), 2, p.size(), f)); size_t all = 0;
        for (double t = atof(v[2]); (t + 15) * 16000 <= p.size(); t += 15) {
            std::vector<float> x(LEN); for (int i = 0; i < LEN; i++) { size_t k = size_t(t * 16000) + 2 * i; x[i] = (p[k] + p[k + 1]) / 65536.f; }
            auto t0 = std::chrono::steady_clock::now(); auto h = decode(x, names); all += h.size();
            printf("--- %.1f s: %zu, %.2f s liczenia\n", t, h.size(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
            for (auto& q : h) printf("%5.0f %+3.0f %+.2f %s\n", q.f, q.snr, q.dt, q.text.c_str());
        }
        printf("razem %zu\n", all); return 0;
    }
    uint8_t b[77], c[174]; int t[79]; pack("CQ", "K1ABC", grid("FN42"), b); encode(b, c); tones(c, t); std::string s; for (int q : t) s += char('0' + q);
    bool same = s == "3140652000000001005477547106035036373140652547441342116056460065174427143140652"; printf("znany wzor CQ K1ABC FN42: %s\n%s\n", same ? "zgodny" : "INNY", s.c_str());
    std::mt19937 r(1); std::normal_distribution<float> g;
    for (int snr : {-10, -15, -18, -20, -21, -22}) {
        int ok = 0, extra = 0, N = 0;
        for (int k = 0; k < 6; k++) {
            std::vector<float> x(LEN); for (float& y : x) y = g(r);          // noise 1 over 4000 Hz
            float a = sqrtf(2 * 2500 / 4000.f * powf(10, snr / 10.f));
            const char* who[] = {"SP6ABC", "DL1XYZ", "K1ABC", "OK2QQ", "G4AAA"};
            for (int i = 0; i < 5; i++) { pack(i % 2 ? "SQ9ZZ" : "CQ", who[i], grid("JO80") + i, b); encode(b, c); tones(c, t); std::vector<cf> w; wave(t, 400 + 480 * i + 7.3f * k, w); int at = int((.9 + .17 * k - .1 * i) * SR); for (size_t j = 0; j < w.size() && at + j < LEN; j++) x[at + j] += a * w[j].real(); }
            auto h = decode(x, names); N += 5; for (auto& q : h) { bool good = false; for (auto w : who) good |= q.text.find(std::string(" ") + w + " ") != std::string::npos; ok += good; extra += !good; }
            if (!k && !h.empty()) printf("   np. %.1f Hz %+.0f dB %+.2f s %s\n", h[0].f, h[0].snr, h[0].dt, h[0].text.c_str());
        }
        printf("%d dB: %d z %d, falszywych %d\n", snr, ok, N, extra); if (snr >= -18 && ok < N * 9 / 10) bad = 1; bad |= extra > 1;
    }
    puts(bad ? "BLAD" : "OK"); return bad;
}
