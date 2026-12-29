// Made-up pictures in every kind of format, with noise, a wrong clock and wrong tuning. g++ -O2 -std=c++17 test_sstv.cpp && ./a.out
#include <cstdio>
#include <cstring>
#include <random>
#include "sstv.h"
struct Tx {
    double clock = 1, off = 0, ph = 0, t = 0, end = 0; std::vector<float> s;
    void tone(double ms, double f) { end += ms / 1000 * 16000 * clock; while (s.size() < end) { ph += 2 * M_PI * (f + off) / 16000; s.push_back(sin(ph)); } }
    template <class F> void scan(double ms, int w, F f) { for (int i = 0; i < w; i++) tone(ms / w, 1500 + 800 * std::clamp(double(f(i)), 0., 255.) / 255); }
};
static void colour(int x, int y, int w, int h, float* c) {
    float u = float(x) / w, v = float(y) / h;
    c[0] = 255 * u; c[1] = 255 * v; c[2] = 255 * (1 - u);
    if (hypot(u - .5, v - .5) < .2) { c[0] = 230; c[1] = 230; c[2] = 40; }
    if (fabs(u - .8) < .01) c[0] = c[1] = c[2] = 0;
}
int main(int argc, char** argv) {   // with a name: also writes the sound of a Robot 36 picture there
    std::mt19937 g(1); std::normal_distribution<float> N; int bad = 0;
    struct { int vis; double noise, ppm, off; } T[] = {{44, .1, 0, 0}, {44, .4, 300, 40}, {40, .1, -200, 0}, {60, .1, 0, 0}, {60, .3, -400, -60}, {56, .1, 100, 0}, {76, .1, 50, 0}, {8, .1, 0, 0}, {8, .2, 150, 30}, {12, .1, 0, 0}, {93, .1, 0, 0}, {99, .1, 100, 0}, {95, .1, 0, 0}, {95, .2, -150, 50}, {96, .1, 0, 0}, {94, .1, 60, 0}};
    for (auto& q : T) {
        if (argc > 1 && (q.vis != 8 || q.off)) continue;
        const Sstv::Mode& m = *Sstv::find(q.vis); Tx t; t.clock = 1 + q.ppm * 1e-6; t.off = q.off;
        for (int i = 0; i < 9000; i++) t.s.push_back(0); t.end = 9000;
        t.tone(300, 1900); t.tone(10, 1200); t.tone(300, 1900); t.tone(30, 1200);
        int ones = 0; for (int k = 0; k < 7; k++) { int b = q.vis >> k & 1; ones += b; t.tone(30, b ? 1100 : 1300); } t.tone(30, ones & 1 ? 1100 : 1300); t.tone(30, 1200);
        auto C = [&](int y, int k) { return [=, &m](int x) { float c[3]; colour(x, y, m.w, m.h, c); return c[k]; }; };
        auto Y = [&](int y) { return [=, &m](int x) { float c[3]; colour(x, y, m.w, m.h, c); return .299f * c[0] + .587f * c[1] + .114f * c[2]; }; };
        auto R = [&](int y) { return [=, &m](int x) { float c[3]; colour(x, y, m.w, m.h, c); return 128 + .713f * (c[0] - (.299f * c[0] + .587f * c[1] + .114f * c[2])); }; };
        auto B = [&](int y) { return [=, &m](int x) { float c[3]; colour(x, y, m.w, m.h, c); return 128 + .564f * (c[2] - (.299f * c[0] + .587f * c[1] + .114f * c[2])); }; };
        if (m.kind == Sstv::SCOTTIE) t.tone(9, 1200);
        for (int y = 0; y < m.h; y++) switch (m.kind) {
            case Sstv::MARTIN: t.tone(4.862, 1200); t.tone(.572, 1500); for (int k : {1, 2, 0}) { t.scan(m.scan, m.w, C(y, k)); t.tone(.572, 1500); } break;
            case Sstv::SCOTTIE: t.tone(1.5, 1500); t.scan(m.scan, m.w, C(y, 1)); t.tone(1.5, 1500); t.scan(m.scan, m.w, C(y, 2)); t.tone(9, 1200); t.tone(1.5, 1500); t.scan(m.scan, m.w, C(y, 0)); break;
            case Sstv::ROBOT36: t.tone(9, 1200); t.tone(3, 1500); t.scan(88, m.w, Y(y)); t.tone(4.5, y & 1 ? 2300 : 1500); t.tone(1.5, 1900); if (y & 1) t.scan(44, m.w, B(y)); else t.scan(44, m.w, R(y)); break;
            case Sstv::ROBOT72: t.tone(9, 1200); t.tone(3, 1500); t.scan(138, m.w, Y(y)); t.tone(4.5, 1500); t.tone(1.5, 1900); t.scan(69, m.w, R(y)); t.tone(4.5, 2300); t.tone(1.5, 1900); t.scan(69, m.w, B(y)); break;
            case Sstv::PD: if (y & 1) break; t.tone(20, 1200); t.tone(2.08, 1500); t.scan(m.scan, m.w, Y(y)); t.scan(m.scan, m.w, R(y)); t.scan(m.scan, m.w, B(y)); t.scan(m.scan, m.w, Y(y + 1)); break;
        }
        for (int i = 0; i < 4000; i++) t.s.push_back(0);
        if (argc > 1 && q.vis == 8 && q.off == 0) { FILE* o = fopen(argv[1], "wb"); fwrite(t.s.data(), 4, t.s.size(), o); fclose(o); return 0; }
        Sstv d; bool ok = false; double e = 0; std::vector<float> b(64);
        for (size_t i = 0; i + 64 <= t.s.size() && !d.done; i += 64) { for (int k = 0; k < 64; k++) b[k] = t.s[i + k] + q.noise * N(g); d.feed(b); }
        if (d.done && d.mode->vis == q.vis) {
            for (int y = 0; y < m.h; y++) for (int x = 0; x < m.w; x++) { float c[3]; colour(x, y, m.w, m.h, c); for (int k = 0; k < 3; k++) e += fabs(c[k] - d.rgb[(y * m.w + x) * 3 + k]); }
            e /= 3. * m.w * m.h; ok = e < 6 + (m.kind >= Sstv::ROBOT36 ? 80 : 60) * q.noise;   // brightness+colour formats multiply the noise
            if (q.vis == 60 || q.vis == 95 || q.vis == 8) { char n[40]; snprintf(n, sizeof n, "/tmp/sstv_%d_%d.ppm", q.vis, int(q.noise * 10)); FILE* o = fopen(n, "wb"); fprintf(o, "P6 %d %d 255\n", m.w, m.h); fwrite(d.rgb.data(), 1, d.rgb.size(), o); fclose(o); }
        }
        bad += !ok; printf("%s %-10s szum %.1f zegar %+.0f ppm strojenie %+.0f Hz: blad %.1f/255 %s\n", ok ? "OK  " : "BLAD", m.name, q.noise, q.ppm, q.off, e, d.mode ? "" : "(nie wykryto)");
    }
    Sstv d; std::vector<float> b(64); int hits = 0; for (int i = 0; i < 16000 * 120 / 64; i++) { for (auto& v : b) v = N(g); d.feed(b); if (d.mode) { hits++; d.finish(); } }
    bad += hits > 0; printf("%s sam szum przez 2 minuty: %d wykryc\n", hits ? "BLAD" : "OK  ", hits);
    return bad;
}
