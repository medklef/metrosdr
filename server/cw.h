// Morse decoder. One CwChannel per station, fed every 4 ms from the shared FFT.
#pragma once
#include <deque>
#include <map>
#include <string>

struct CwDecoder {
    static constexpr float TICK = 0.004f;
    float peak = 0, flr = 0;
    bool on = false;
    int run = 0;                       // ticks since the last change
    int start = 0;
    std::deque<int> marks, gaps;       // recent lengths, to learn the operator's speed
    std::vector<int> waiting;          // +mark / -gap, kept until the speed is known
    float dot = 0;                     // ticks
    std::string sym, text;
    bool spaced = true;

    static char lookup(const std::string& s) {
        static const std::map<std::string, char> T = {
            {".-", 'A'}, {"-...", 'B'}, {"-.-.", 'C'}, {"-..", 'D'}, {".", 'E'}, {"..-.", 'F'}, {"--.", 'G'}, {"....", 'H'},
            {"..", 'I'}, {".---", 'J'}, {"-.-", 'K'}, {".-..", 'L'}, {"--", 'M'}, {"-.", 'N'}, {"---", 'O'}, {".--.", 'P'},
            {"--.-", 'Q'}, {".-.", 'R'}, {"...", 'S'}, {"-", 'T'}, {"..-", 'U'}, {"...-", 'V'}, {".--", 'W'}, {"-..-", 'X'},
            {"-.--", 'Y'}, {"--..", 'Z'}, {"-----", '0'}, {".----", '1'}, {"..---", '2'}, {"...--", '3'}, {"....-", '4'},
            {".....", '5'}, {"-....", '6'}, {"--...", '7'}, {"---..", '8'}, {"----.", '9'}, {".-.-.-", '.'}, {"--..--", ','},
            {"..--..", '?'}, {"-..-.", '/'}, {"-...-", '='}, {".-.-.", '+'}, {"-....-", '-'}, {".--.-.", '@'}, {"---...", ':'}};
        auto i = T.find(s);
        return i == T.end() ? '_' : i->second;
    }

    // Operator's speed: the dot length for which most marks come out as 1 or 3 dots and most gaps
    // as 1, 3 or 7. Each element can only spoil the score a little, so crackle does not matter.
    void learn() {
        float best = 1e9f, d = 0;
        for (float c = 5; c < 50; c *= 1.04f) {
            float cost = dot ? 0.6f * std::min(1.f, fabsf(logf(c / dot))) : 0;
            auto off = [&](float x, float n) { return fabsf(logf(x / (n * c))); };
            for (int m : marks) cost += std::min({off(m, 1), off(m, 3), 0.5f});
            for (int g : gaps) cost += 0.7f * std::min({off(g, 1), off(g, 3), off(g, 7), 0.5f});
            if (cost < best) { best = cost; d = c; }
        }
        dot = dot && fabsf(logf(d / dot)) < 0.3f ? dot + (d - dot) * 0.3f : d;
    }

    void put(char c) {
        text += c;
        if (text.size() > 160) text.erase(0, text.size() - 160);
    }
    void end_letter() {
        if (sym.empty()) return;
        put(lookup(sym));
        sym.clear();
        spaced = false;
    }
    void element(int e) {
        if (e > 0) sym += e < 2 * dot ? '.' : '-';
        else if (-e > 2 * dot) {
            end_letter();
            if (-e > 5 * dot && !spaced) { put(' '); spaced = true; }
        }
        if (sym.size() > 7) sym.clear();  // not Morse
    }
    void event(int e) {
        auto& q = e > 0 ? marks : gaps;
        if (e > 0 || -e < 150) { q.push_back(abs(e)); if (q.size() > 24) q.pop_front(); }
        if (marks.size() < 8) { waiting.push_back(e); return; }
        if (e > 0) learn();
        for (int w : waiting) element(w);
        waiting.clear();
        element(e);
    }

    void step(float a) {
        if (!start++) peak = flr = a;
        flr += (a - flr) * (a < flr ? 0.1f : 0.0015f);
        peak = a > peak ? peak + (a - peak) * 0.3f : peak + (flr - peak) * 0.0015f;
        float mid = flr + (peak - flr) * (on ? 0.42f : 0.54f);
        bool now = a > mid && peak > 2.5f * flr;
        run++;
        // While silence lasts, finish the letter and the word without waiting for the next mark.
        if (!on && !now && dot > 0 && marks.size() >= 8) {
            if (run == int(3 * dot)) { if (held) event(held); held = 0; end_letter(); }
            if (run == int(7 * dot) && !spaced) { put(' '); spaced = true; }
        }
        if (now == on) return;
        // A blip much shorter than a dot is noise: undo the last change and carry on counting.
        if (run < std::max(2.f, dot * 0.3f) && held) {
            run += abs(held);
            held = 0;
            on = now;
            return;
        }
        if (held) event(held);
        held = on ? run : -run;  // reported one change later, in case the next piece is a blip
        on = now;
        run = 0;
    }
    int held = 0;

    int wpm() const { return dot > 0 ? int(1.2f / (dot * TICK) + 0.5f) : 0; }
    // Noise decodes into a stream of E, T and unknown signs. Show only what looks like writing.
    bool sensible() const {
        std::string t = text.substr(text.size() > 24 ? text.size() - 24 : 0);
        int n = 0, bad = 0;
        for (char c : t) if (c != ' ') { n++; bad += c == '_' ? 2 : c == 'E' || c == 'T' || c == 'I'; }
        return n >= 4 && bad < n * 0.6 && dot > 5 && dot < 50;
    }
};

struct CwChannel {
    static constexpr int H = 16, K = 12;
    double f, f0, wanted = 0, phase = 0;
    cf h[H] = {}, turn{0, 0}, last{0, 0}, c[K] = {};
    float w[H] = {};
    int taps = 0, n = 0, k0 = 0;
    double tuned = 1e18;
    CwDecoder dec;

    explicit CwChannel(double f_) : f(f_), f0(f_) {}

    // One sample every 4 ms: the block seen through an 8 ms Hann window centred on the station's
    // frequency. In the spectrum that window is only a few bins wide, so this costs next to nothing.
    void tune(double off) {
        tuned = off;
        double b = off * N / FS;
        k0 = int(std::floor(b)) - K / 2 + 1;
        auto sinc = [](double x) { return fabs(x) < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x); };
        for (int i = 0; i < K; i++) {
            double d = b - (k0 + i);
            c[i] = cf(std::polar((sinc(d) + 0.5 * sinc(d - 1) + 0.5 * sinc(d + 1)) / N, -M_PI * d));
        }
    }

    void feed(const cvec& X, double center) {
        double off = f - center;
        if (off != tuned) tune(off);
        cf s(0, 0);
        for (int i = 0; i < K; i++) s += X[(k0 + i) & (N - 1)] * c[i];
        phase = std::remainder(phase - 2 * M_PI * off * L / FS, 2 * M_PI);
        s *= cf(std::polar(1.0, phase));
        // A window about one dot long lets through the least noise; until the speed is known use 28 ms.
        int want = dec.dot > 0 ? std::clamp(int(dec.dot * 0.8f + 0.5f), 5, H) : 7;
        if (want != taps) {
            taps = want;
            float sum = 0;
            for (int i = 0; i < taps; i++) sum += w[i] = 0.5f - 0.5f * cosf(2 * PI * (i + 1) / (taps + 1));
            for (int i = 0; i < taps; i++) w[i] /= sum;
        }
        for (int i = H - 1; i > 0; i--) h[i] = h[i - 1];
        h[0] = s;
        cf y(0, 0);
        for (int i = 0; i < taps; i++) y += h[i] * w[i];
        dec.step(std::abs(y));
        // Stay exactly on the note: the phase turns steadily while the key is down if we are off it.
        // Measured after the window, so that a neighbour does not pull us over.
        if (dec.on) turn += y * std::conj(last);
        last = y;
        if (++n % 125 == 0) {
            if (std::abs(turn) > 0) f = std::clamp(f + 0.3 * std::arg(turn) / (2 * M_PI * CwDecoder::TICK), f0 - 40, f0 + 40);
            turn = 0;
        }
    }
};
