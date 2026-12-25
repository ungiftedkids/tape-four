// Four tracks -> pan and faders -> tape character -> master limiter. Used live and for the WAV export.
#pragma once
#include "tape.h"

namespace t4 {

struct MixParams {
    std::atomic<float> fader[kTracks] = {0.75f, 0.75f, 0.75f, 0.75f};
    std::atomic<float> pan[kTracks] = {0.f, 0.f, 0.f, 0.f};      // -1 .. 1, a balance control: centre leaves stereo untouched
    std::atomic<bool> mute[kTracks] = {};
    std::atomic<float> color{0.35f};                             // tape saturation, bass bump, treble loss, hiss
    std::atomic<float> wobble{0.15f};                            // wow and flutter
};

// tanh with first-order antiderivative anti-aliasing: warm without the digital fizz.
class Saturator {
public:
    float run(float x) {
        const double fx = logCosh(x), d = double(x) - x1_;
        const double y = std::fabs(d) > 1e-4 ? (fx - f1_) / d : std::tanh(0.5 * (double(x) + x1_));
        x1_ = x; f1_ = fx;
        return float(y);
    }
private:
    static double logCosh(double x) { const double a = std::fabs(x); return a + std::log1p(std::exp(-2 * a)) - M_LN2; }
    double x1_ = 0, f1_ = 0;
};

struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
    float run(float x) { const float y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; }
    void lowpass(float hz, float q) {
        const float w = 2 * float(M_PI) * hz / kRate, c = std::cos(w), al = std::sin(w) / (2 * q), a0 = 1 + al;
        b1 = (1 - c) / a0; b0 = b2 = b1 / 2; a1 = -2 * c / a0; a2 = (1 - al) / a0;
    }
    void peak(float hz, float q, float db) {
        const float A = std::pow(10.f, db / 40), w = 2 * float(M_PI) * hz / kRate, c = std::cos(w), al = std::sin(w) / (2 * q), a0 = 1 + al / A;
        b0 = (1 + al * A) / a0; b1 = a1 = -2 * c / a0; b2 = (1 - al * A) / a0; a2 = (1 - al / A) / a0;
    }
};

class TapeSound {
public:
    void run(float* io, int n, float color, float wobble, bool moving) {
        color_ += (color - color_) * 0.08f; if (std::fabs(color - color_) < 1e-4f) color_ = color;
        const float wob0 = wob_;
        wob_ += (wobble - wob_) * 0.02f; if (std::fabs(wobble - wob_) < 1e-4f) wob_ = wobble;
        if (color_ != tuned_) {
            for (int c = 0; c < 2; c++) {
                bump_[c].peak(85, 0.8f, 3.f * color_);
                lp_[c].lowpass(20000.f * std::pow(0.36f, color_), 0.64f);   // 20 kHz -> 7.2 kHz
            }
            tuned_ = color_;
        }
        const float drive = dbToGain(-9.f + 17.f * color_), make = 1.f / drive * (1.f + 0.35f * color_);
        const float wet = std::min(1.f, color_ * 6.f);                      // fully clean at zero
        if (wet == 0.f && wob0 == 0.f && wob_ == 0.f) {                     // nothing to add: keep the delay line fed and pass through
            for (int i = 0; i < n; i++) { line_[0][lw_] = io[i * 2]; line_[1][lw_] = io[i * 2 + 1]; lw_ = (lw_ + 1) & (kLine - 1); }
            hiss_ = 0;
            return;
        }
        const float hissTarget = moving ? color_ * color_ * 0.0016f : 0.f;
        for (int i = 0; i < n; i++) {
            // wow (slow, drifting) and flutter (fast) as a modulated delay
            const float wob = wob0 + (wob_ - wob0) * float(i + 1) / float(n);
            float d = 0;
            if (wob > 0.f) {
                wowPh_ += 0.55 / kRate; flPh_ += 6.8 / kRate;
                if (wowPh_ >= 1) wowPh_ -= 1;
                if (flPh_ >= 1) flPh_ -= 1;
                drift_ += (noise() - drift_) * 0.00006f;
                const float wow = 0.5f + 0.5f * std::sin(2 * float(M_PI) * float(wowPh_));
                const float fl = 0.5f + 0.5f * std::sin(2 * float(M_PI) * float(flPh_));
                d = wob * wob * (wow * 70.f + fl * 2.6f + std::clamp(drift_ * 2500.f, -60.f, 60.f) + 60.f);
            }
            for (int c = 0; c < 2; c++) line_[c][lw_] = io[i * 2 + c];
            hiss_ += (hissTarget - hiss_) * 0.0008f;
            const int di = int(d);
            const float f = d - di;
            for (int c = 0; c < 2; c++) {
                float x;
                if (d <= 0.f) x = io[i * 2 + c];
                else {
                    auto at = [&](int k) { return line_[c][(lw_ - k) & (kLine - 1)]; };
                    const float y0 = at(std::max(di - 1, 0)), y1 = at(di), y2 = at(di + 1), y3 = at(di + 2);
                    const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2 * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                    x = ((c3 * f + c2) * f + c1) * f + y1;
                }
                const float h = noise();
                hs_[c] += (h - hs_[c]) * 0.5f;
                float y = lp_[c].run(sat_[c].run(bump_[c].run(x) * drive) * make) + (h - hs_[c]) * hiss_;
                io[i * 2 + c] = x + (y - x) * wet;
            }
            lw_ = (lw_ + 1) & (kLine - 1);
        }
    }
private:
    static constexpr int kLine = 512;
    float noise() { seed_ = seed_ * 1664525u + 1013904223u; return float(int32_t(seed_)) * 4.6566e-10f; }
    float line_[2][kLine] = {};
    int lw_ = 0;
    double wowPh_ = 0, flPh_ = 0.3;
    float drift_ = 0, color_ = 0, wob_ = 0, tuned_ = -1, hiss_ = 0, hs_[2] = {};
    uint32_t seed_ = 0x1234567;
    Biquad bump_[2], lp_[2];
    Saturator sat_[2];
};

// Clean up to -3 dBFS, then bends smoothly and never passes full scale.
inline float softLimit(float x) {
    constexpr float k = 0.7079f;
    const float a = std::fabs(x);
    if (a <= k) return x;
    return std::copysign(k + (1 - k) * std::tanh((a - k) / (1 - k)), x);
}

class Mixer {
public:
    explicit Mixer(const MixParams& p) : p_(p) {}

    // Mixes n <= kBlock frames of tape at pos (or no tape at all when tape is null) with an optional live signal.
    // ramp0..ramp1 is the start/stop fade. silent: the track being recorded.
    void run(const Tape* tape, int64_t pos, int n, float ramp0, float ramp1, int silent, const float* live, float liveGain,
             float* out, float* trackPeak) {
        std::memset(out, 0, size_t(n) * kFrameBytes);
        float buf[kBlock * 2];
        for (int t = 0; t < kTracks; t++) {
            const float g = p_.mute[t] || t == silent ? 0.f : faderGain(p_.fader[t]);
            const float pan = p_.pan[t];
            const float l1 = g * (pan > 0 ? 1 - pan : 1), r1 = g * (pan < 0 ? 1 + pan : 1);
            const float l0 = first_ ? l1 : gl_[t], r0 = first_ ? r1 : gr_[t];
            // glide over ~4 blocks so that a fast fader move does not zip
            const float le = l0 + (l1 - l0) * 0.35f, re = r0 + (r1 - r0) * 0.35f;
            gl_[t] = std::fabs(le - l1) < 1e-5f ? l1 : le; gr_[t] = std::fabs(re - r1) < 1e-5f ? r1 : re;
            if (!tape) continue;
            tape->read(t, pos, n, buf);
            float pk = 0;
            for (int i = 0; i < n; i++) {
                const float k = float(i + 1) / float(n), env = ramp0 + (ramp1 - ramp0) * k;
                const float a = buf[i * 2] * env * (l0 + (gl_[t] - l0) * k), b = buf[i * 2 + 1] * env * (r0 + (gr_[t] - r0) * k);
                pk = std::max(pk, std::max(std::fabs(a), std::fabs(b)));
                out[i * 2] += a; out[i * 2 + 1] += b;
            }
            if (trackPeak) trackPeak[t] = pk;
        }
        first_ = false;
        const float lg0 = lg_;
        lg_ += (liveGain - lg_) * 0.2f; if (std::fabs(liveGain - lg_) < 1e-5f) lg_ = liveGain;
        if (live) for (int i = 0; i < n; i++) {
            const float g = lg0 + (lg_ - lg0) * float(i + 1) / float(n);
            out[i * 2] += live[i * 2] * g; out[i * 2 + 1] += live[i * 2 + 1] * g;
        }
        sound_.run(out, n, p_.color, p_.wobble, tape != nullptr);
    }
private:
    const MixParams& p_;
    TapeSound sound_;
    float gl_[kTracks] = {}, gr_[kTracks] = {}, lg_ = 0;
    bool first_ = true;
};

}  // namespace t4
