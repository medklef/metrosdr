// RDS: the station's name and text, sent at 57 kHz above the sound of an FM station.
// Everything in it is locked to the 19 kHz pilot: the carrier is its third harmonic and one bit
// lasts 16 of its cycles. So the stereo decoder's pilot loop gives us both, and only the constant
// offsets (phase of the carrier, start of the bit) are left to find.
#pragma once
#include <complex>
#include <string>
#include <cstdint>
#include <cmath>
#include <algorithm>

struct Rds {
    std::complex<float> sum{0, 0}, ring[16], P{0, 0};
    float E[16] = {}, theta = 0;
    int cyc = 0, best = 0;
    bool last = false;
    // blocks
    uint32_t reg = 0;
    long bitno = 0, seen_at = -1;
    int seen_blk = -1, left = 0, expect = 0, bad = 0;
    bool synced = false, good[4] = {}, clean[4] = {};
    uint16_t blk[4] = {};
    // what the station says
    int pi = -1, pi_try = -1, pty = -1, ab = -1, ps_next = 0, rt_len = 0;
    char ps_buf[8] = {}, rt_buf[64] = {}, ps_old[8] = {};
    int ps_same = 0;       // segments received twice alike: enough for a weak station whose name stands still
    uint16_t rt_have = 0;
    std::string ps, rt;
    bool changed = false;
    long groups = 0;

    void reset() { *this = Rds(); }

    // One sample of the FM multiplex; `ph` is the pilot's phase, 0..2 pi, `wrap` when it starts a new cycle.
    void sample(float c, float s1, float c1, bool wrap) {
        if (wrap) cycle();
        float s3 = s1 * (3 - 4 * s1 * s1), c3 = c1 * (4 * c1 * c1 - 3);
        sum += std::complex<float>(c * c3, -c * s3);
    }

private:
    void cycle() {
        static const float W[16] = {.195f, .556f, .831f, .981f, .981f, .831f, .556f, .195f, -.195f, -.556f, -.831f, -.981f, -.981f, -.831f, -.556f, -.195f};
        ring[cyc] = sum; sum = 0;
        cyc = (cyc + 1) & 15;
        std::complex<float> y = 0;   // the bit that would end here
        for (int i = 0; i < 16; i++) y += ring[(cyc + i) & 15] * W[i];
        E[cyc] += (std::norm(y) - E[cyc]) * 0.004f;
        if (cyc != best) return;
        P += (y * y - P) * 0.02f;
        float t = 0.5f * std::arg(P);
        while (t - theta > M_PI / 2) t -= M_PI;
        while (t - theta < -M_PI / 2) t += M_PI;
        theta = t;
        bool now = y.real() * cosf(theta) + y.imag() * sinf(theta) > 0;
        bit(now != last);
        last = now;
        int m = std::max_element(E, E + 16) - E;
        if (m != best && E[m] > 1.15f * E[best]) best = m;
    }

    static uint16_t rem(uint32_t w) {
        for (int i = 25; i >= 10; i--) if (w >> i & 1) w ^= 0x5B9u << (i - 10);
        return w & 1023;
    }
    // offset words of blocks A, B, C, D and C'
    static uint16_t off(int k) { static const uint16_t O[5] = {0x0FC, 0x198, 0x168, 0x1B4, 0x350}; return O[k]; }

    void bit(bool b) {
        reg = (reg << 1 | b) & 0x3FFFFFF;
        bitno++;
        if (!synced) {
            uint16_t r = rem(reg);
            for (int k = 0; k < 5; k++) if (r == off(k)) {
                int q = k == 4 ? 2 : k;
                long d = bitno - seen_at;
                if (seen_blk >= 0 && d > 0 && d <= 26 * 6 && d % 26 == 0 && (seen_blk + d / 26) % 4 == q) {
                    synced = true; bad = 0; left = 26; expect = (q + 1) % 4;
                    for (auto& g : good) g = false;
                }
                seen_blk = q; seen_at = bitno;
                break;
            }
            return;
        }
        if (--left) return;
        left = 26;
        uint32_t w = reg;
        uint16_t r = rem(w);
        bool ok = r == off(expect) || (expect == 2 && r == off(4)), fixed = false;
        if (!ok) {  // one wrong bit, or two side by side, which is how differential decoding spreads an error
            uint16_t e = r ^ off(expect);
            for (int i = 0; i < 26 && !ok; i++)
                for (uint32_t p : {1u, 3u}) {
                    uint32_t v = (p << i) & 0x3FFFFFF;
                    if (rem(v) == e) { w ^= v; ok = fixed = true; break; }
                }
        }
        bad = std::max(0, bad + (ok && !fixed ? -1 : ok ? 0 : 1));
        if (bad > 25) { synced = false; seen_blk = -1; bad = 0; return; }
        good[expect] = ok; clean[expect] = ok && !fixed;
        blk[expect] = w >> 10;
        if (expect == 3) { group(); for (auto& g : good) g = false; }
        expect = (expect + 1) % 4;
    }

    void group() {
        if (clean[0]) {
            if (blk[0] == pi_try && pi != blk[0]) {
                if (pi >= 0) { ps.clear(); rt.clear(); rt_have = 0; ps_next = 0; }
                pi = blk[0]; changed = true;
            }
            pi_try = blk[0];
        }
        if (pi < 0 || !good[1] || (good[0] && blk[0] != pi)) return;
        groups++;
        int type = blk[1] >> 12, ver = blk[1] >> 11 & 1, p = blk[1] >> 5 & 31;
        if (clean[1] && p != pty) { pty = p; changed = true; }
        if (type == 0) {
            int seg = blk[1] & 3;
            if (!clean[3] || !clean[1]) { ps_next = 0; return; }
            char two[2] = {char(blk[3] >> 8), char(blk[3] & 255)};
            if (memcmp(ps_old + 2 * seg, two, 2)) { ps_same = 0; memcpy(ps_old + 2 * seg, two, 2); }
            else ps_same |= 1 << seg;
            if (ps_same == 15) {
                std::string t = text(ps_old, 8);
                if (t != ps) { ps = t; changed = true; }
            }
            if (seg != ps_next) { ps_next = 0; if (seg) return; }
            ps_buf[2 * seg] = blk[3] >> 8; ps_buf[2 * seg + 1] = blk[3] & 255;
            if (++ps_next < 4) return;
            ps_next = 0;
            std::string t = text(ps_buf, 8);
            if (t != ps) { ps = t; changed = true; }
        } else if (type == 2) {
            int flag = blk[1] >> 4 & 1, seg = blk[1] & 15, n = ver ? 2 : 4;
            if (!clean[1]) return;
            if (flag != ab) { ab = flag; rt_have = 0; rt_len = 0; std::fill(rt_buf, rt_buf + 64, ' '); }
            if ((!ver && !good[2]) || !good[3]) return;
            char q[4]; int k = 0;
            if (!ver) { q[k++] = blk[2] >> 8; q[k++] = blk[2] & 255; }
            q[k++] = blk[3] >> 8; q[k++] = blk[3] & 255;
            if (memcmp(rt_buf + seg * n, q, n) && (rt_have >> seg & 1)) { rt_have = 0; rt_len = 0; }  // some stations forget the flag
            memcpy(rt_buf + seg * n, q, n);
            rt_have |= 1 << seg;
            for (int i = 0; i < n; i++) if (q[i] == 13) rt_len = seg * n + i + 1;
            int segs = rt_len ? (rt_len - 1) / n + 1 : 16;
            uint32_t all = (1u << segs) - 1;
            if ((rt_have & all) != all) return;
            std::string t = text(rt_buf, rt_len ? rt_len - 1 : 16 * n);
            if (t != rt) { rt = t; changed = true; }
        }
    }

    static std::string text(const char* s, int n) {  // EBU Latin to UTF-8, without the padding
        static const char* HI[128] = {
            "á","à","é","è","í","ì","ó","ò","ú","ù","Ñ","Ç","Ş","ß","¡","Ĳ", "â","ä","ê","ë","î","ï","ô","ö","û","ü","ñ","ç","ş","ğ","ı","ĳ",
            "ª","α","©","‰","Ğ","ě","ň","ő","π","€","£","$","←","↑","→","↓", "º","¹","²","³","±","İ","ń","ű","µ","¿","÷","°","¼","½","¾","§",
            "Á","À","É","È","Í","Ì","Ó","Ò","Ú","Ù","Ř","Č","Š","Ž","Ð","Ŀ", "Â","Ä","Ê","Ë","Î","Ï","Ô","Ö","Û","Ü","ř","č","š","ž","đ","ŀ",
            "Ã","Å","Æ","Œ","ŷ","Ý","Õ","Ø","Þ","Ŋ","Ŕ","Ć","Ś","Ź","Ŧ","ð", "ã","å","æ","œ","ŵ","ý","õ","ø","þ","ŋ","ŕ","ć","ś","ź","ŧ"," "};
        std::string o;
        for (int i = 0; i < n; i++) {
            uint8_t c = s[i];
            if (c >= 128) o += HI[c - 128];
            else if (c > 32 && c < 127) o += char(c);
            else if (!o.empty() && o.back() != ' ') o += ' ';
        }
        while (!o.empty() && o.back() == ' ') o.pop_back();
        return o;
    }
};
