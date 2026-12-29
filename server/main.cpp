// metrosdr - browser SDR receiver for RTL-SDR on Linux.
//
// The Pi does all the signal processing; browsers only draw the spectrum and play audio.
//
//   dongle -> IQ queue -> DSP thread -+-> one 64k FFT          -> per-listener view -> WebSocket
//                                     +-> one shared 16k FFT   -> per-listener channel + demodulator
//
// One forward FFT is shared by all listeners (fast convolution / overlap-save), so an extra
// listener costs only a small inverse FFT and a demodulator at a low sample rate.
//
// Protocol: text commands from the browser ("tune 97500000"), JSON state and binary
// frames (1 = spectrum, 2 = ADPCM audio, 3 = meter, 4 = Opus audio) back. See handle_command() and the send_* functions.

#include <arpa/inet.h>
#include <fftw3.h>
#include <netinet/tcp.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <opus/opus.h>
#include <rtl-sdr.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using cf = std::complex<float>;
using Clock = std::chrono::steady_clock;
using Bytes = std::vector<uint8_t>;

constexpr int FS = 2048000;   // dongle sample rate
constexpr int N = 16384;      // shared channel FFT
constexpr int L = N / 2;      // new samples per block (4 ms)
constexpr int NS = 65536;     // spectrum FFT (31.25 Hz per bin, 31.25 frames/s)
constexpr double FMIN = 500e3, FMAX = 1766e6;
constexpr double USABLE = 0.49 * FS;  // max VFO offset from the centre
constexpr size_t MAX_CLIENTS = 8;
constexpr float PI = 3.14159265358979f;

static double now_s() {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------- FFT plans

template <class T> struct FftwAlloc {
    using value_type = T;
    FftwAlloc() = default;
    template <class U> FftwAlloc(const FftwAlloc<U>&) {}
    T* allocate(size_t n) { return static_cast<T*>(fftwf_malloc(n * sizeof(T))); }
    void deallocate(T* p, size_t) { fftwf_free(p); }
    bool operator==(const FftwAlloc&) const { return true; }
    bool operator!=(const FftwAlloc&) const { return false; }
};
using cvec = std::vector<cf, FftwAlloc<cf>>;

struct Fft {
    fftwf_plan plan;
    Fft(int n, int dir) {
        cvec a(n), b(n);
        plan = fftwf_plan_dft_1d(n, (fftwf_complex*)a.data(), (fftwf_complex*)b.data(), dir, FFTW_MEASURE);
    }
    void run(const cvec& in, cvec& out) const {
        fftwf_execute_dft(plan, (fftwf_complex*)in.data(), (fftwf_complex*)out.data());
    }
};
static Fft *g_fwd, *g_spec;
static std::map<int, std::pair<Fft*, Fft*>> g_small;  // size -> forward, inverse

// ---------------------------------------------------------------- filters

static double bessel_i0(double x) {
    double s = 1, t = 1;
    for (int k = 1; k < 40; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; }
    return s;
}

// Kaiser-window low-pass, unity gain at DC.
static std::vector<float> lowpass(int taps, double cutoff, double fs, double beta = 6.0) {
    std::vector<float> h(taps);
    double mid = (taps - 1) / 2.0, sum = 0;
    std::vector<double> d(taps);
    for (int i = 0; i < taps; i++) {
        double t = i - mid, x = 2 * cutoff / fs;
        double s = t == 0 ? x : sin(M_PI * x * t) / (M_PI * t);
        double r = t / mid;
        d[i] = s * bessel_i0(beta * sqrt(std::max(0.0, 1 - r * r))) / bessel_i0(beta);
        sum += d[i];
    }
    for (int i = 0; i < taps; i++) h[i] = d[i] / sum;
    return h;
}

static inline float dot(const float* a, const float* b, int n) {
    float s = 0;
    for (int i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

// Real FIR with optional decimation; block length must be a multiple of the decimation.
struct Fir {
    std::vector<float> h, buf;
    int dec = 1;
    void set(std::vector<float> taps, int decim = 1) {
        h = std::move(taps);
        std::reverse(h.begin(), h.end());
        dec = decim;
        buf.assign(h.size() - 1, 0.f);
    }
    void run(const std::vector<float>& in, std::vector<float>& out) {
        size_t hist = h.size() - 1;
        buf.resize(hist + in.size());
        std::copy(in.begin(), in.end(), buf.begin() + hist);
        out.resize(in.size() / dec);
        for (size_t i = 0; i < out.size(); i++) out[i] = dot(&buf[i * dec], h.data(), h.size());
        std::copy(buf.end() - hist, buf.end(), buf.begin());
        buf.resize(hist);
    }
};

// Complex band-pass f1..f2 (either side of zero), no decimation.
struct BandPass {
    std::vector<float> hr, hi, br, bi;
    void set(int taps, double f1, double f2, double fs) {
        auto lp = lowpass(taps, (f2 - f1) / 2, fs);
        double fc = (f1 + f2) / 2, mid = (taps - 1) / 2.0;
        hr.resize(taps); hi.resize(taps);
        for (int i = 0; i < taps; i++) {
            double w = 2 * M_PI * fc * (i - mid) / fs;
            hr[taps - 1 - i] = lp[i] * cos(w);
            hi[taps - 1 - i] = lp[i] * sin(w);
        }
        if (br.size() != size_t(taps - 1)) { br.assign(taps - 1, 0.f); bi.assign(taps - 1, 0.f); }
    }
    void run(std::vector<cf>& x) {
        size_t t = hr.size(), hist = t - 1, n = x.size();
        br.resize(hist + n); bi.resize(hist + n);
        for (size_t i = 0; i < n; i++) { br[hist + i] = x[i].real(); bi[hist + i] = x[i].imag(); }
        for (size_t i = 0; i < n; i++)
            x[i] = cf(dot(&br[i], hr.data(), t) - dot(&bi[i], hi.data(), t),
                      dot(&br[i], hi.data(), t) + dot(&bi[i], hr.data(), t));
        std::copy(br.end() - hist, br.end(), br.begin()); br.resize(hist);
        std::copy(bi.end() - hist, bi.end(), bi.begin()); bi.resize(hist);
    }
};

struct HighPass2 {  // Butterworth biquad
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    void set(double f, double fs, double q) {
        double w = 2 * M_PI * f / fs, c = cos(w), al = sin(w) / (2 * q), a0 = 1 + al;
        b0 = (1 + c) / 2 / a0; b1 = -(1 + c) / a0; b2 = b0; a1 = -2 * c / a0; a2 = (1 - al) / a0;
        z1 = z2 = 0;
    }
    float run(float x) {
        float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y;
        return y;
    }
};

// ---------------------------------------------------------------- IMA ADPCM (4 bits per sample)

static const int STEP[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,
    130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,
    1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,
    13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
static const int INDEX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

struct Adpcm {
    int pred = 0, idx = 0;
    uint8_t encode(int s) {
        int step = STEP[idx], diff = s - pred, code = 0;
        if (diff < 0) { code = 8; diff = -diff; }
        int vp = step >> 3;
        if (diff >= step) { code |= 4; diff -= step; vp += step; }
        if (diff >= step >> 1) { code |= 2; diff -= step >> 1; vp += step >> 1; }
        if (diff >= step >> 2) { code |= 1; vp += step >> 2; }
        pred = std::clamp(code & 8 ? pred - vp : pred + vp, -32768, 32767);
        idx = std::clamp(idx + INDEX[code & 7], 0, 88);
        return code;
    }
};

// ---------------------------------------------------------------- demodulator (one per listener)

enum Mode { WFM, NFM, AM, USB, LSB, CW, DSB };
static const char* MODE_NAMES[] = {"WFM", "NFM", "AM", "USB", "LSB", "CW", "DSB"};
constexpr float CW_TONE = 700;

#include "detect.h"
#include "clean.h"
#include "voice.h"
#include "rds.h"
#include "ctcss.h"
#include "digi.h"
#include "sstv.h"
#include "rtty.h"
#include "ft8.h"
#include "adsb.h"
static double g_home[2] = {0, 0};  // latitude, longitude

struct Settings {
    double vfo = 97.5e6;
    Mode mode = WFM;
    double bw = 200000;
    double squelch = -1;     // dB above the noise, negative = off
    bool raw = false, planes = false;
    bool stereo = true;
    bool audio = false;
    bool opus = false;
    bool decode = false;           // wants Morse stations written out
    CleanSet clean;
    bool fine = false;             // watch whether a voice is tuned exactly
    double view_center = 0, view_span = FS;
    int view_bins = 1024, view_div = 1;
    std::vector<Zone> watch;       // where to look for transmissions
    int watch_id = 0;
};

static double clamp_bw(Mode m, double bw) {
    switch (m) {
        case WFM: return std::clamp(bw, 50e3, 230e3);
        case NFM: return std::clamp(bw, 5e3, 40e3);
        case CW:  return std::clamp(bw, 100.0, 2000.0);
        case USB: case LSB: return std::clamp(bw, 500.0, 6000.0);
        default:  return std::clamp(bw, 2000.0, 14000.0);
    }
}

struct Demod {
    Mode mode = WFM;
    double bw = 0;
    int M = 0;             // inverse FFT size
    int rate = 0;          // IF sample rate
    int arate = 0;         // audio sample rate
    cvec H, Y, T;
    std::vector<cf> x;
    std::vector<float> a, b, la, ra;
    BandPass bp;
    Fir fa, fb;
    HighPass2 hp1, hp2;
    double nco = 0;        // residual fine tuning, cycles
    float cwph = 0;
    cf prev{0, 0};
    float level = 1e-12f;  // smoothed power in the passband
    float snr = 0;         // dB above the noise expected in the passband
    float avg = 0, env = 1e-6f, gain = 1, dc = 0;
    float dem = 0, dem2 = 0;
    double pll = 0, pllf = 0;
    bool wrap = false;
    float pilot = 0;
    bool stereo_on = false;
    cf am_c{0, 0};         // AM: the carrier, its best level, the loop that holds it
    float am_top = 0, am_f = 0, am_lock = 0;
    double am_ph = 0;
    bool sq_open = false;
    int sq_hold = 0;
    float sq_gain = 0;
    Cleaner cl[2];
    Blanker blank;
    VoiceTune vt;
    Rds rds;
    Ctcss sub;
    Digi digi;
    Sstv tv;
    Rtty tty;
    ft8::Listener ft;
    double fixed = 0;      // better frequency for the voice being heard, 0 = none
    bool cleaning = false;
    std::vector<float> ref;

    void configure(Mode m, double width) {
        width = clamp_bw(m, width);
        if (m == mode && width == bw && M) return;
        bool fresh = m != mode || !M;
        mode = m; bw = width;
        double coarse;
        if (m == WFM)      { M = 1920; rate = 240000; arate = 48000; coarse = bw / 2; }
        else if (m == NFM) { M = 384;  rate = 48000;  arate = 16000; coarse = 21500; }
        else               { M = 128;  rate = 16000;  arate = 16000; coarse = 7400; }
        // The channel filter may have at most M/2+1 taps, otherwise circular convolution wraps.
        auto h = lowpass(M / 2 + 1, coarse, rate);
        cvec t(M, cf(0, 0));
        for (size_t i = 0; i < h.size(); i++) t[i] = h[i];
        H.resize(M); Y.resize(M); T.resize(M);
        g_small[M].first->run(t, H);
        x.resize(M / 2);
        if (m == NFM) bp.set(255, -bw / 2, bw / 2, rate);
        if (m == AM || m == DSB) bp.set(301, -bw / 2, bw / 2, rate);
        if (m == CW) bp.set(301, -bw / 2, bw / 2, rate);
        if (m == USB) bp.set(301, 100, 100 + bw, rate);
        if (m == LSB) bp.set(301, -100 - bw, -100, rate);
        if (!fresh) return;
        if (m == WFM) {
            fa.set(lowpass(271, 16500, rate, 7), 5);
            fb.set(lowpass(271, 16500, rate, 7), 5);
        }
        if (m == NFM) fa.set(lowpass(129, 4000, rate), 3);
        hp1.set(m == NFM ? 280 : 80, 16000, 0.541);
        hp2.set(m == NFM ? 280 : 80, 16000, 1.307);
        prev = 0; avg = 0; env = 1e-6f; gain = 1; dem = dem2 = 0; pll = pllf = 0; pilot = 0;
        stereo_on = cleaning = false;
        am_c = 0; am_top = am_f = am_lock = 0; am_ph = 0;
        rds.reset(); sub = Ctcss(); digi = Digi();   // a picture is given up in send_picture
        blank = Blanker();
    }

    // Extract the channel at `offset` Hz from the shared FFT. `blk` is the running block number.
    void channel(const cvec& X, double offset, uint64_t blk) {
        long k = lround(offset * N / FS);
        double fine = offset - double(k) * FS / N;
        for (int m = 0; m < M; m++) {
            int s = m < M / 2 ? m : m - M;
            Y[m] = X[(k + s) & (N - 1)] * H[m];
        }
        g_small[M].second->run(Y, T);
        // The FFT restarts its phase every block of N/2 samples: odd bins need alternating signs.
        float sc = ((k & 1) && (blk & 1) ? -1.f : 1.f) / N;
        double st = -fine / rate;
        for (int i = 0; i < M / 2; i++) {
            float w = 2 * PI * float(nco);
            x[i] = T[M / 2 + i] * sc * cf(cosf(w), sinf(w));
            nco += st;
            nco -= floor(nco);
        }
    }

    // Demodulate one 4 ms block into la (and ra for stereo). Returns the channel count.
    int run(const Settings& s, float noise_density) {
        if ((s.clean.blank || s.clean.automatic) && rate == 16000) blank.run(x);
        if (mode != WFM) bp.run(x);
        float p = 0;
        for (auto& v : x) p += std::norm(v);
        p = p / x.size() + 1e-14f;
        level += (p - level) * 0.2f;

        // Measured against the noise, not in absolute dB, so it survives gain and band changes.
        snr = 10 * log10f(level / (noise_density * float(bw) + 1e-15f));
        if (s.squelch < 0 || snr > s.squelch) { sq_open = true; sq_hold = 40; }
        else if (snr < s.squelch - 2 && sq_hold-- <= 0) sq_open = false;

        int ch = 1;
        switch (mode) {
            case WFM: ch = run_wfm(s.stereo); clean(s, ch); break;
            case NFM: run_nfm(); clean(s, 1); break;
            case AM:  run_am(); clean(s, 1); break;
            default:  run_ssb(s); break;
        }
        // Soft squelch: ramp over one block instead of clicking.
        float g0 = sq_gain, g1 = sq_open ? 1.f : 0.f;
        size_t n = la.size();
        if (g0 != 1 || g1 != 1)
            for (size_t i = 0; i < n; i++) {
                float g = g0 + (g1 - g0) * float(i + 1) / n;
                la[i] *= g;
                if (ch == 2) ra[i] *= g;
            }
        sq_gain = g1;
        return ch;
    }

    // Cleans la (and ra). Returns false if there is nothing to do.
    bool clean(const Settings& s, int ch) {
        CleanSet c = s.clean;
        if (c.automatic) { c.nr = 100; c.notch = c.blank = true; c.voice = false; }
        if (mode == CW) c.notch = c.voice = false;   // there the whistle is the signal
        if (mode == WFM) c.notch = c.voice = false;
        if (!c.nr && !c.notch && !c.voice) { cleaning = false; return false; }
        if (!cleaning) {
            cl[0].start(arate, mode == WFM ? Cleaner::MUSIC_SUM : Cleaner::VOICE);
            if (mode == WFM) cl[1].start(arate, Cleaner::MUSIC_DIFF);
            cleaning = true;
        }
        for (int k = 0; k < (mode == WFM ? 2 : 1); k++) {
            bool other = cl[k].set.nr != c.nr;
            cl[k].set = c;
            cl[k].strength = mode == NFM ? 0.8f : 1.f;
            cl[k].may_lift = mode == USB || mode == LSB || mode == NFM;
            if (mode == WFM) cl[k].want = std::clamp((38 - snr) * 2.5f, 0.f, 60.f);
            if (other) cl[k].shape();
        }
        if (mode == WFM) {  // sum and difference; also in mono, so that the delay stays the same
            for (size_t i = 0; i < la.size(); i++) {
                float l = la[i], q = ra[i];
                la[i] = (l + q) / 2; ra[i] = (l - q) / 2;
            }
            cl[0].run(la, nullptr);
            cl[1].run(ra, nullptr);
            for (size_t i = 0; i < la.size(); i++) {
                float m = la[i], d = ch == 2 ? ra[i] : 0.f;
                la[i] = m + d; ra[i] = m - d;
            }
        } else cl[0].run(la, &ref);
        if (c.voice && mode != USB && mode != LSB && mode != DSB) for (auto& v : la) v = soft(v);
        return true;
    }
    static float soft(float v) {  // rounds the peaks instead of cutting them
        float m = fabsf(v);
        return m < 0.7f ? v : copysignf(0.7f + 0.3f * tanhf((m - 0.7f) / 0.3f), v);
    }

    void discriminator(float dev) {
        a.resize(x.size());
        float k = rate / (2 * PI * dev);
        for (size_t i = 0; i < x.size(); i++) {
            cf d = x[i] * std::conj(prev);
            prev = x[i];
            a[i] = atan2f(d.imag(), d.real()) * k;
        }
    }

    int run_wfm(bool want_stereo) {
        discriminator(75000);
        b.resize(a.size());
        constexpr double W0 = 2 * M_PI * 19000 / 240000;
        const float de = 1 - expf(-1.f / (240000 * 50e-6f));  // 50 us de-emphasis (Europe)
        for (size_t i = 0; i < a.size(); i++) {
            float c = a[i], sn = sinf(pll), cs = cosf(pll);
            float e = c * cs;
            pilot += (c * sn - pilot) * 0.0004f;
            pllf = std::clamp(pllf + 1.0e-6 * e, -0.002, 0.002);
            pll += W0 + pllf + 0.0066 * e;
            rds.sample(c, sn, cs, wrap);
            wrap = pll > 2 * M_PI;
            if (wrap) pll -= 2 * M_PI;
            float diff = c * 4 * sn * cs;  // 2 * c * sin(2 * pll)
            dem += (c - dem) * de;
            dem2 += (diff - dem2) * de;
            a[i] = dem; b[i] = dem2;
        }
        stereo_on = pilot > (stereo_on ? 0.03f : 0.045f);
        fa.run(a, la);
        fb.run(b, ra);
        bool st = want_stereo && stereo_on;
        for (size_t i = 0; i < la.size(); i++) {
            float m = la[i], d = st ? ra[i] : 0.f;
            la[i] = (m + d) * 0.75f;
            ra[i] = (m - d) * 0.75f;
        }
        return st ? 2 : 1;
    }

    void run_nfm() {
        discriminator(bw * 0.25);
        if (snr > 9) digi.feed(a); else digi.quiet(a.size());
        const float de = 1 - expf(-1.f / (rate * 150e-6f));
        for (auto& v : a) { dem += (std::clamp(v, -2.f, 2.f) - dem) * de; v = dem; }
        fa.run(a, la);
        if (snr > 7) sub.feed(la); else sub.quiet();
        if (snr > 5 || tv.mode) tv.feed(la);
        for (auto& v : la) v = hp2.run(hp1.run(v)) * 0.8f;
    }

    // AM. The plain way takes the length of x; when the carrier fades before the voice does (short waves
    // do that all the time), this turns the voice inside out. So a loop holds on to the carrier and the
    // voice is measured against it. The plain way stays for carriers that cannot be held.
    void run_am() {
        la.resize(x.size());
        for (size_t i = 0; i < x.size(); i++) {
            float m = std::abs(x[i]);
            if (avg == 0) avg = m;
            avg += (m - avg) * 0.0008f;  // carrier level, ~80 ms
            cf y = x[i] * std::polar(1.f, -float(am_ph));
            am_c += (y - am_c) * 0.002f;                                    // the carrier itself, ~30 ms
            am_top = std::max(std::abs(am_c), am_top * 0.99997f);           // before the fade, ~2 s
            float e = std::clamp(y.imag() / (am_top + 1e-9f), -1.f, 1.f);   // a weak carrier pulls weakly: coast through fades
            float wide = 1 - 0.8f * am_lock;                                // quick to catch, slow to let go
            am_f = std::clamp(am_f + e * 4e-5f * wide * wide, -0.12f, 0.12f);
            am_ph += am_f + e * 0.012f * wide;
            if (am_ph > PI) am_ph -= 2 * PI; else if (am_ph < -PI) am_ph += 2 * PI;
            bool good = am_c.real() > 0.8f * std::abs(am_c) && std::abs(am_c) > 0.25f * am_top;
            am_lock += ((good ? 1.f : 0.f) - am_lock) * (good ? 0.0002f : 0.00005f);
            float use = std::clamp((am_lock - 0.6f) * 5, 0.f, 1.f);
            float plain = m / (avg + 1e-9f) - 1, held = (y.real() - am_c.real()) / (std::max(avg, 0.5f * am_top) + 1e-9f);
            la[i] = soft(hp2.run(hp1.run(plain + (held - plain) * use)) * 0.6f);
        }
    }

    void run_ssb(const Settings& s) {
        la.resize(x.size());
        for (size_t i = 0; i < x.size(); i++) {
            float v;
            if (mode == CW) {
                cwph += CW_TONE / rate;
                if (cwph > 1) cwph -= 1;
                v = x[i].real() * cosf(2 * PI * cwph) - x[i].imag() * sinf(2 * PI * cwph);
            } else v = x[i].real();
            la[i] = v;
        }
        if (mode != CW) tv.feed(la);
        if (mode != CW && mode != DSB) tty.feed(la);
        if (mode == USB) ft.feed(la, s.vfo);
        if (s.fine && mode != CW) {
            if (s.vfo != vt.vfo) vt.reset(s.vfo);
            int off;
            if (vt.feed(la, off)) {
                double f = s.vfo + (mode == USB ? off : -off), k = std::round(f / 1000) * 1000;
                if (fabs(f - k) <= 20) f = k;  // people talk on round kilohertz
                if (fabs(f - s.vfo) >= 20 || (f == k && f != s.vfo)) fixed = f;
                vt.agree = 0;
            }
        }
        bool cleaned = clean(s, 1);
        for (size_t i = 0; i < la.size(); i++) {
            float m = fabsf(cleaned ? ref[i] : la[i]);
            env = m > env ? env + (m - env) * 0.1f : env * 0.99990f;  // fast attack, ~0.6 s decay
            float g = 0.35f / (env + 1e-7f);
            gain += (g - gain) * (g < gain ? 0.1f : 0.002f);
            la[i] = soft(la[i] * gain);
        }
    }
};

#include "cw.h"

// ---------------------------------------------------------------- listeners

struct Track { double f; Mode mode; float snr; double seen; int hits; };
struct TuneRequest { double f = 0, range = 0, step = 0, go = 0, until = 0; int id = 0; };

struct Client {
    int fd, id;
    bool robot = false;            // the scanner (rec/rec.py): not a listener, gives way to every listener
    std::mutex mx;                 // guards settings
    Settings set;
    std::mutex qmx;                // guards the outgoing queue
    std::condition_variable qcv;
    std::deque<std::shared_ptr<Bytes>> queue;
    size_t queued = 0;
    std::atomic<bool> dead{false};
    std::atomic<double> last_rx{0};
    // DSP thread only:
    Demod dem;
    Adpcm enc[2];
    std::vector<int16_t> pcm[2];
    int pcm_ch = 0, blocks = 0, specn = 0;
    bool pcm_loud = false;
    std::vector<Track> tracks;
    int tracks_id = -1, told = 0;
    TuneRequest want;              // guarded by mx
    double rds_f = 0, sub_f = 0, tv_f = 0, tty_f = 0;
    Mode tv_mode = NFM, tty_mode = NFM;
    int tv_sent = 0;
    OpusEncoder* opus = nullptr;
    int opus_key = 0;

    ~Client() { if (opus) opus_encoder_destroy(opus); }
    void push(std::shared_ptr<Bytes> f, size_t limit) {
        std::lock_guard<std::mutex> g(qmx);
        if (dead || queued + f->size() > limit) return;
        queued += f->size();
        queue.push_back(std::move(f));
        qcv.notify_one();
    }
    void kill() {
        dead = true;
        shutdown(fd, SHUT_RDWR);
        std::lock_guard<std::mutex> g(qmx);
        qcv.notify_all();
    }
};
static std::mutex g_cmx;
static std::list<std::shared_ptr<Client>> g_clients;
static size_t count_clients(bool robots) {  // call with g_cmx held
    return std::count_if(g_clients.begin(), g_clients.end(), [&](auto& c) { return c->robot == robots; });
}

static std::atomic<int> g_scan_by{0};   // listener whose band scan is running, 0 = none
static std::atomic<bool> g_scan_stop{false};

static std::shared_ptr<Bytes> frame(uint8_t op, const void* data, size_t n) {
    auto f = std::make_shared<Bytes>();
    f->reserve(n + 10);
    f->push_back(0x80 | op);
    if (n < 126) f->push_back(n);
    else if (n < 65536) { f->push_back(126); f->push_back(n >> 8); f->push_back(n); }
    else { f->push_back(127); for (int i = 7; i >= 0; i--) f->push_back(uint64_t(n) >> (8 * i)); }
    auto p = static_cast<const uint8_t*>(data);
    f->insert(f->end(), p, p + n);
    return f;
}

// ---------------------------------------------------------------- tuner state

struct Tuner {
    std::mutex mx;
    std::condition_variable cv;
    double center = 97.5e6;
    int gain = -1;                 // tenths of dB, -1 = automatic
    double override_center = 0;            // used while scanning, the listeners' centre stays put
    std::atomic<int> auto_gain{297};       // value chosen by the automatic gain control
    std::atomic<bool> clipping{false};
    bool center_dirty = false, gain_dirty = false;
    std::vector<int> gains;
    std::atomic<bool> ok{false};
    std::atomic<double> live{97.5e6};     // centre the current samples were taken at
    std::atomic<int> skip{0};             // samples to drop after retuning
} g_tuner;

static std::mutex g_iqmx;
static std::condition_variable g_iqcv;
static std::deque<Bytes> g_iq;
static std::atomic<double> g_last_data{0};
static std::atomic<bool> g_quit{false};
static rtlsdr_dev_t* g_dev = nullptr;
static std::mutex g_devmx;
static std::string g_state_file;

static std::string state_json(const char* type, int by) {
    std::ostringstream o;
    o.precision(12);
    size_t n;
    { std::lock_guard<std::mutex> g(g_cmx); n = count_clients(false); }
    std::lock_guard<std::mutex> g(g_tuner.mx);
    o << "{\"t\":\"" << type << "\",\"center\":" << g_tuner.center << ",\"rate\":" << FS
      << ",\"gain\":" << g_tuner.gain << ",\"ok\":" << (g_tuner.ok ? "true" : "false")
      << ",\"scan\":" << g_scan_by << ",\"clients\":" << n << ",\"by\":" << by << ",\"gains\":[";
    for (size_t i = 0; i < g_tuner.gains.size(); i++) o << (i ? "," : "") << g_tuner.gains[i];
    o << "]";
    return o.str();
}

static void broadcast_state(int by = 0) {
    std::string s = state_json("state", by) + "}";
    auto f = frame(1, s.data(), s.size());
    std::lock_guard<std::mutex> g(g_cmx);
    for (auto& c : g_clients) c->push(f, 1 << 20);
}

// ---------------------------------------------------------------- dongle

static void on_iq(uint8_t* buf, uint32_t len, void*) {
    g_last_data = now_s();
    int skip = g_tuner.skip;
    if (skip > 0) { g_tuner.skip = skip - int(len / 2); return; }
    std::lock_guard<std::mutex> g(g_iqmx);
    if (g_iq.size() > 60) g_iq.clear();  // DSP fell half a second behind: drop, do not lag
    g_iq.emplace_back(buf, buf + len);
    g_iqcv.notify_one();
}

static void apply_gain(rtlsdr_dev_t* d, int gain) {
    rtlsdr_set_tuner_gain_mode(d, 1);
    rtlsdr_set_tuner_gain(d, gain >= 0 ? gain : int(g_tuner.auto_gain));
}

static void dongle_thread() {
    while (!g_quit) {
        rtlsdr_dev_t* d = nullptr;
        if (rtlsdr_get_device_count() == 0 || rtlsdr_open(&d, 0) < 0) {
            sleep(2);
            continue;
        }
        int n = rtlsdr_get_tuner_gains(d, nullptr);
        std::vector<int> gains(std::max(n, 0));
        if (n > 0) rtlsdr_get_tuner_gains(d, gains.data());
        rtlsdr_set_sample_rate(d, FS);
        rtlsdr_set_agc_mode(d, 0);
        {
            std::lock_guard<std::mutex> g(g_tuner.mx);
            g_tuner.gains = gains;
            apply_gain(d, g_tuner.gain);
            rtlsdr_set_center_freq(d, uint32_t(g_tuner.center));
            g_tuner.live = g_tuner.center;
        }
        rtlsdr_reset_buffer(d);
        g_last_data = now_s();
        { std::lock_guard<std::mutex> g(g_devmx); g_dev = d; }
        g_tuner.ok = true;
        fprintf(stderr, "dongle open, streaming\n");
        broadcast_state();
        rtlsdr_read_async(d, on_iq, nullptr, 0, 65536);  // blocks until cancelled or unplugged
        g_tuner.ok = false;
        { std::lock_guard<std::mutex> g(g_devmx); g_dev = nullptr; }
        rtlsdr_close(d);
        fprintf(stderr, "dongle stream ended\n");
        broadcast_state();
        if (!g_quit) sleep(2);
    }
}

// Automatic gain: as high as possible without overloading the 8-bit converter. Overload turns one
// strong station into false signals all over the spectrum. Called from the DSP thread.
static void auto_gain(const Bytes& raw) {
    static int clipped = 0, total = 0, quiet = 0;
    static int peak = 0;
    for (uint8_t v : raw) {
        clipped += v < 2 || v > 253;
        peak = std::max(peak, abs(int(v) - 128));
    }
    total += raw.size();
    if (total < FS / 4) return;  // every 1/8 s
    bool over = clipped > total / 5000;
    quiet = peak < 45 ? quiet + 1 : 0;
    g_tuner.clipping = over;
    clipped = total = peak = 0;
    if (!over && quiet < 2) return;
    std::lock_guard<std::mutex> g(g_tuner.mx);
    if (g_tuner.gain >= 0 || g_tuner.gains.empty()) return;
    auto& v = g_tuner.gains;
    int i = std::lower_bound(v.begin(), v.end(), int(g_tuner.auto_gain)) - v.begin();
    i = std::clamp(i + (over ? -1 : 1), 0, int(v.size()) - 1);
    quiet = 0;
    if (v[i] == g_tuner.auto_gain) return;
    g_tuner.auto_gain = v[i];
    g_tuner.gain_dirty = true;
    g_tuner.cv.notify_one();
}

// Applies the newest requested frequency/gain; requests that arrive meanwhile are coalesced.
static void control_thread() {
    double saved_at = 0;
    bool unsaved = false;
    int saved_gain = -2;
    double saved_center = 0;
    while (!g_quit) {
        bool cd, gd; double c; int gn;
        {
            std::unique_lock<std::mutex> l(g_tuner.mx);
            g_tuner.cv.wait_for(l, std::chrono::milliseconds(500),
                                [] { return g_tuner.center_dirty || g_tuner.gain_dirty; });
            cd = g_tuner.center_dirty; gd = g_tuner.gain_dirty;
            c = g_tuner.override_center ? g_tuner.override_center : g_tuner.center; gn = g_tuner.gain;
            g_tuner.center_dirty = g_tuner.gain_dirty = false;
        }
        if (cd || gd) {
            { std::lock_guard<std::mutex> g(g_tuner.mx); if (g_tuner.center != saved_center || gn != saved_gain) unsaved = true; }  // not when the scanner roams
            std::lock_guard<std::mutex> g(g_devmx);
            if (cd) {
                if (g_dev) rtlsdr_set_center_freq(g_dev, uint32_t(c));
                g_tuner.skip = FS / 25;  // samples still in flight belong to the old frequency
                { std::lock_guard<std::mutex> q(g_iqmx); g_iq.clear(); }
                g_tuner.live = c;
            }
            if (gd && g_dev) apply_gain(g_dev, gn);
        }
        if (unsaved && !g_state_file.empty() && now_s() - saved_at > 5) {
            std::ofstream(g_state_file) << long(g_tuner.center) << " " << gn << "\n";
            saved_at = now_s(); unsaved = false; saved_gain = gn; saved_center = g_tuner.center;
        }
        // Stream stalled without an error: cancel it so the dongle thread reopens the device.
        double age = now_s() - g_last_data;
        if (g_tuner.ok && age > 3) {
            fprintf(stderr, "no samples for 3 s, reopening dongle\n");
            std::lock_guard<std::mutex> g(g_devmx);
            if (g_dev) rtlsdr_cancel_async(g_dev);
            if (age > 15) { fprintf(stderr, "dongle hung, exiting for restart\n"); _exit(1); }
        }
    }
}

// Test source: plays an unsigned 8-bit IQ file in a loop at the real sample rate.
static void file_thread(std::string path) {
    std::ifstream f(path, std::ios::binary);
    Bytes data((std::istreambuf_iterator<char>(f)), {});
    g_tuner.ok = true;
    { std::lock_guard<std::mutex> g(g_tuner.mx); g_tuner.gains = {0, 402, 496}; }
    size_t pos = 0, chunk = 65536;
    auto t = Clock::now();
    while (!g_quit && data.size() >= chunk) {
        if (pos + chunk > data.size()) pos = 0;
        on_iq(&data[pos], chunk, nullptr);
        pos += chunk;
        t += std::chrono::nanoseconds(int64_t(chunk / 2 * 1e9 / FS));
        std::this_thread::sleep_until(t);
    }
}

// ---------------------------------------------------------------- DSP

static void send_spectrum(Client& c, const Settings& s, const std::vector<float>& P, double center) {
    int n = s.view_bins;
    double span = s.view_span, start = s.view_center - span / 2;
    Bytes m(20 + n);
    m[0] = 1;
    uint16_t nb = n;
    memcpy(&m[2], &nb, 2);
    memcpy(&m[4], &start, 8);
    memcpy(&m[12], &span, 8);
    double hz = double(FS) / NS;
    for (int i = 0; i < n; i++) {
        // Strongest FFT bin inside each screen column, so narrow signals never vanish.
        double f0 = start + span * i / n - center, f1 = start + span * (i + 1) / n - center;
        long b0 = lround(f0 / hz), b1 = std::max(b0 + 1, lround(f1 / hz));
        if (b0 < -NS / 2 || b1 > NS / 2) { m[20 + i] = 0; continue; }
        float p = 0;
        for (long b = b0; b < b1; b++) p = std::max(p, P[b & (NS - 1)]);
        m[20 + i] = uint8_t(std::clamp((10 * log10f(p + 1e-15f) + 120) * 2, 1.f, 255.f));
    }
    c.push(frame(2, m.data(), m.size()), 60000);
}

static void send_opus(Client& c) {
    int ch = c.pcm_ch, rate = c.dem.arate, n = c.pcm[0].size(), key = rate * 4 + ch;
    if (key != c.opus_key) {
        if (c.opus) opus_encoder_destroy(c.opus);
        int err;
        c.opus = opus_encoder_create(rate, ch, OPUS_APPLICATION_AUDIO, &err);
        c.opus_key = c.opus ? key : 0;
        if (!c.opus) return;
        opus_encoder_ctl(c.opus, OPUS_SET_BITRATE(rate == 48000 ? ch * 56000 : 28000));
        opus_encoder_ctl(c.opus, OPUS_SET_COMPLEXITY(5));
    }
    uint8_t m[8 + 1500] = {4, uint8_t(ch | (c.pcm_loud ? 0 : 16))};
    uint16_t nn = n;
    uint32_t r = rate;
    memcpy(m + 2, &nn, 2);
    memcpy(m + 4, &r, 4);
    int len = 0;
    if (c.pcm_loud) {
        std::vector<int16_t> il(n * ch);
        for (int i = 0; i < n; i++)
            for (int k = 0; k < ch; k++) il[i * ch + k] = c.pcm[k][i];
        len = std::max(0, opus_encode(c.opus, il.data(), n, m + 8, 1500));
    }
    c.push(frame(2, m, 8 + len), 100000);
}

static void send_audio(Client& c) {
    int ch = c.pcm_ch;
    uint16_t n = c.pcm[0].size();
    uint32_t rate = c.dem.arate;
    Bytes m(8);
    m[0] = 2;
    m[1] = ch | (c.pcm_loud ? 0 : 16);
    memcpy(&m[2], &n, 2);
    memcpy(&m[4], &rate, 4);
    if (c.pcm_loud) {
        for (int k = 0; k < ch; k++) {
            int16_t p = c.enc[k].pred;
            m.push_back(p & 255); m.push_back(p >> 8); m.push_back(c.enc[k].idx); m.push_back(0);
        }
        for (int k = 0; k < ch; k++)
            for (int i = 0; i + 1 < n; i += 2) {
                uint8_t lo = c.enc[k].encode(c.pcm[k][i]);
                m.push_back(lo | c.enc[k].encode(c.pcm[k][i + 1]) << 4);
            }
    }
    c.push(frame(2, m.data(), m.size()), 100000);
}

static void send_meter(Client& c, bool in_band) {
    uint8_t m[8] = {3, uint8_t((c.dem.sq_open ? 1 : 0) | (in_band ? 0 : 2) | (c.dem.stereo_on && c.dem.mode == WFM ? 4 : 0) |
                               (g_tuner.clipping ? 8 : 0))};
    int16_t gn = g_tuner.auto_gain;
    memcpy(m + 2, &gn, 2);
    memcpy(m + 4, &c.dem.snr, 4);
    c.push(frame(2, m, 8), 60000);
}

static std::string quoted(const std::string& t) {
    std::string o = "\"";
    for (char ch : t) { if (ch == '\n') { o += "\\n"; continue; } if (ch == '"' || ch == '\\') o += '\\'; o += ch; }
    return o + "\"";
}

// SSTV rows as they come; when the picture is complete, all of it again, straightened.
// 6, flags (1 first, 2 complete, 4 broken off), first row, rows, width, height, format name[14], RGB
static void send_picture(Client& c, const Settings& s, bool in_band) {
    Sstv& t = c.dem.tv;
    if (!t.mode) { c.tv_f = s.vfo; c.tv_mode = s.mode; c.tv_sent = 0; return; }
    bool gone = !in_band || fabs(s.vfo - c.tv_f) > 300 || s.mode != c.tv_mode || (t.news && !t.done && t.lost());
    if (!t.news && !gone) return;
    t.news = false;
    if (c.robot) { if (t.done || gone) t.finish(); return; }
    int from = t.done ? 0 : std::min(c.tv_sent, t.rows), n = t.rows - from, w = t.mode->w;
    Bytes m(24 + size_t(n) * w * 3);
    auto put = [&](int at, int v) { m[at] = v & 255; m[at + 1] = v >> 8; };
    m[0] = 6;
    m[1] = (c.tv_sent == 0) | t.done << 1 | (gone && !t.done) << 2;
    put(2, from); put(4, n); put(6, w); put(8, t.mode->h);
    strncpy(reinterpret_cast<char*>(&m[10]), t.mode->name, 13);
    if (n) memcpy(&m[24], &t.rgb[size_t(from) * w * 3], size_t(n) * w * 3);
    c.push(frame(2, m.data(), m.size()), 4 << 20);
    c.tv_sent = t.rows;
    if (t.done || gone) { t.finish(); c.tv_sent = 0; }
}

static void process_client(Client& c, const cvec& X, double center, uint64_t blk, float noise) {
    Settings s;
    { std::lock_guard<std::mutex> g(c.mx); s = c.set; }
    if (!s.audio) return;
    Mode old = c.dem.mode;
    c.dem.configure(s.mode, s.bw);
    double off = s.vfo - center;
    bool in_band = fabs(off) <= USABLE && !g_scan_by;
    int ch = 1;
    if (in_band) {
        c.dem.channel(X, off, blk);
        ch = c.dem.run(s, noise);
    } else {
        c.dem.la.assign(c.dem.arate / 250, 0.f);
        c.dem.level = 1e-14f;
        c.dem.snr = 0;
        c.dem.sq_open = false;
    }
    if (ch != c.pcm_ch || old != c.dem.mode) { c.pcm[0].clear(); c.pcm[1].clear(); c.pcm_ch = ch; c.blocks = 0; c.pcm_loud = false; }
    if (in_band && (c.dem.sq_open || c.dem.sq_gain > 0)) c.pcm_loud = true;
    for (int k = 0; k < ch; k++)
        for (float v : (k ? c.dem.ra : c.dem.la))
            c.pcm[k].push_back(int16_t(std::clamp(v, -1.f, 1.f) * 32000));
    if (++c.blocks >= 5) {  // 20 ms packets
        if (s.raw) {   // for decoders on this machine: the plain samples
            Bytes m(4 + c.pcm[0].size() * 2);
            m[0] = 5;
            memcpy(&m[4], c.pcm[0].data(), c.pcm[0].size() * 2);
            c.push(frame(2, m.data(), m.size()), 1 << 20);
        } else if (s.opus) send_opus(c); else send_audio(c);
        c.pcm[0].clear(); c.pcm[1].clear();
        c.blocks = 0; c.pcm_loud = false;
    }
    if (blk % 20 == 0 && !g_scan_by) send_meter(c, in_band);
    if (c.dem.mode == WFM && in_band) {
        Rds& r = c.dem.rds;
        if (fabs(s.vfo - c.rds_f) > 30e3) { r.reset(); c.rds_f = s.vfo; }
        if (r.changed && blk % 25 == 0) {
            r.changed = false;
            char pi[8]; snprintf(pi, sizeof pi, "%04X", r.pi & 0xffff);
            std::string m = "{\"t\":\"rds\",\"f\":" + std::to_string((long long)s.vfo) + ",\"pi\":\"" + pi + "\",\"pty\":" + std::to_string(r.pty) +
                            ",\"ps\":" + quoted(r.ps) + ",\"rt\":" + quoted(r.rt) + "}";
            c.push(frame(1, m.data(), m.size()), 1 << 20);
        }
    }
    if (c.dem.mode == NFM) {
        Ctcss& q = c.dem.sub;
        if (!in_band || fabs(s.vfo - c.sub_f) > 1500) { bool had = q.tone || q.dcs; q = Ctcss(); q.changed = had; c.sub_f = s.vfo; had = *c.dem.digi.kind; c.dem.digi = Digi(); c.dem.digi.changed = had; }
        if (q.changed) {
            q.changed = false;
            char code[8] = ""; if (q.dcs) snprintf(code, sizeof code, "%03o", q.dcs);
            char m[100]; int n = snprintf(m, sizeof m, "{\"t\":\"tone\",\"f\":%lld,\"hz\":%.1f,\"dcs\":\"%s\"}", (long long)s.vfo, q.tone, code);
            c.push(frame(1, m, n), 1 << 20);
        }
        if (c.dem.digi.changed) {
            c.dem.digi.changed = false;
            char m[100]; int n = snprintf(m, sizeof m, "{\"t\":\"digi\",\"f\":%lld,\"kind\":\"%s\"}", (long long)s.vfo, c.dem.digi.kind);
            c.push(frame(1, m, n), 1 << 20);
        }
    }
    send_picture(c, s, in_band);
    if (c.dem.mode == USB || c.dem.mode == LSB) {
        Rtty& t = c.dem.tty;
        if (!in_band || fabs(s.vfo - c.tty_f) > 30 || s.mode != c.tty_mode) { t.reset(); c.tty_f = s.vfo; c.tty_mode = s.mode; }
        if (!t.out.empty()) {
            std::string m = "{\"t\":\"rtty\",\"f\":" + std::to_string((long long)s.vfo) + ",\"kind\":\"" + t.kinds(std::max(0, t.kind)).name + "\",\"text\":" + quoted(t.out) + "}";
            t.out.clear();
            c.push(frame(1, m.data(), m.size()), 1 << 20);
        }
    }
    if (blk % 50 == 0) for (auto& m : c.dem.ft.take()) c.push(frame(1, m.data(), m.size()), 1 << 20);
    if (c.dem.fixed) {  // the page does the tuning: it shows the frequency and may have moved on
        std::string m = "{\"t\":\"voice\",\"from\":" + std::to_string((long long)s.vfo) + ",\"f\":" + std::to_string((long long)c.dem.fixed) + "}";
        c.push(frame(1, m.data(), m.size()), 1 << 20);
        c.dem.fixed = 0;
    }
    if (blk % 250 == 0 && s.clean.automatic && in_band) {
        Cleaner& q = c.dem.cl[0];
        std::string m = "{\"t\":\"auto\",\"nr\":" + std::to_string(lroundf(q.now)) + ",\"tones\":" + std::to_string(q.tones) + ",\"clicks\":" +
                        std::to_string(c.dem.blank.count) + ",\"lift\":" + std::to_string(lroundf(q.lift * 100)) + "}";
        c.dem.blank.count = 0;
        c.push(frame(1, m.data(), m.size()), 1 << 20);
    }
}

// ---------------------------------------------------------------- who is on the air

static void merge(Client& c, const Zone& z, const std::vector<Found>& found, double now) {
    for (auto& s : found) {
        double tol = z.mode == USB || z.mode == LSB ? 700 : z.mode == CW ? 100 : z.bw * 0.5;
        Track* t = nullptr;
        for (auto& k : c.tracks)
            if (k.mode == z.mode && fabs(k.f - s.f) < tol && (!t || fabs(k.f - s.f) < fabs(t->f - s.f))) t = &k;
        if (!t) {
            if (c.tracks.size() < 200) c.tracks.push_back({s.f, z.mode, s.snr, now, 1});
            continue;
        }
        // Raster frequencies are exact already, edges of speech need averaging.
        t->f = z.mode == USB || z.mode == LSB ? t->f + (s.f - t->f) * 0.25 : s.f;
        t->snr += (s.snr - t->snr) * 0.4f;
        t->seen = now;
        t->hits++;
    }
}

static void send_tracks(Client& c, double center, double now) {
    // Drop one-off blips quickly and old entries after two minutes, unless we could not hear them.
    c.tracks.erase(std::remove_if(c.tracks.begin(), c.tracks.end(), [&](Track& t) {
        double age = now - t.seen;
        bool heard = fabs(t.f - center) < USABLE;
        return (t.hits < 2 && age > 0.8) || age > (!heard ? 900 : t.mode == WFM ? 8 : 120);
    }), c.tracks.end());
    std::vector<Track> v;
    for (auto& t : c.tracks) if (t.hits >= 2) v.push_back(t);
    std::sort(v.begin(), v.end(), [](const Track& a, const Track& b) { return a.f < b.f; });
    std::ostringstream o;
    o << "{\"t\":\"signals\",\"id\":" << c.tracks_id << ",\"list\":[";
    for (size_t i = 0; i < v.size(); i++) {
        double f = v[i].mode == USB || v[i].mode == LSB ? tidy_ssb(v[i].f) : v[i].f;
        o << (i ? "," : "") << "[" << (long long)f << ",\"" << MODE_NAMES[v[i].mode] << "\"," << lroundf(v[i].snr) << ","
          << int(now - v[i].seen) << "]";
    }
    o << "]}";
    std::string s = o.str();
    c.push(frame(1, s.data(), s.size()), 1 << 20);
}

static void answer_tune(Client& c, const Detector& det) {
    TuneRequest w; Settings s;
    { std::lock_guard<std::mutex> g(c.mx); w = c.want; s = c.set; }
    if (!w.id) return;
    float snr = 0;
    Zone z{0, 0, s.mode == DSB ? AM : s.mode, s.bw, w.step, w.go};
    double f = det.frames >= 8 ? det.tune(w.f, w.range, z, &snr) : 0;
    if (!f && now_s() < w.until) return;  // speech has gaps: keep trying for a moment
    if (f && (z.mode == USB || z.mode == LSB)) f = tidy_ssb(f);
    { std::lock_guard<std::mutex> g(c.mx); if (c.want.id == w.id) c.want.id = 0; }
    std::string m = "{\"t\":\"tuned\",\"id\":" + std::to_string(w.id) + ",\"f\":" + std::to_string((long long)f) + "}";
    c.push(frame(1, m.data(), m.size()), 1 << 20);
}

// Steps the dongle through a band wider than it can receive at once and collects what it finds.
struct Scan {
    int client = 0, pos = 0;
    std::vector<double> stops;
    double hop_at = 0;

    void hop(double c) {
        { std::lock_guard<std::mutex> g(g_tuner.mx); g_tuner.override_center = c; g_tuner.center_dirty = true; }
        g_tuner.cv.notify_one();
        hop_at = now_s();
    }
    void begin(Client& c) {
        Settings s;
        { std::lock_guard<std::mutex> g(c.mx); s = c.set; }
        double lo = 1e12, hi = 0;
        for (auto& z : s.watch) { lo = std::min(lo, z.lo); hi = std::max(hi, z.hi); }
        stops.clear();
        const double w = FS * 0.88;
        int n = std::clamp(int(ceil((hi - lo) / w)), 1, 40);
        for (int i = 0; i < n; i++) stops.push_back(std::clamp((lo + hi) / 2 + (i - (n - 1) / 2.0) * w, FMIN, FMAX));
        client = c.id; pos = 0;
        hop(stops[0]);
    }
    void end() {
        client = 0;
        g_scan_by = 0;
        g_scan_stop = false;
        hop(0);
        broadcast_state();
    }
    void step(std::vector<std::shared_ptr<Client>>& cl, Detector& det) {
        Client* c = nullptr;
        for (auto& k : cl) if (k->id == client && !k->dead) c = k.get();
        if (!c || g_scan_stop || now_s() - hop_at > 4) return end();
        if (fabs(det.center - stops[pos]) > 1) return;
        std::vector<Zone> zones;
        { std::lock_guard<std::mutex> g(c->mx); zones = c->set.watch; }
        // Broadcast stations are always there; voices need a longer look.
        int need = !zones.empty() && zones[0].mode == WFM ? 16 : 32;
        if (det.frames < 8 || det.frames % 8) return;
        det.prepare();
        double now = now_s();
        if (det.frames >= 16)  // the automatic gain has settled by now
            for (auto& z : zones) {
                auto f = det.find(z, true);
                merge(*c, z, f, now);
                for (auto& t : c->tracks) for (auto& s : f) if (fabs(t.f - s.f) < z.bw * 0.5) t.hits = std::max(t.hits, 2);
            }
        if (det.frames < need) return;
        send_tracks(*c, det.center, now);
        std::string m = "{\"t\":\"progress\",\"done\":" + std::to_string(pos + 1) + ",\"of\":" + std::to_string(stops.size()) + "}";
        c->push(frame(1, m.data(), m.size()), 1 << 20);
        if (++pos < int(stops.size())) hop(stops[pos]); else end();
    }
};

static void look_around(Client& c, Detector& det, bool tick) {
    answer_tune(c, det);
    std::vector<Zone> zones; int id;
    { std::lock_guard<std::mutex> g(c.mx); zones = c.set.watch; id = c.set.watch_id; }
    if (id != c.tracks_id) { c.tracks.clear(); c.tracks_id = id; }
    if (zones.empty() || det.frames < 8) return;
    double now = now_s();
    for (auto& z : zones) merge(c, z, det.find(z, true), now);
    if (tick) send_tracks(c, det.center, now);
}

// Which Morse stations to decode: those in open lists, and whatever somebody listens to in CW mode.
static void choose_cw(std::list<CwChannel>& ch, std::vector<std::shared_ptr<Client>>& cl, double center, double now) {
    std::vector<double> want;
    for (auto& c : cl) {
        std::lock_guard<std::mutex> g(c->mx);
        if (c->set.audio && c->set.mode == CW) want.push_back(c->set.vfo);
    }
    for (auto& c : cl) {
        { std::lock_guard<std::mutex> g(c->mx); if (!c->set.decode) continue; }
        std::vector<Track> t;
        for (auto& k : c->tracks) if (k.mode == CW && k.hits >= 2 && now - k.seen < 20) t.push_back(k);
        std::sort(t.begin(), t.end(), [](const Track& a, const Track& b) { return a.snr > b.snr; });
        for (size_t i = 0; i < std::min<size_t>(t.size(), 12); i++) want.push_back(t[i].f);
    }
    for (double f : want) {
        if (fabs(f - center) > USABLE) continue;
        auto i = std::find_if(ch.begin(), ch.end(), [&](CwChannel& k) { return fabs(k.f0 - f) < 45; });
        if (i == ch.end()) {
            if (ch.size() >= 24) continue;
            ch.emplace_back(f);
            i = std::prev(ch.end());
        }
        i->wanted = now;
    }
    ch.remove_if([&](CwChannel& k) { return now - k.wanted > 30; });
}

static void send_cw(std::list<CwChannel>& ch, std::vector<std::shared_ptr<Client>>& cl) {
    std::string s = "{\"t\":\"cw\",\"list\":[";
    bool first = true;
    for (auto& k : ch) {
        if (!k.dec.sensible()) continue;
        s += std::string(first ? "" : ",") + "[" + std::to_string((long long)k.f) + "," + std::to_string(k.dec.wpm()) + ",\"" + k.dec.text + "\"]";
        first = false;
    }
    s += "]}";
    auto f = frame(1, s.data(), s.size());
    for (auto& c : cl) {
        bool want;
        { std::lock_guard<std::mutex> g(c->mx); want = c->set.decode || (c->set.audio && c->set.mode == CW); }
        if (want) c->push(f, 1 << 20);
    }
}

// Aircraft, for listeners who have the radar open. Works only while the receiver stands on 1090 MHz.
static void watch_planes(const std::vector<std::shared_ptr<Client>>& cl, const Bytes& raw, double center) {
    static Adsb adsb;
    adsb.lat0 = g_home[0]; adsb.lon0 = g_home[1];
    static double told = 0;
    static long before = 0;
    bool want = false;
    for (auto& c : cl) { std::lock_guard<std::mutex> g(c->mx); want |= c->set.planes; }
    if (!want) return;
    double now = now_s();
    if (fabs(center - 1090e6) < 100e3 && !g_scan_by) adsb.feed(raw.data(), raw.size() / 2, now);
    if (now - told < 1) return;
    std::string m = "{\"t\":\"planes\",\"rate\":" + std::to_string(adsb.heard - before) + ",\"on\":" + (fabs(center - 1090e6) < 100e3 ? "true" : "false") + ",\"list\":" + adsb.json(now) + "}";
    told = now; before = adsb.heard;
    auto f = frame(1, m.data(), m.size());
    for (auto& c : cl) {
        { std::lock_guard<std::mutex> g(c->mx); if (!c->set.planes) continue; }
        c->push(f, 1 << 20);
    }
}

static void dsp_thread() {
    std::list<CwChannel> cw;
    Detector det;
    Scan scan;
    int looks = 0;
    cvec hist(N), X(N), sbuf(NS), swin(NS), S(NS);
    std::vector<float> win(NS), P(NS);
    double ws = 0;
    for (int i = 0; i < NS; i++) {  // Blackman-Harris: strong stations do not smear over weak ones
        double t = 2 * M_PI * i / NS;
        win[i] = 0.35875 - 0.48829 * cos(t) + 0.14128 * cos(2 * t) - 0.01168 * cos(3 * t);
        ws += win[i];
    }
    for (auto& w : win) w /= ws;
    cf dc(0, 0);
    uint64_t blk = 0;
    int sfill = 0;
    float noise = 1e-10f;  // power per Hz
    std::vector<float> pick(NS / 10);
    double scenter = 0;
    std::vector<std::shared_ptr<Client>> cl;

    while (!g_quit) {
        Bytes raw;
        {
            std::unique_lock<std::mutex> l(g_iqmx);
            g_iqcv.wait_for(l, std::chrono::milliseconds(500), [] { return !g_iq.empty(); });
            if (g_iq.empty()) continue;
            raw = std::move(g_iq.front());
            g_iq.pop_front();
        }
        auto_gain(raw);
        { std::lock_guard<std::mutex> g(g_cmx); cl.assign(g_clients.begin(), g_clients.end()); }
        double center = g_tuner.live;
        if (center != scenter) { sfill = 0; scenter = center; det.reset(center); cw.clear(); }
        if (cl.empty() && scan.client) scan.end();
        watch_planes(cl, raw, center);

        for (size_t off = 0; off + 2 * L <= raw.size(); off += 2 * L, blk++) {
            std::copy(hist.begin() + L, hist.end(), hist.begin());
            cf sum(0, 0);
            const uint8_t* r = &raw[off];
            for (int i = 0; i < L; i++) {
                cf v((r[2 * i] - 127.5f) / 127.5f, (r[2 * i + 1] - 127.5f) / 127.5f);
                sum += v;
                hist[L + i] = v - dc;
            }
            // Very slow DC tracking (several seconds) so a carrier tuned to the centre survives.
            dc += (sum / float(L) - dc) * (blk < 500 ? 0.02f : 0.0005f);
            if (cl.empty()) { det.frames = 0; continue; }

            bool any = false;
            for (auto& c : cl) { std::lock_guard<std::mutex> g(c->mx); any |= c->set.audio; }
            if (any || !cw.empty()) {
                g_fwd->run(hist, X);
                for (auto& k : cw) k.feed(X, center);
                for (auto& c : cl) if (!c->dead) process_client(*c, X, center, blk, noise);
            }

            std::copy(hist.begin() + L, hist.end(), sbuf.begin() + sfill);
            sfill += L;
            if (sfill < NS) continue;
            sfill = 0;
            for (int i = 0; i < NS; i++) swin[i] = sbuf[i] * win[i];
            g_spec->run(swin, S);
            for (int i = 0; i < NS; i++) P[i] = std::norm(S[i]);
            // Noise density from the quiet fifth of the band. For noise the bins are exponentially
            // distributed (20th percentile = 0.223 of the mean); 2.004 is the window's noise width.
            for (size_t i = 0; i < pick.size(); i++) pick[i] = P[(int(i) * 8 - int(pick.size()) * 4) & (NS - 1)];
            std::nth_element(pick.begin(), pick.begin() + pick.size() / 5, pick.end());
            float d = pick[pick.size() / 5] / 0.223f / (2.004f * FS / NS);
            noise = d > noise * 4 || d < noise / 4 ? d : noise + (d - noise) * 0.2f;
            det.add(P);
            if (g_scan_by) {
                if (!scan.client) for (auto& c : cl) if (c->id == g_scan_by) scan.begin(*c);
                if (scan.client) scan.step(cl, det); else g_scan_by = 0;
                continue;  // no picture and no sound while the dongle is hopping
            }
            if (det.frames % 8 == 0) {  // four times a second
                det.prepare();
                looks++;
                for (auto& c : cl) if (!c->dead) look_around(*c, det, looks % 2 == 0);
                choose_cw(cw, cl, center, now_s());
                if (!cw.empty() && looks % 2) send_cw(cw, cl);
            }
            for (auto& c : cl) {
                if (c->dead) continue;
                Settings s;
                { std::lock_guard<std::mutex> g(c->mx); s = c->set; }
                if (++c->specn >= s.view_div) { c->specn = 0; send_spectrum(*c, s, P, center); }
            }
        }
    }
}

// ---------------------------------------------------------------- HTTP / WebSocket

static bool send_all(int fd, const void* p, size_t n) {
    auto b = static_cast<const char*>(p);
    while (n) {
        ssize_t k = send(fd, b, n, MSG_NOSIGNAL);
        if (k <= 0) return false;
        b += k; n -= k;
    }
    return true;
}
static bool recv_all(int fd, void* p, size_t n) {
    auto b = static_cast<char*>(p);
    while (n) {
        ssize_t k = recv(fd, b, n, 0);
        if (k <= 0) return false;
        b += k; n -= k;
    }
    return true;
}

static void handle_command(Client& c, const std::string& msg) {
    std::istringstream in(msg);
    std::string cmd;
    in >> cmd;
    if (cmd == "tune" || cmd == "bw" || cmd == "sql") {
        double v;
        if (!(in >> v) || !std::isfinite(v)) return;
        std::lock_guard<std::mutex> g(c.mx);
        if (cmd == "tune") c.set.vfo = std::clamp(v, FMIN, FMAX);
        if (cmd == "bw") c.set.bw = clamp_bw(c.set.mode, v);
        if (cmd == "sql") c.set.squelch = std::clamp(v, -1.0, 80.0);
    } else if (cmd == "mode") {
        std::string m; double bw = 0;
        in >> m >> bw;
        for (int i = 0; i < 7; i++)
            if (m == MODE_NAMES[i]) {
                std::lock_guard<std::mutex> g(c.mx);
                c.set.mode = Mode(i);
                c.set.bw = clamp_bw(Mode(i), std::isfinite(bw) ? bw : 0);
            }
    } else if (cmd == "stereo" || cmd == "audio" || cmd == "opus" || cmd == "decode" || cmd == "planes" || (cmd == "raw" && c.robot)) {
        int v = 0; in >> v;
        std::lock_guard<std::mutex> g(c.mx);
        (cmd == "planes" ? c.set.planes : cmd == "raw" ? c.set.raw : cmd == "audio" ? c.set.audio : cmd == "opus" ? c.set.opus : cmd == "decode" ? c.set.decode : c.set.stereo) = v;
    } else if (cmd == "clean") {  // clean <noise reduction 0-100> <notch> <blanker> <voice> [automatic] [tone -10..10]
        int nr, notch, blank, voice, automatic = 0, tone = 0;
        if (!(in >> nr >> notch >> blank >> voice)) return;
        if (in >> automatic) in >> tone;
        std::lock_guard<std::mutex> g(c.mx);
        c.set.clean = {std::clamp(nr, 0, 100), notch != 0, blank != 0, voice != 0, automatic != 0, std::clamp(tone, -10, 10)};
    } else if (cmd == "fine") {  // fine <0|1>: report when a voice should be tuned better
        int v = 0;
        in >> v;
        std::lock_guard<std::mutex> g(c.mx);
        c.set.fine = v != 0;
    } else if (cmd == "view") {
        double ce, sp; int n = 1024, div = 1;
        if (!(in >> ce >> sp >> n >> div) || !std::isfinite(ce) || !std::isfinite(sp)) return;
        std::lock_guard<std::mutex> g(c.mx);
        c.set.view_center = std::clamp(ce, 0.0, 2e9);
        c.set.view_span = std::clamp(sp, 4000.0, double(FS));
        c.set.view_bins = std::clamp(n, 64, 2048);
        c.set.view_div = std::clamp(div, 1, 30);
    } else if (cmd == "center") {
        double v;
        if (!(in >> v) || !std::isfinite(v)) return;
        {
            std::lock_guard<std::mutex> g(g_tuner.mx);
            if (g_scan_by) g_scan_stop = true;
            g_tuner.center = std::round(std::clamp(v, FMIN, FMAX));
            g_tuner.center_dirty = true;
        }
        g_tuner.cv.notify_one();
        broadcast_state(c.id);
    } else if (cmd == "gain") {
        int v;
        if (!(in >> v)) return;
        {
            std::lock_guard<std::mutex> g(g_tuner.mx);
            if (v >= 0 && !g_tuner.gains.empty())
                v = *std::min_element(g_tuner.gains.begin(), g_tuner.gains.end(),
                                      [v](int a, int b) { return abs(a - v) < abs(b - v); });
            g_tuner.gain = v < 0 ? -1 : v;
            g_tuner.gain_dirty = true;
        }
        g_tuner.cv.notify_one();
        broadcast_state(c.id);
    } else if (cmd == "watch") {  // watch <id> <count> { lo hi mode bw step go }...
        int id = 0, n = 0;
        in >> id >> n;
        std::vector<Zone> zones;
        for (int i = 0; i < std::min(n, 16); i++) {
            Zone z; std::string m;
            if (!(in >> z.lo >> z.hi >> m >> z.bw >> z.step >> z.go)) return;
            int k = std::find(MODE_NAMES, MODE_NAMES + 7, m) - MODE_NAMES;
            if (k == 7 || !(z.lo < z.hi) || z.lo < 0 || z.hi > 2e9 || !std::isfinite(z.step + z.go + z.bw)) return;
            z.mode = Mode(k);
            z.bw = clamp_bw(z.mode, z.bw);
            z.step = std::clamp(z.step, 0.0, 1e6);
            zones.push_back(z);
        }
        std::lock_guard<std::mutex> g(c.mx);
        c.set.watch = zones;
        c.set.watch_id = id;
    } else if (cmd == "autotune") {  // autotune <id> <hz> <range> <step> <go>
        TuneRequest w;
        if (!(in >> w.id >> w.f >> w.range >> w.step >> w.go) || !std::isfinite(w.f + w.range + w.step + w.go)) return;
        w.range = std::clamp(w.range, 100.0, 400e3);
        w.until = now_s() + 1.2;
        std::lock_guard<std::mutex> g(c.mx);
        c.want = w;
    } else if (cmd == "scan") {
        int on = 0, none = 0;
        in >> on;
        if (!on) { if (g_scan_by == c.id) g_scan_stop = true; return; }
        { std::lock_guard<std::mutex> g(c.mx); if (c.set.watch.empty()) return; }
        if (g_scan_by.compare_exchange_strong(none, c.id)) broadcast_state(c.id);
    } else if (cmd == "ping") {
        std::string t; in >> t;
        std::string s = "{\"t\":\"pong\",\"id\":" + std::to_string(atoll(t.c_str())) + "}";
        c.push(frame(1, s.data(), s.size()), 1 << 20);
    }
}

static void writer(std::shared_ptr<Client> c) {
    for (;;) {
        std::shared_ptr<Bytes> f;
        {
            std::unique_lock<std::mutex> l(c->qmx);
            c->qcv.wait(l, [&] { return c->dead || !c->queue.empty(); });
            if (c->dead) return;
            f = std::move(c->queue.front());
            c->queue.pop_front();
            c->queued -= f->size();
        }
        if (!send_all(c->fd, f->data(), f->size())) { c->kill(); return; }
    }
}

static std::string header(const std::string& req, const std::string& name) {
    std::string low = req, key = "\r\n" + name + ":";
    std::transform(low.begin(), low.end(), low.begin(), ::tolower);
    size_t p = low.find(key);
    if (p == std::string::npos) return "";
    p += key.size();
    size_t e = req.find("\r\n", p);
    while (p < e && req[p] == ' ') p++;
    while (e > p && req[e - 1] == ' ') e--;
    return req.substr(p, e - p);
}

// Moves the dongle for the scanner without touching the frequency the listeners left; 0 goes back to it.
static void roam(double f) {
    std::lock_guard<std::mutex> g(g_tuner.mx);
    if (g_tuner.override_center == f) return;
    g_tuner.override_center = f;
    g_tuner.center_dirty = true;
    g_tuner.cv.notify_one();
}

static void connection(int fd) {
    timeval tv{10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int one = 1, sb = 131072;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sb, sizeof sb);

    std::string req;
    char ch;
    while (req.size() < 16384 && req.find("\r\n\r\n") == std::string::npos) {
        if (recv(fd, &ch, 1, 0) != 1) { close(fd); return; }
        req += ch;
    }
    auto reply = [&](const std::string& status, const std::string& body) {
        std::string r = "HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                        std::to_string(body.size()) + "\r\n\r\n" + body;
        send_all(fd, r.data(), r.size());
        close(fd);
    };
    if (req.rfind("GET /status ", 0) == 0) {
        std::string s = state_json("status", 0) + ",\"tuned\":[";  // what the listeners have on their dials, for the little display
        std::lock_guard<std::mutex> g(g_cmx);
        bool first = true;
        for (auto& k : g_clients) {
            if (k->robot) continue;
            std::lock_guard<std::mutex> h(k->mx);
            s += std::string(first ? "" : ",") + "{\"f\":" + std::to_string(llround(k->set.vfo)) + ",\"mode\":\"" + MODE_NAMES[k->set.mode] +
                 "\",\"on\":" + (k->set.audio ? "true" : "false") + "}";
            first = false;
        }
        return reply("200 OK", s + "]}");
    }

    std::string key = header(req, "sec-websocket-key"), origin = header(req, "origin"), host = header(req, "host");
    bool robot = req.rfind("GET /robot ", 0) == 0 && origin.empty();  // nginx passes only /ws, so this is local
    if ((!robot && req.rfind("GET /ws ", 0) != 0) || key.empty()) return reply("404 Not Found", "{}");
    // Other web pages must not be able to use a logged-in visitor's session.
    // A reverse proxy may rewrite Host; it then passes the original on, and pages cannot forge that header.
    size_t sl = origin.find("://");
    std::string from = sl == std::string::npos ? "" : origin.substr(sl + 3);
    if (!origin.empty() && from != host && from != header(req, "x-forwarded-host")) return reply("403 Forbidden", "{}");

    auto c = std::make_shared<Client>();
    static std::atomic<int> ids{0};
    c->robot = robot;
    c->fd = fd; c->id = ++ids; c->last_rx = now_s();
    { std::lock_guard<std::mutex> g(g_tuner.mx); c->set.vfo = c->set.view_center = g_tuner.center; }
    {
        std::lock_guard<std::mutex> g(g_cmx);
        if (count_clients(robot) < MAX_CLIENTS) g_clients.push_back(c);
        else c->dead = true;
    }
    if (c->dead) return reply("503 Service Unavailable", "{}");
    if (!robot && !g_scan_by) roam(0);  // a listener came: the receiver is theirs

    std::string acc = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char sha[20], b64[40];
    SHA1((const unsigned char*)acc.data(), acc.size(), sha);
    EVP_EncodeBlock(b64, sha, 20);
    std::string up = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                     std::string((char*)b64) + "\r\n\r\n";
    send_all(fd, up.data(), up.size());
    std::thread w(writer, c);
    std::string hello = state_json("hello", 0) + ",\"you\":" + std::to_string(c->id) + "}";
    c->push(frame(1, hello.data(), hello.size()), 1 << 20);
    broadcast_state(c->id);  // in its name: a page that has just asked for its own station must not take this for somebody's retuning

    while (!c->dead) {
        uint8_t h[2];
        ssize_t k = recv(fd, h, 1, 0);
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            // The page pings every few seconds; background tabs may slow down to once a minute.
            if (now_s() - c->last_rx > 150) break;
            continue;
        }
        if (k != 1 || !recv_all(fd, h + 1, 1)) break;
        uint64_t n = h[1] & 127;
        if (n == 126) { uint8_t e[2]; if (!recv_all(fd, e, 2)) break; n = e[0] << 8 | e[1]; }
        else if (n == 127) break;
        if (!(h[1] & 128) || n > 4096) break;
        uint8_t mask[4];
        std::string p(n, 0);
        if (!recv_all(fd, mask, 4) || (n && !recv_all(fd, &p[0], n))) break;
        for (size_t i = 0; i < n; i++) p[i] ^= mask[i & 3];
        c->last_rx = now_s();
        int op = h[0] & 15;
        if (op == 8) break;
        if (op == 9) c->push(frame(10, p.data(), p.size()), 1 << 20);
        if (op == 1 && robot && p.rfind("roam ", 0) == 0) {
            double f = atof(p.c_str() + 5);
            std::lock_guard<std::mutex> g(g_cmx);  // so that no listener can slip in between
            if (!count_clients(false) && !g_scan_by) roam(f > 0 ? std::clamp(f, FMIN, FMAX) : 0);
        } else if (op == 1) handle_command(*c, p);
    }
    {
        std::lock_guard<std::mutex> g(g_cmx);
        g_clients.remove(c);
        if (robot && !count_clients(true) && !g_scan_by) roam(0);
    }
    c->kill();
    w.join();
    close(fd);
    broadcast_state();
}

// ---------------------------------------------------------------- main

int main(int argc, char** argv) {
    int port = 9100;
    std::string file;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string a = argv[i];
        if (a == "--port") port = atoi(argv[i + 1]);
        else if (a == "--file") file = argv[i + 1];
        else if (a == "--state") g_state_file = argv[i + 1];
        else if (a == "--home") sscanf(argv[i + 1], "%lf,%lf", &g_home[0], &g_home[1]);
        else if (a == "--center") g_tuner.center = atof(argv[i + 1]);
    }
    if (!g_state_file.empty()) {
        std::ifstream f(g_state_file);
        double c; int g;
        if (f >> c >> g && c >= FMIN && c <= FMAX) { g_tuner.center = c; g_tuner.gain = g; }
    }
    g_tuner.live = g_tuner.center;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, [](int) { _exit(0); });
    signal(SIGINT, [](int) { _exit(0); });

    std::string wisdom = g_state_file.empty() ? "" : g_state_file + ".fftw";  // makes restarts instant
    if (!wisdom.empty()) fftwf_import_wisdom_from_filename(wisdom.c_str());
    fftwf_set_timelimit(0.7);  // per plan; unlimited planning takes tens of seconds on a Pi
    g_fwd = new Fft(N, FFTW_FORWARD);
    g_spec = new Fft(NS, FFTW_FORWARD);
    g_r16 = new RealFft(512);
    g_r48 = new RealFft(1536);
    VoiceTune::prepare();
    for (int m : {128, 384, 1920}) g_small[m] = {new Fft(m, FFTW_FORWARD), new Fft(m, FFTW_BACKWARD)};

    if (!wisdom.empty()) fftwf_export_wisdom_to_filename(wisdom.c_str());

    int ls = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in ad{};
    ad.sin_family = AF_INET;
    ad.sin_port = htons(port);
    ad.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // only nginx may talk to us
    if (bind(ls, (sockaddr*)&ad, sizeof ad) || listen(ls, 16)) { perror("listen"); return 1; }

    std::thread(dsp_thread).detach();
    if (file.empty()) std::thread(dongle_thread).detach();
    else std::thread(file_thread, file).detach();
    std::thread(control_thread).detach();
    fprintf(stderr, "metrosdr listening on 127.0.0.1:%d\n", port);
    for (;;) {
        int fd = accept4(ls, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) { usleep(100000); continue; }
        std::thread(connection, fd).detach();
    }
}
