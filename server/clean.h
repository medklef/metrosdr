// Making it easier to listen: noise reduction, automatic notch, noise blanker, voice clarity.
#pragma once

struct CleanSet { int nr = 0; bool notch = false, blank = false, voice = false, automatic = false; int tone = 0; };  // tone: the listener's taste, + brighter

struct RealFft {
    int n;
    fftwf_plan fwd, inv;
    explicit RealFft(int n_, unsigned how = FFTW_MEASURE) : n(n_) {
        std::vector<float, FftwAlloc<float>> a(n);
        cvec b(n / 2 + 1);
        fwd = fftwf_plan_dft_r2c_1d(n, a.data(), (fftwf_complex*)b.data(), how);
        inv = fftwf_plan_dft_c2r_1d(n, (fftwf_complex*)b.data(), a.data(), how);
    }
};
static RealFft *g_r16, *g_r48;  // 32 ms at 16 and 48 kHz

// Works on 32 ms windows, a new one every 8 ms, and delays the sound by those 32 ms.
struct Cleaner {
    using rvec = std::vector<float, FftwAlloc<float>>;
    enum Kind { VOICE, MUSIC_SUM, MUSIC_DIFF };
    const RealFft* fft = nullptr;
    int n = 0, hop = 0, bins = 0, frames = 0;
    Kind kind = VOICE;
    float hz = 0;
    rvec t;
    cvec X, Y;
    std::vector<float> w, in, out, out2;     // window, input history, overlap-add of both outputs
    std::vector<float> S, lo, lo2, N, prev, G, depth, tone, eq, tmp;
    std::vector<float> qi, qo, qo2;          // waiting samples
    CleanSet set;
    // Automatic: how strong the cleaning is now, and what it is judged by.
    float now = 0, want = 0, peak = 0, lift = 0;
    bool may_lift = false;
    // Noise reduction takes more from the weak treble of a voice than from its strong bass, which
    // makes it boomy. Compare every band before and after, while somebody speaks, and give it back.
    static constexpr int BANDS = 5;
    float before[BANDS], after[BANDS], back[BANDS];   // back: dB returned to each band
    std::vector<float> even;
    // Tone: transmitters and voices differ a lot in bass. Measure the balance of the voice being heard
    // and pull it towards one that is easy to understand, whoever speaks.
    static constexpr int TONES = 5;
    float heard[TONES], tune[TONES], full = 0;       // power of each band; its correction and the common gain, dB
    int spoken = 0;
    float strength = 1;      // FM voices need a little less
    std::vector<float> curve;
    int tones = 0;

    void start(int rate, Kind k) {
        fft = rate == 48000 ? g_r48 : g_r16;
        kind = k;
        n = fft->n; hop = n / 4; bins = n / 2 + 1;
        hz = float(rate) / n;
        t.assign(n, 0); X.assign(bins, cf(0, 0)); Y = X;
        w.resize(n);
        for (int i = 0; i < n; i++) w[i] = 0.5f - 0.5f * cosf(2 * PI * i / n);
        in.assign(n, 0); out.assign(n, 0); out2.assign(n, 0);
        S.assign(bins, 0); lo = lo2 = N = prev = tone = tmp = S;
        G.assign(bins, 1); depth = eq = G;
        qi.clear(); qo.clear(); qo2.clear();
        frames = tones = 0;
        now = want = kind == VOICE ? 40 : 0;
        peak = 12; lift = 0;
        std::fill(before, before + BANDS, 0.f); std::fill(after, after + BANDS, 0.f); std::fill(back, back + BANDS, 0.f);
        even.assign(bins, 1); curve = even;
        std::fill(heard, heard + TONES, 0.f); std::fill(tune, tune + TONES, 0.f);
        full = 0; spoken = 0;
        for (int i = 0; i < bins; i++) {
            float f = i * hz, db = f < 150 ? -12 : f < 300 ? -12 + (f - 150) / 150 * 10 : f < 800 ? -2 : f < 1800 ? -2 + (f - 800) / 1000 * 8 : f < 3400 ? 6 : 3;
            eq[i] = powf(10, db / 20);
        }
        shape();
    }
    // How far each frequency may be turned down. In music long notes look like noise, so there
    // only the hiss is touched: the treble, and the stereo difference where most of it sits.
    void shape() {
        for (int i = 0; i < bins; i++) {
            float f = i * hz, part = kind == VOICE ? 1 : kind == MUSIC_SUM ? std::clamp((f - 3000) / 3000, 0.f, 1.f) : std::clamp((f - 500) / 1000, 0.f, 1.f);
            depth[i] = powf(10, -(set.automatic ? now : set.nr) * 0.28f * part / 20);  // up to 28 dB
        }
    }

    // The weaker the voice against the noise, the more noise is taken away; a muffled voice gets
    // its consonants lifted. Everything moves slowly, so the changes themselves are not heard.
    void judge() {
        if (kind == VOICE) {
            float p = 0, q = 1e-20f;
            for (int i = int(250 / hz); i < int(2700 / hz); i++) { p += S[i]; q += N[i]; }
            float db = 10 * log10f(p / q + 1e-6f);
            peak = std::max(peak - 0.008f, peak + (db - peak) * 0.2f);  // falls 1 dB a second
            want = std::clamp(70 - (peak - 4) * 2.6f, 0.f, 65.f);
        }
        now += (want - now) * 0.01f;
        if (frames % 16 == 0) shape();
    }

    static constexpr float EDGE[TONES + 1] = {90, 300, 700, 1200, 1800, 2900};
    void voice_tone() {
        for (int b = 0; b < TONES; b++) {
            float v = 0;
            for (int i = int(EDGE[b] / hz) + 1; i <= int(EDGE[b + 1] / hz); i++) if (!(tone[i] || tone[i - 1] || tone[i + 1])) v += std::norm(X[i]) * G[i] * G[i] * even[i] * even[i];
            heard[b] += (v - heard[b]) * std::max(0.006f, 1.f / (spoken + 1));
        }
        spoken++;
    }
    void set_curve() {
        static const float goal[TONES] = {-12, -3, 0, 1, 1};   // dB of each band against the others
        static const float taste[TONES] = {-1, -1, -0.3f, 0.6f, 1};
        if (spoken < 40) return;
        float part = may_lift ? strength : peak < 20 ? 0.6f : 0.f;  // strong AM may be music: leave it alone
        float db[TONES], mid = 0, was = 0, is = 0;
        for (int b = 0; b < TONES; b++) db[b] = 10 * log10f(heard[b] + 1e-20f) - goal[b];
        for (int b = 1; b < TONES; b++) mid += db[b] / (TONES - 1);
        for (int b = 0; b < TONES; b++) {
            float want = std::clamp((mid - db[b]) * 0.8f, -9.f, 5.f) * part + (part > 0 ? set.tone * taste[b] : 0.f);
            tune[b] += (want - tune[b]) * 0.1f;
            was += heard[b]; is += heard[b] * powf(10, tune[b] / 10);
        }
        full += (std::clamp(10 * log10f((was + 1e-20f) / (is + 1e-20f)), -6.f, 8.f) - full) * 0.1f;  // as loud as before
        lift = std::clamp(-tune[1] / 10, 0.f, 1.f);
        for (int i = 0; i < bins; i++) {
            float f = i * hz, d = tune[TONES - 1];
            for (int b = 0; b < TONES; b++) {
                float m = (EDGE[b] + EDGE[b + 1]) / 2;
                if (f > m) continue;
                if (!b) d = tune[0];
                else { float m0 = (EDGE[b - 1] + EDGE[b]) / 2; d = tune[b - 1] + (tune[b] - tune[b - 1]) * (f - m0) / (m - m0); }
                break;
            }
            curve[i] = powf(10, (d + full) / 20);
        }
    }

    void balance() {
        static const float edge[BANDS + 1] = {250, 700, 1200, 1800, 2400, 3200};
        float p[BANDS], q[BANDS], all = 0, noise = 1e-20f;
        for (int b = 0; b < BANDS; b++) {
            p[b] = q[b] = 0;
            for (int i = int(edge[b] / hz); i < int(edge[b + 1] / hz); i++) {
                float v = std::norm(X[i]);
                p[b] += v - N[i]; q[b] += v * G[i] * G[i];
                all += v; noise += N[i];
            }
        }
        if (all > 2.5f * noise) voice_tone();
        if (all > 2.5f * noise)
            for (int b = 0; b < BANDS; b++) { before[b] += (p[b] - before[b]) * 0.008f; after[b] += (q[b] - after[b]) * 0.008f; }
        if (frames % 16) return;
        set_curve();
        float lost[BANDS];
        for (int b = 0; b < BANDS; b++)
            lost[b] = before[b] > 0 && after[b] > 0 ? std::clamp(10 * log10f(before[b] / after[b]), 0.f, 12.f) : 0.f;
        for (int b = 0; b < BANDS; b++) back[b] += (std::clamp(lost[b] - lost[0], 0.f, 8.f) - back[b]) * 0.15f;
        for (int i = 0; i < bins; i++) {
            float f = i * hz, d = back[BANDS - 1];
            for (int b = 0; b < BANDS; b++) {
                float mid = (edge[b] + edge[b + 1]) / 2;
                if (f > mid) continue;
                if (!b) d = back[0];
                else { float m0 = (edge[b - 1] + edge[b]) / 2; d = back[b - 1] + (back[b] - back[b - 1]) * (f - m0) / (mid - m0); }
                break;
            }
            even[i] = powf(10, d / 20);
        }
    }

    static float expint(float x) {  // E1, good to about 1 %
        if (x < 1) return -logf(x) - 0.57721566f + x * (0.99999193f - x * (0.24991055f - x * (0.05519968f - x * 0.00976004f)));
        return expf(-x) / x * (x * x + 2.334733f * x + 0.250621f) / (x * x + 3.330657f * x + 1.681534f);
    }

    void frame() {
        for (int i = 0; i < n; i++) t[i] = in[i] * w[i];
        fftwf_execute_dft_r2c(fft->fwd, t.data(), (fftwf_complex*)X.data());
        frames++;
        // Noise is what stays in each frequency for more than a second: follow the minimum of the
        // smoothed power, and average the noise whenever the power is not far above that minimum.
        bool turn = frames % 100 == 0;
        for (int i = 0; i < bins; i++) {
            float p = std::norm(X[i]) + 1e-20f;
            S[i] = frames == 1 ? p : S[i] + (p - S[i]) * 0.2f;
            if (frames < 8) lo[i] = lo2[i] = S[i];
            lo[i] = std::min(lo[i], S[i]);
            lo2[i] = std::min(lo2[i], S[i]);
            if (turn) { lo[i] = lo2[i]; lo2[i] = S[i]; }
            if (frames < 8) N[i] = S[i];
            else if (S[i] < 4.5f * lo[i]) N[i] += (p - N[i]) * 0.06f;
            N[i] = std::min(N[i], 4.f * lo[i]);
        }
        if (set.automatic) judge();
        // A whistle is steady like noise but far narrower: it stands out from both sides.
        if (set.notch && kind == VOICE) {
            auto med = [&](int a, int b) {
                a = std::max(a, 0); b = std::min(b, bins);
                if (b - a < 4) return 0.f;
                tmp.assign(N.begin() + a, N.begin() + b);
                std::nth_element(tmp.begin(), tmp.begin() + tmp.size() / 2, tmp.end());
                return tmp[tmp.size() / 2];
            };
            if (frames % 8 == 0 && frames > 60) {
                tones = 0;
                for (int i = 3; i < bins - 3; i++) {
                    float side = std::max(med(i - 14, i - 3), med(i + 4, i + 15));
                    tone[i] = N[i] > (tone[i] > 0 ? 5 : 10) * side && lo[i] > 0.12f * N[i];
                    if (tone[i] && !tone[i - 1]) tones++;
                }
            }
        } else { std::fill(tone.begin(), tone.end(), 0.f); tones = 0; }

        for (int i = 0; i < bins; i++) {
            float g = 1;
            if (set.automatic || set.nr > 0) {
                float post = std::min(std::norm(X[i]) / (N[i] * 1.15f + 1e-20f), 1000.f);
                float prio = std::max(0.97f * prev[i] + 0.03f * std::max(post - 1, 0.f), 0.003f);
                float r = prio / (1 + prio);
                g = std::min(1.f, r * expf(0.5f * expint(std::max(r * post, 1e-4f))));  // log-spectral amplitude estimator
                prev[i] = g * g * post;
                g = std::max(g, depth[i]);
            }
            G[i] = g;
        }
        if (set.automatic && kind == VOICE) balance();
        for (int i = 0; i < bins; i++) {
            float g = i && i < bins - 1 ? 0.25f * G[i - 1] + 0.5f * G[i] + 0.25f * G[i + 1] : G[i];
            float keep = tone[i] || (i && tone[i - 1]) || (i < bins - 1 && tone[i + 1]) ? 0.f : 1.f;
            cf v = X[i] * (keep / (1.5f * n));  // 1.5: sum of the squared, overlapping windows
            Y[i] = v;
            float e = kind != VOICE ? 1.f : set.automatic ? even[i] : set.voice ? eq[i] : 1.f;
            if (set.automatic && e > 1) e = 1 + (e - 1) * std::min(1.f, 1.6f * g);  // lift the voice, not the noise between words
            if (set.automatic && kind == VOICE) e *= curve[i] > 1 ? 1 + (curve[i] - 1) * std::min(1.f, 2.2f * g * g) : curve[i];
            X[i] = v * g * e;
        }
        overlap(X, out, qo);
        overlap(Y, out2, qo2);
    }
    void overlap(cvec& Z, std::vector<float>& acc, std::vector<float>& q) {
        fftwf_execute_dft_c2r(fft->inv, (fftwf_complex*)Z.data(), t.data());
        for (int i = 0; i < n; i++) acc[i] += t[i] * w[i];
        q.insert(q.end(), acc.begin(), acc.begin() + hop);
        std::copy(acc.begin() + hop, acc.end(), acc.begin());
        std::fill(acc.end() - hop, acc.end(), 0.f);
    }

    // Cleans v in place. `ref` gets the same sound with only the whistles removed: the volume
    // control has to go by that, or it would turn the noise up again in every pause.
    void run(std::vector<float>& v, std::vector<float>* ref) {
        qi.insert(qi.end(), v.begin(), v.end());
        size_t at = 0;
        for (; qi.size() - at >= size_t(hop); at += hop) {
            std::copy(in.begin() + hop, in.end(), in.begin());
            std::copy(qi.begin() + at, qi.begin() + at + hop, in.end() - hop);
            frame();
        }
        qi.erase(qi.begin(), qi.begin() + at);
        auto take = [&](std::vector<float>& q, std::vector<float>& d) {
            size_t m = v.size();
            d.resize(m);
            if (q.size() < m) q.insert(q.begin(), m - q.size(), 0.f);
            std::copy(q.begin(), q.begin() + m, d.begin());
            q.erase(q.begin(), q.begin() + m);
        };
        if (ref) take(qo2, *ref); else qo2.clear();
        take(qo, v);
    }
};

// Removes clicks (ignition, switches, electric fences) before the narrow filter smears them out.
// A click fills the whole channel at once, speech only its middle, so look at the edges.
struct Blanker {
    static constexpr int D = 24, R = 7;    // delay and half-width of the hole, samples at 16 kHz
    std::vector<cf> b = std::vector<cf>(D + 2);
    std::vector<int> hit;
    float avg = 0;
    int busy = 0, count = 0;               // count: clicks removed so far

    void run(std::vector<cf>& x) {
        int n = x.size(), h = D + 2;
        b.resize(h + n);
        std::copy(x.begin(), x.end(), b.begin() + h);
        for (int& i : hit) i -= n;
        while (!hit.empty() && hit.front() < -R) hit.erase(hit.begin());
        for (int i = h; i < h + n; i++) {
            float e = std::abs(b[i] - 2.f * b[i - 1] + b[i - 2]);
            if (avg == 0) avg = e;
            bool click = e > 5 * avg;
            avg += (std::min(e, 3 * avg) - avg) * 0.004f;
            busy = std::max(0, busy - 1);
            if (click && busy < 400) { hit.push_back(i - 1); busy += 12; count++; }  // not on signals that are all clicks
        }
        // Bridge every hole with a straight line between the good samples on both sides.
        for (size_t k = 0; k < hit.size();) {
            int a = hit[k] - R, e = hit[k] + R;
            for (k++; k < hit.size() && hit[k] - R <= e; k++) e = hit[k] + R;
            if (e >= h + n) break;         // not complete yet, the delay covers it
            a = std::max(a, 1);
            cf p = b[a - 1], q = b[e];
            for (int i = a; i < e; i++) b[i] = p + (q - p) * (float(i - a + 1) / (e - a + 1));
            hit.erase(hit.begin(), hit.begin() + k);
            k = 0;
        }
        std::copy(b.begin() + 2, b.begin() + 2 + n, x.begin());
        std::copy(b.end() - h, b.end(), b.begin());
        b.resize(h);
    }
};
