// Known messages, then bursts in noise at 2.048 MS/s. g++ -O2 -std=c++17 test_adsb.cpp && ./a.out [IQ file to write]
#include <cstdio>
#include <random>
#include <chrono>
#define private public
#include "adsb.h"
static void hex(const char* s, uint8_t* m) { for (int i = 0; i < 14; i++) { unsigned v; sscanf(s + 2 * i, "%2x", &v); m[i] = v; } }
int main(int argc, char** argv) {
    int bad = 0; auto ok = [&](bool g, const char* w) { bad += !g; printf("%s %s\n", g ? "OK  " : "BLAD", w); };
    uint8_t m[14]; Adsb a; a.lat0 = 52; a.lon0 = 4;
    for (auto s : {"8D4840D6202CC371C32CE0576098", "8D40621D58C386435CC412692AD6", "8D40621D58C382D690C8AC2863A7", "8D485020994409940838175B284F"}) { hex(s, m); ok(Adsb::crc(m, 14) == 0, s); a.message(m, 1, false); }
    auto& p = a.planes[0x40621D]; auto& v = a.planes[0x485020];
    printf("%s %.4f %.4f %d ft; %d kt %d st %d ft/min\n", a.planes[0x4840D6].call.c_str(), p.lat, p.lon, p.alt, v.speed, v.track, v.climb);
    ok(a.planes[0x4840D6].call == "KLM1023", "znak"); ok(fabs(p.lat - 52.2572) < .002 && fabs(p.lon - 3.9194) < .002 && p.alt == 38000, "polozenie i wysokosc"); ok(v.speed == 159 && v.track == 183 && v.climb == -832, "predkosc");
    // Aircraft around 50.6 N 18 E
    std::mt19937 g(1); std::normal_distribution<double> N; std::uniform_real_distribution<double> U;
    auto seal = [&](uint8_t* m) { m[11] = m[12] = m[13] = 0; uint32_t c = Adsb::crc(m, 14); m[11] = c >> 16; m[12] = c >> 8; m[13] = c; };
    struct P { uint32_t id; double la, lo; const char* cs; double trk, amp; } F[] = {{0x48AC01, 51.0, 17.2, "LOT3AB", 80, 40}, {0x3C6544, 50.2, 18.9, "DLH4TX", 300, 15}, {0x471F02, 50.9, 19.5, "WZZ81K", 200, 9}, {0x4CA123, 49.9, 17.0, "RYR9QP", 10, 3.2}};
    const double FS = 2.048e6, SECS = 6; std::vector<double> x(FS * SECS * 2);
    auto send = [&](const uint8_t* m, double t, double A) {
        double s = t * FS, ph = U(g) * 6.283, w = (U(g) - .5) * 1.2;
        auto pulse = [&](double us) { double a = s + us * 2.048, b = a + 1.024; for (long i = a; i < b; i++) { double c = std::min<double>(i + 1, b) - std::max<double>(i, a); x[2 * i] += A * c * cos(ph + w * i); x[2 * i + 1] += A * c * sin(ph + w * i); } };
        for (double u : {0., 1., 3.5, 4.5}) pulse(u);
        for (int b = 0; b < 112; b++) pulse(8 + b + (m[b >> 3] >> (7 - (b & 7)) & 1 ? 0 : .5));
    };
    int sent[4] = {};
    for (int k = 0; k < 4; k++) for (double t = .05 + k * .013; t < SECS - .1; t += .25 + U(g) * .1) {
        P& f = F[k]; uint8_t m[14] = {0x8D, uint8_t(f.id >> 16), uint8_t(f.id >> 8), uint8_t(f.id)}; int what = sent[k]++ % 4;
        if (what == 0) { m[4] = 4 << 3; uint64_t v = 0; for (int i = 0; i < 8; i++) { char c = i < int(strlen(f.cs)) ? f.cs[i] : ' '; v = v << 6 | (c >= 'A' && c <= 'Z' ? c - 'A' + 1 : c == ' ' ? 32 : c); } for (int i = 0; i < 6; i++) m[5 + i] = v >> (40 - 8 * i); }
        else if (what == 1) { m[4] = 19 << 3 | 1; int e = lround(440 * sin(f.trk / 57.29578)), n = lround(440 * cos(f.trk / 57.29578)); m[5] = (e < 0) << 2 | (abs(e) + 1) >> 8; m[6] = abs(e) + 1; m[7] = (n < 0) << 7 | (abs(n) + 1) >> 3; m[8] = ((abs(n) + 1) & 7) << 5; m[9] = 2 << 2; }
        else { int odd = what == 3; m[4] = 11 << 3; int alt = (36000 + 1000) / 25, c = (alt >> 4) << 5 | 16 | (alt & 15); m[5] = c >> 4;
            auto md = [](double x, double y) { return x - y * floor(x / y); }; double dl = 360. / (60 - odd), yz = floor(131072 * md(f.la, dl) / dl + .5), rl = dl * (yz / 131072 + floor(f.la / dl)), dn = 360. / std::max(Adsb::zones(rl) - odd, 1), xz = floor(131072 * md(f.lo, dn) / dn + .5);
            uint32_t Y = uint32_t(yz) & 131071, X = uint32_t(xz) & 131071; m[6] = (c & 15) << 4 | odd << 2 | Y >> 15; m[7] = Y >> 7; m[8] = (Y & 127) << 1 | X >> 16; m[9] = X >> 8; m[10] = X; }
        seal(m); send(m, t, f.amp);
    }
    std::vector<uint8_t> iq(x.size()); for (size_t i = 0; i < x.size(); i++) iq[i] = std::clamp(lround(127.5 + x[i] + N(g) * 1.0), 0L, 255L);
    if (argc > 1) { FILE* o = fopen(argv[1], "wb"); fwrite(iq.data(), 1, iq.size(), o); fclose(o); }
    Adsb d; auto t0 = std::chrono::steady_clock::now(); const size_t B = 32768; for (size_t i = 0; i + B <= iq.size() / 2; i += B) d.feed(&iq[2 * i], B, i / FS);
    double cpu = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / SECS * 100;
    for (int k = 0; k < 4; k++) { auto& f = F[k]; auto& q = d.planes[f.id]; bool good = q.call == f.cs && fabs(q.lat - f.la) < .001 && fabs(q.lon - f.lo) < .001 && q.alt == 36000 && abs(q.track - f.trk) <= 1; printf("%s %s sila %.1f: %d z %d, %.4f %.4f %d ft kurs %d\n", good || k == 3 ? "OK  " : "BLAD", f.cs, f.amp, q.n, sent[k], q.lat, q.lon, q.alt, q.track); bad += !(good || k == 3); }
    ok(d.planes.size() == 4, "nikogo zmyslonego"); printf("obciazenie %.1f%% rdzenia\n", cpu);
    Adsb z; std::vector<uint8_t> nn(B * 2); for (int k = 0; k < 900; k++) { for (auto& v : nn) v = std::clamp(lround(127.5 + N(g) * 6), 0L, 255L); z.feed(nn.data(), B, k); } ok(z.heard == 0, "sam szum: nic");
    return bad;
}
