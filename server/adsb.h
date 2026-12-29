// ADS-B: aircraft tell everybody who and where they are, on 1090 MHz, in bursts of 120 us.
// A burst: preamble pulses at 0, 1, 3.5 and 4.5 us, then from 8 us on 112 bits of 1 us, "1" = pulse in the first half.
#pragma once
#include <vector>
#include <map>
#include <string>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <algorithm>

struct Adsb {
    struct Fix { double lat = 0, lon = 0, t = -1e9; };           // raw CPR values, 0..1
    struct Plane {
        std::string call; double lat = 0, lon = 0, pos = -1e9, seen = 0; int alt = -9999, speed = -1, track = -1, climb = 0, n = 0, odd_one = 0;
        Fix cpr[2];
    };
    std::map<uint32_t, Plane> planes;
    long heard = 0;                   // good messages so far
    double lat0 = 0, lon0 = 0;           // where the receiver stands (--home); anything farther than FAR from it is a mistake
    static constexpr double FAR = 600;  // km
    static constexpr double US = 2.048; // samples in a microsecond

    static uint32_t crc(const uint8_t* m, int n) {
        static const std::vector<uint32_t> T = [] {
            std::vector<uint32_t> t(256);
            for (uint32_t i = 0; i < 256; i++) { uint32_t c = i << 16; for (int k = 0; k < 8; k++) c = c & 0x800000 ? (c << 1) ^ 0xFFF409 : c << 1; t[i] = c & 0xffffff; }
            return t;
        }();
        uint32_t c = 0;
        for (int i = 0; i < n - 3; i++) c = ((c << 8) ^ T[((c >> 16) ^ m[i]) & 255]) & 0xffffff;
        return c ^ (m[n - 3] << 16 | m[n - 2] << 8 | m[n - 1]);
    }
    static double km(double la, double lo, double lb, double lp) {
        double r = M_PI / 180, x = (lp - lo) * r * cos((la + lb) / 2 * r), y = (lb - la) * r;
        return 6371 * sqrt(x * x + y * y);
    }

    void feed(const uint8_t* iq, size_t n, double now) {          // n complex samples, unsigned 8 bit
        static const std::vector<uint16_t> Q = [] { std::vector<uint16_t> q(256); for (int i = 0; i < 256; i++) q[i] = lround((i - 127.5) * (i - 127.5)); return q; }();
        for (size_t i = 0; i < n; i++) p.push_back(sqrtf(Q[iq[2 * i]] + Q[iq[2 * i + 1]]));
        const size_t need = 250;
        if (p.size() < need + 2) return;
        size_t i = 1;
        for (; i + need < p.size(); i++) {
            const float* m = &p[i];
            float low = m[5] + m[6] + m[12] + m[13] + m[14], top = std::min(std::min(std::max(m[0], m[1]), std::max(m[2], m[3])), std::min(std::max(m[7], m[8]), std::max(m[9], m[10])));
            if (top * 5 < low * 1.5f || top < 2.5f) continue;
            i += burst(i, now);
        }
        p.erase(p.begin(), p.begin() + i - 1);
        for (auto k = planes.begin(); k != planes.end();) now - k->second.seen > 120 ? k = planes.erase(k) : ++k;
    }

    bool message(const uint8_t* m, double now, bool mended) {
        uint32_t id = m[1] << 16 | m[2] << 8 | m[3];
        if (mended && !planes.count(id)) {                        // one repaired message must not invent an aircraft
            double& t = maybe[id];
            bool again = t && now - t < 20;
            t = now;
            if (maybe.size() > 1000) maybe.clear();
            if (!again) return false;
        }
        Plane& a = planes[id];
        a.seen = now; a.n++; heard++;
        if (a.n == 1) maybe.erase(id);
        const uint8_t* e = m + 4;
        int type = e[0] >> 3;
        if (type >= 1 && type <= 4) {
            static const char* C = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ##### ###############0123456789######";
            uint64_t v = 0;
            for (int i = 1; i < 7; i++) v = v << 8 | e[i];
            std::string s;
            for (int i = 0; i < 8; i++) s += C[v >> (42 - 6 * i) & 63];
            while (!s.empty() && s.back() == ' ') s.pop_back();
            if (s.find('#') == std::string::npos) a.call = s;
        } else if ((type >= 9 && type <= 18) || (type >= 20 && type <= 22)) {
            int alt = e[1] << 4 | e[2] >> 4;
            if (type < 19 && alt & 16) a.alt = ((alt >> 5) << 4 | (alt & 15)) * 25 - 1000;   // feet
            int odd = e[2] >> 2 & 1;
            a.cpr[odd] = {((e[2] & 3) << 15 | e[3] << 7 | e[4] >> 1) / 131072.0, ((e[4] & 1) << 16 | e[5] << 8 | e[6]) / 131072.0, now};
            place(a, odd, now);
        } else if (type == 19 && ((e[0] & 7) == 1 || (e[0] & 7) == 2)) {
            int k = (e[0] & 7) == 2 ? 4 : 1, ew = (e[1] & 3) << 8 | e[2], ns = (e[3] & 127) << 3 | e[4] >> 5, r = (e[4] & 7) << 6 | e[5] >> 2;
            if (ew && ns) {
                double x = (ew - 1) * k * (e[1] & 4 ? -1 : 1), y = (ns - 1) * k * (e[3] & 128 ? -1 : 1);
                a.speed = lround(hypot(x, y));
                a.track = (lround(atan2(x, y) * 180 / M_PI) + 360) % 360;
            }
            if (r) a.climb = (r - 1) * 64 * (e[4] & 8 ? -1 : 1);
        }
        return true;
    }

    std::string json(double now) const {
        std::string s = "[";
        for (auto& [id, a] : planes) {
            if (a.n < 2) continue;
            char b[200];
            snprintf(b, sizeof b, "%s[\"%06X\",\"%s\",%.4f,%.4f,%d,%d,%d,%d,%d,%d]", s.size() > 1 ? "," : "", id, a.call.c_str(), a.lat, a.lon, a.alt, a.speed, a.track, a.climb,
                     int(now - a.seen), a.pos < 0 ? -1 : int(now - a.pos));
            s += b;
        }
        return s + "]";
    }

private:
    std::vector<float> p;                                          // amplitudes; noise is equally strong at all of them
    std::map<uint32_t, double> maybe;                              // seen only in repaired messages

    // The 112 bits after a preamble that starts at t: the most likely sequence, how certain every bit
    // is, and how badly the samples fit. A sample may hold the end of one bit and the start of the next.
    float explain(double t, float floor2, uint8_t* m, float* sure) const {
        float A = 0;
        for (int b = 0; b < 40; b++) { long k = t + (8 + b) * US; A += std::max(std::max(p[k], p[k + 1]), p[k + 2]) / 40; }
        float cost[112][2][2];                                      // bit, the one before, its value
        for (int b = 0; b < 112; b++) {
            double s = t + (8 + b) * US;
            long k0 = std::floor(s), k1 = std::floor(s + US);
            for (int was = 0; was < 2; was++) for (int is = 0; is < 2; is++) {
                float e = 0;
                for (long k = k0; k < k1; k++) {
                    auto lap = [&](double a) { return float(std::max(0.0, std::min<double>(k + 1, a + US / 2) - std::max<double>(k, a))); };
                    float c = lap(is ? s : s + US / 2) + (b && !was ? lap(s - US / 2) : 0);
                    float d = p[k] - sqrtf(floor2 + A * A * c * c);
                    e += d * d;
                }
                cost[b][was][is] = e;
            }
        }
        float fw[113][2], bw[113][2] = {};
        fw[0][0] = fw[0][1] = 0;                                    // costs up to and including bit b-1, by its value
        for (int b = 0; b < 112; b++) for (int is = 0; is < 2; is++) fw[b + 1][is] = std::min(fw[b][0] + cost[b][0][is], fw[b][1] + cost[b][1][is]);
        for (int b = 111; b > 0; b--) for (int was = 0; was < 2; was++) bw[b][was] = std::min(cost[b][was][0] + bw[b + 1][0], cost[b][was][1] + bw[b + 1][1]);
        memset(m, 0, 14);
        for (int b = 0; b < 112; b++) {
            float zero = fw[b + 1][0] + bw[b + 1][0], one = fw[b + 1][1] + bw[b + 1][1];
            if (one < zero) m[b >> 3] |= 128 >> (b & 7);
            sure[b] = fabsf(one - zero);
        }
        return std::min(fw[112][0], fw[112][1]);
    }
    // Tries a burst that starts near sample i; returns how many samples to jump.
    size_t burst(size_t i, double now) {
        // What the preamble looks like in power when it begins a fraction of a sample later.
        static constexpr int PH = 16, LEN = 18;
        static const std::vector<float> shape = [] {
            std::vector<float> w(PH * LEN);
            for (int f = 0; f < PH; f++) {
                float* q = &w[f * LEN]; float mean = 0, norm = 0;
                for (double u : {0., 1., 3.5, 4.5}) {
                    double a = f * 2.0 / PH + u * US, b = a + US / 2;
                    for (int k = 0; k < LEN; k++) { double c = std::max(0.0, std::min<double>(k + 1, b) - std::max<double>(k, a)); q[k] += c * c; }
                }
                for (int k = 0; k < LEN; k++) mean += q[k] / LEN;
                for (int k = 0; k < LEN; k++) { q[k] -= mean; norm += q[k] * q[k]; }
                for (int k = 0; k < LEN; k++) q[k] /= sqrtf(norm);
            }
            return w;
        }();
        const float* q = &p[i - 1];
        float mean = 0, norm = 0, score[PH], floor2 = 0;
        for (int k = 0; k < LEN; k++) { mean += q[k] / LEN; norm += q[k] * q[k]; }
        norm = sqrtf(std::max(norm - LEN * mean * mean, 1e-6f));
        for (int f = 0; f < PH; f++) { score[f] = 0; for (int k = 0; k < LEN; k++) score[f] += shape[f * LEN + k] * q[k]; }
        int top = std::max_element(score, score + PH) - score;
        if (score[top] < 0.72f * norm) return 0;
        for (int k : {12, 13, 14, 15}) floor2 += q[k] * q[k] / 4;     // the noise in the gap behind the preamble
        // Every bit has a pulse, so all 112 of them tell where the samples lie: take the best explained position.
        float cost[9], sure[112]; int phase[9]; uint8_t m[14];
        for (int c = 0; c < 9; c++) { phase[c] = top + c - 4; cost[c] = explain(i - 1 + phase[c] * 2.0 / PH, floor2, m, sure); }
        for (int c = 0; c < 2; c++) {
            int k = std::min_element(cost, cost + 9) - cost;
            cost[k] = 1e30f;
            explain(i - 1 + phase[k] * 2.0 / PH, floor2, m, sure);
            int df = m[0] >> 3;
            if (df != 17 && df != 18) continue;
            if (df == 18 && (m[0] & 7) > 1) continue;
            uint32_t s = crc(m, 14);
            if (!s) { message(m, now, false); return 240; }
            int weak[6];                                         // repair one or two of the least certain bits
            for (int k = 0; k < 6; k++) { weak[k] = std::min_element(sure + 5, sure + 112) - sure; sure[weak[k]] = 1e30f; }
            for (int a = 0; a < 6; a++) for (int b = a; b < 6; b++) {
                uint8_t q[14]; memcpy(q, m, 14);
                q[weak[a] >> 3] ^= 128 >> (weak[a] & 7);
                if (b != a) q[weak[b] >> 3] ^= 128 >> (weak[b] & 7);
                if (!crc(q, 14) && message(q, now, true)) return 240;
            }
        }
        return 0;
    }

    static int zones(double lat) {                                // longitude zones at a latitude
        lat = fabs(lat);
        if (lat < 1e-6) return 59;
        if (lat > 87) return lat > 87.0000001 ? 1 : 2;
        double a = 1 - cos(M_PI / 30), b = cos(M_PI / 180 * lat);
        return floor(2 * M_PI / acos(1 - a / (b * b)));
    }
    void place(Plane& a, int odd, double now) {
        const Fix &e = a.cpr[0], &o = a.cpr[1];
        if (fabs(e.t - o.t) > 10) return;
        auto mod = [](double x, double y) { return x - y * floor(x / y); };
        double j = floor(59 * e.lat - 60 * o.lat + 0.5), le = 6.0 * (mod(j, 60) + e.lat), lo = 360.0 / 59 * (mod(j, 59) + o.lat);
        if (le >= 270) le -= 360;
        if (lo >= 270) lo -= 360;
        if (zones(le) != zones(lo)) return;
        double lat = odd ? lo : le;
        int nl = zones(lat), ni = std::max(nl - odd, 1);
        double m = floor(e.lon * (nl - 1) - o.lon * nl + 0.5), lon = 360.0 / ni * (mod(m, ni) + (odd ? o.lon : e.lon));
        if (lon >= 180) lon -= 360;
        if ((lat0 || lon0) && km(lat, lon, lat0, lon0) > FAR) return;
        if (now - a.pos < 60 && km(lat, lon, a.lat, a.lon) > 3 + 0.4 * (now - a.pos) && ++a.odd_one < 3) return;   // a jump: wait until it repeats
        a.odd_one = 0;
        a.lat = lat; a.lon = lon; a.pos = now;
    }
};
