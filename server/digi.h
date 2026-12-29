// What kind of digital transmission is it? Every system repeats its own fixed synchronisation word;
// finding that word is enough to name the system. Nothing of the content is decoded.
#pragma once
#include <vector>
#include <cmath>
#include <cstdint>
#include <cstring>

struct Digi {
    struct Word { const char* name; std::vector<float> s; int sps; float need; int hits; int frame; };  // frame: spacing in samples, 0 = any
    static const std::vector<Word>& words() {
        static const std::vector<Word> W = [] {
            std::vector<Word> w;
            auto four = [&](const char* n, uint64_t v, int bits, int sps, float need, int hits, int frame) {
                static const float L[4] = {1, 3, -1, -3};
                Word q{n, {}, sps, need, hits, frame};
                for (int i = bits - 2; i >= 0; i -= 2) q.s.push_back(L[v >> i & 3]);
                w.push_back(q);
            };
            auto two = [&](const char* n, uint64_t v, int bits, int sps, float need, int hits, int frame) {
                Word q{n, {}, sps, need, hits, frame};
                for (int i = bits - 1; i >= 0; i--) q.s.push_back(v >> i & 1 ? 1 : -1);
                w.push_back(q);
            };
            four("DMR", 0x755FD7DF75F7, 48, 10, .88f, 2, 1440);   // from a repeater; the same word upside down marks data
            four("DMR", 0x7F7D5DD57DFD, 48, 10, .88f, 2, 1440);   // from a radio
            four("DMR", 0x5D577F7757FF, 48, 10, .88f, 2, 1440);   // radio to radio
            four("DMR", 0x7DFFD5F55D5F, 48, 10, .88f, 2, 1440);
            four("P25", 0x5575F5FF77FF, 48, 10, .88f, 2, 0);
            four("C4FM (Yaesu)", 0xD471C9634D, 40, 10, .88f, 2, 4800);
            four("NXDN", 0xCDF59, 20, 20, .93f, 4, 3840);
            four("NXDN", 0xCDF59, 20, 10, .93f, 4, 1920);
            four("dPMR", 0x57FF5F75D577, 48, 20, .88f, 1, 0);
            four("dPMR", 0x5FF77D, 24, 20, .93f, 3, 3840);
            two("D-STAR", 0xAAB468, 24, 10, .9f, 2, 0);
            two("pager (POCSAG)", 0x7CD215D8, 32, 40, .88f, 2, 0);
            two("pager (POCSAG)", 0x7CD215D8, 32, 20, .88f, 2, 0);
            return w;
        }();
        return W;
    }
    static constexpr int LONG = 1300;    // samples of history the longest word needs
    std::vector<float> buf;
    long at = 0;                         // number of the sample after the buffer's end
    long prev[16] = {};
    int count[16] = {};
    const char* kind = "";
    long seen = 0;
    bool changed = false;

    void set(const char* k) { if (strcmp(k, kind)) { kind = k; changed = true; } }
    void quiet(int n) {
        at += n; buf.clear();
        if (*kind && at - seen > 48000 * 3) set("");
    }
    void feed(const std::vector<float>& a) {     // discriminator output, 48 kHz, one 4 ms block
        buf.insert(buf.end(), a.begin(), a.end());
        at += a.size();
        if (int(buf.size()) < LONG + int(a.size())) return;
        const auto& W = words();
        int end = buf.size();
        for (size_t k = 0; k < W.size(); k++) {
            const Word& w = W[k];
            int K = w.s.size(), sp = w.sps;
            float ss = 0, sm = 0;
            for (float v : w.s) { ss += v * v; sm += v; }
            ss -= sm * sm / K;
            for (int e = end - int(a.size()); e < end; e += 2) {
                float x = 0, m = 0, p = 0;
                const float* q = &buf[e - (K - 1) * sp];
                for (int i = 0; i < K; i++) { float v = q[i * sp]; x += v * w.s[i]; m += v; p += v * v; }
                p -= m * m / K; x -= m * sm / K;
                if (x * x < w.need * w.need * ss * p || p < K * 0.002f) continue;
                long now = at - (end - e), gap = now - prev[k];
                if (gap < 200) continue;         // still the same word
                bool regular = gap < 48000 * 3 && (!w.frame || abs((gap + w.frame / 2) % w.frame - w.frame / 2) <= 6);
                count[k] = regular ? count[k] + 1 : 1;
                prev[k] = now;
                if (count[k] >= w.hits) { set(w.name); seen = now; }
            }
        }
        if (*kind && at - seen > 48000 * 3) set("");
        if (end > 8 * LONG) buf.erase(buf.begin(), buf.end() - LONG);
    }
};
