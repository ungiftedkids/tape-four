// Carries USB audio from the input callback to the output callback.
//
// The FM-1 and the phone's converter run from different crystals (and usually different rates, 44.1 vs 48 kHz).
// A plain FIFO between them slowly fills or drains until it clicks. This one resamples with a windowed sinc whose
// ratio is steered by a slow PI loop, so the delay stays constant and no sample is ever dropped or repeated.
#pragma once
#include <vector>
#include "common.h"

namespace t4 {

class InputLink {
public:
    static constexpr int kTaps = 48, kPhases = 256;
    static constexpr uint32_t kCap = 1u << 15;       // frames, 0.7 s at 44.1 kHz

    // Not real-time safe. Call only while neither callback uses the link (active == false and the gate is quiescent).
    void configure(double inRate) {
        inRate_ = inRate;
        ratio_ = inRate / kRate;
        buildKernel(std::min(1.0, 1.0 / ratio_));
        buf_.assign(size_t(kCap) * 2, 0.f);
        tmp_.assign(size_t(kBlock * 5 + kTaps + 8) * 2, 0.f);
        w_ = 0; r_ = 0; frac_ = 0; lastPushNs_ = 0; pushMax_ = 0; pullMax_ = kBlock;
        margin_ = inRate * 0.003; errLp_ = 0; integ_ = 0; errLp2_ = 0; settled_ = 0; priming_ = true; fade_ = 0;
        underruns = 0; delay = 0;
    }
    void setActive(bool a) { active_.store(a); }
    bool active() const { return active_.load(); }

    // Input callback.
    void push(const float* in, int channels, int n, int64_t nowNs) {
        if (!active_.load(std::memory_order_acquire) || channels < 1) return;
        const uint64_t w = w_.load(std::memory_order_relaxed);
        for (int i = 0; i < n; i++) {
            const uint32_t k = uint32_t(w + i) & (kCap - 1);
            buf_[k * 2] = in[i * channels];
            buf_[k * 2 + 1] = in[i * channels + (channels > 1 ? 1 : 0)];
        }
        if (n > pushMax_.load(std::memory_order_relaxed)) pushMax_.store(n, std::memory_order_relaxed);
        lastPushNs_.store(nowNs, std::memory_order_relaxed);
        w_.store(w + n, std::memory_order_release);
    }

    // The size of the output callback, before it is split into blocks: that much is taken at once.
    void beginPull(int n, int64_t nowNs) {
        if (!active_.load(std::memory_order_acquire)) return;
        if (n > pullMax_) pullMax_ = n;
        pulled_ = 0;
        nowNs_ = nowNs;
    }

    // Output callback, n <= kBlock. Returns false (and silence) while there is no signal.
    bool pull(float* out, int n) {
        if (!active_.load(std::memory_order_acquire)) return gap(out, n);
        const uint64_t w = w_.load(std::memory_order_acquire);
        const int burst = pushMax_.load(std::memory_order_relaxed);
        if (!burst) return gap(out, n);
        // Input arrives in lumps; counting the time since the last lump turns the staircase into a straight line.
        const double since = double(nowNs_ - lastPushNs_.load(std::memory_order_relaxed)) * 1e-9 * inRate_;
        const double ext = std::clamp(since, 0.0, 2.0 * burst);
        const double goal = kTaps + burst + pullMax_ * ratio_ + margin_;
        double level = double(int64_t(w - r_)) - frac_ + ext + pulled_ * ratio_;
        if (priming_) {
            if (double(int64_t(w - r_)) < goal) return gap(out, n);
            r_ = w - uint64_t(std::max(goal - ext, 1.0));
            frac_ = 0; errLp_ = errLp2_ = 0; priming_ = false; fade_ = 0;
            level = goal;
        }
        double err = level - goal;
        if (err > goal + 4096 || int64_t(w - r_) > int64_t(kCap) - 4 * burst) { priming_ = true; return gap(out, n); }

        // Learn the clock difference quickly at first, then relax until the steering is far too slow to hear.
        const double dt = double(n) / kRate;
        settled_ += dt;
        const double omega = 0.045 + 0.155 * std::exp(-settled_ / 12);     // rad/s
        const double lp = dt / (0.8 + dt);
        errLp_ += (err - errLp_) * lp;
        errLp2_ += (errLp_ - errLp2_) * lp;
        integ_ = std::clamp(integ_ + omega * omega / inRate_ * errLp2_ * dt, -0.003, 0.003);
        const double corr = std::clamp(2 * omega / inRate_ * errLp2_ + integ_, -0.004, 0.004);
        const double step = ratio_ * (1 + corr);

        const int need = int(frac_ + step * n) + kTaps + 1;
        if (int64_t(w - r_) < need) {                             // ran dry: hide the edge, then run with more reserve
            underruns.fetch_add(1, std::memory_order_relaxed);
            margin_ = std::min(margin_ + inRate_ * 0.002, inRate_ * 0.08);
            priming_ = true;
            return gap(out, n);
        }
        for (int i = 0; i < need; i++) {
            const uint32_t k = uint32_t(r_ + i) & (kCap - 1);
            tmp_[i * 2] = buf_[k * 2]; tmp_[i * 2 + 1] = buf_[k * 2 + 1];
        }
        double p = frac_;
        for (int i = 0; i < n; i++) {
            const int ip = int(p);
            const double ph = (p - ip) * kPhases;
            const int k = std::min(int(ph), kPhases - 1);
            const float f = float(ph - k);
            const float* a = &kern_[size_t(k) * kTaps];
            const float* b = a + kTaps;
            const float* s = &tmp_[size_t(ip) * 2];
            float l = 0, r = 0;
            for (int t = 0; t < kTaps; t++) {
                const float c = a[t] + f * (b[t] - a[t]);
                l += c * s[t * 2]; r += c * s[t * 2 + 1];
            }
            if (fade_ < 1.f) { fade_ = std::min(1.f, fade_ + 1.f / 192); l *= fade_; r *= fade_; }
            out[i * 2] = l; out[i * 2 + 1] = r;
            p += step;
        }
        const int adv = int(p);
        frac_ = p - adv;
        r_ += uint64_t(adv);
        pulled_ += n;
        lastL_ = out[(n - 1) * 2]; lastR_ = out[(n - 1) * 2 + 1];
        delay.store(float((goal - kTaps / 2) / ratio_), std::memory_order_relaxed);
        return true;
    }
    double correction() const { return integ_; }

    std::atomic<int> underruns{0};
    std::atomic<float> delay{0};     // how long a sample waits in here, in tape frames

private:
    bool gap(float* out, int n) {
        for (int i = 0; i < n; i++) { lastL_ *= 0.97f; lastR_ *= 0.97f; out[i * 2] = lastL_; out[i * 2 + 1] = lastR_; }
        if (std::fabs(lastL_) + std::fabs(lastR_) < 1e-9f) lastL_ = lastR_ = 0;
        return false;
    }
    static double bessel0(double x) { double s = 1, t = 1; for (int k = 1; k < 40; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; }
    void buildKernel(double cutoff) {
        kern_.assign(size_t(kPhases + 1) * kTaps, 0.f);
        const double beta = 9.0, half = kTaps / 2.0;
        for (int p = 0; p <= kPhases; p++) {
            double sum = 0;
            float* row = &kern_[size_t(p) * kTaps];
            for (int t = 0; t < kTaps; t++) {
                const double x = t - (half - 1) - double(p) / kPhases;
                const double u = x / half;
                const double win = std::fabs(u) >= 1 ? 0 : bessel0(beta * std::sqrt(1 - u * u)) / bessel0(beta);
                const double a = M_PI * x * cutoff;
                const double v = (std::fabs(a) < 1e-9 ? 1 : std::sin(a) / a) * win;
                row[t] = float(v); sum += v;
            }
            for (int t = 0; t < kTaps; t++) row[t] = float(row[t] / sum);
        }
    }

    double inRate_ = 44100, ratio_ = 0.91875;
    std::vector<float> buf_, tmp_, kern_;
    std::atomic<uint64_t> w_{0};
    std::atomic<int64_t> lastPushNs_{0};
    std::atomic<int> pushMax_{0};
    std::atomic<bool> active_{false};
    // output callback only
    uint64_t r_ = 0;
    double frac_ = 0, margin_ = 0, errLp_ = 0, errLp2_ = 0, integ_ = 0, settled_ = 0;
    int pullMax_ = kBlock, pulled_ = 0;
    int64_t nowNs_ = 0;
    bool priming_ = true;
    float fade_ = 0, lastL_ = 0, lastR_ = 0;
};

}  // namespace t4
