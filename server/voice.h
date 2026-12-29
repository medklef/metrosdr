// Is a single-sideband voice tuned exactly? A voice consists of a pitch and its multiples. Tuned a
// little off, all of them move by the same number of hertz, stop being multiples, and the voice
// sounds metallic. So look for the shift at which the multiples fit best, over many syllables:
// one syllable fits several shifts, but the pitch moves and only the true shift keeps fitting.
#pragma once

struct VoiceTune {
    static constexpr int W = 1024, HOP = 512, Z = 4096, BINS = 770, BOX = 38;  // 16 kHz, bins of 3.9 Hz
    static constexpr int SH = 101, PITCH = 78;                                 // -500..500 Hz, 85..270 Hz
    struct Comb { int at, n; float norm; };
    static const RealFft& fft() { static RealFft f(Z, FFTW_ESTIMATE);  // measuring takes over a minute
        return f; }
    static const std::vector<Comb>& combs(const std::vector<int>** bins) {
        static std::vector<int> b;
        static std::vector<Comb> c;
        if (c.empty())
            for (int s = 0; s < SH; s++)
                for (int p = 0; p < PITCH; p++) {
                    double f0 = 85 * exp(0.015 * p), f = s * 10 - 500;
                    int at = b.size();
                    for (int k = 0; k < 40; k++, f += f0)
                        if (f > 250 && f < 2300) b.push_back(lround(f * Z / 16000));
                    int n = b.size() - at;
                    c.push_back({at, n, 1 / sqrtf(std::max(n, 1))});
                }
        *bins = &b;
        return c;
    }
    static void prepare() { const std::vector<int>* b; fft(); combs(&b); }

    std::vector<float> in, X = std::vector<float>(BINS), mean = std::vector<float>(BINS), sum = std::vector<float>(SH);
    std::vector<float, FftwAlloc<float>> t;
    cvec F;
    float now[W];
    int frames = 0, voiced = 0, quiet = 0, last = 9999, agree = 0;
    double vfo = 0;

    void reset(double f) {
        vfo = f; in.clear(); frames = voiced = quiet = agree = 0; last = 9999;
        std::fill(sum.begin(), sum.end(), 0.f); std::fill(mean.begin(), mean.end(), 0.f);
    }

    // Returns true when sure; `off` is how many hertz too high the sound is.
    bool feed(const std::vector<float>& a, int& off) {
        in.insert(in.end(), a.begin(), a.end());
        bool done = false;
        while (int(in.size()) >= W) {
            std::copy(in.begin(), in.begin() + W, now);
            in.erase(in.begin(), in.begin() + HOP);  // first: frame() may reset everything
            done |= frame(off);
        }
        return done;
    }

    bool frame(int& off) {
        t.assign(Z, 0.f); F.resize(Z / 2 + 1);
        for (int i = 0; i < W; i++) t[i] = now[i] * (0.5f - 0.5f * cosf(2 * PI * i / W));
        fftwf_execute_dft_r2c(fft().fwd, t.data(), (fftwf_complex*)F.data());
        float run[BINS + 1]; run[0] = 0;
        for (int i = 0; i < BINS; i++) { X[i] = sqrtf(std::abs(F[i])); run[i + 1] = run[i] + X[i]; }
        // Keep only what stands out from its surroundings and does not stay in place like a whistle.
        frames++;
        float k = std::max(0.012f, 1.f / frames);
        for (int i = 0; i < BINS; i++) {
            int l = std::max(0, i - BOX), r = std::min(BINS, i + BOX + 1);
            float v = X[i] / ((run[r] - run[l]) / (r - l) + 1e-12f) - 1;
            mean[i] += (v - mean[i]) * k;
            X[i] = v - std::max(mean[i], 0.f);
        }
        if (frames < 30) return false;
        const std::vector<int>* b;
        const auto& c = combs(&b);
        float s[SH], top = 0;
        for (int i = 0; i < SH; i++) {
            s[i] = 0;
            for (int p = 0; p < PITCH; p++) {
                const Comb& q = c[i * PITCH + p];
                float v = 0;
                for (int j = q.at; j < q.at + q.n; j++) v += X[(*b)[j]];
                s[i] = std::max(s[i], v * q.norm);
            }
            top = std::max(top, s[i]);
        }
        if (top < 1.2f) { if (++quiet > 400) reset(vfo); return false; }  // noise alone hardly ever gets there
        quiet = 0;
        float m[SH]; std::copy(s, s + SH, m);
        std::nth_element(m, m + SH / 2, m + SH);
        for (int i = 0; i < SH; i++) sum[i] = sum[i] * 0.985f + s[i] - m[SH / 2];
        if (++voiced < 14 || voiced % 7) return false;
        int at = std::max_element(sum.begin(), sum.end()) - sum.begin();
        float other = 1e-9f;
        for (int i = 0; i < SH; i++) if (abs(i - at) > 4) other = std::max(other, sum[i]);
        int e = at * 10 - 500;
        bool sure = sum[at] > 1.3f * other && at > 1 && at < SH - 2;
        agree = sure && abs(e - last) <= 10 ? agree + 1 : 0;
        last = sure ? e : 9999;
        off = e;
        return agree >= 1;
    }
};
