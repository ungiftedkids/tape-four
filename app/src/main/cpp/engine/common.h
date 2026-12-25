// Shared constants and small real-time-safe helpers.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>

namespace t4 {

constexpr int kRate = 48000;                 // the tape and the engine always run at this rate
constexpr int kTracks = 4;
constexpr int kBlock = 128;                  // internal processing block
constexpr int64_t kTapeSeconds = 15 * 60;    // one side of a C30
constexpr int64_t kTapeFrames = kTapeSeconds * kRate;
constexpr int kFrameBytes = 2 * sizeof(float);
constexpr int kPeakFrames = kRate / 4;       // one overview bin = 0.25 s
constexpr int kPeakBins = int(kTapeFrames / kPeakFrames);

inline float dbToGain(float db) { return std::pow(10.f, db / 20.f); }

// Fader law: 0 = off, 0.75 = 0 dB, 1 = +6 dB.
inline float faderDb(float v) {
    if (v >= 0.75f) return (v - 0.75f) * 24.f;
    return -60.f * std::pow(1.f - v / 0.75f, 1.4f);
}
inline float faderGain(float v) { return v <= 0.001f ? 0.f : dbToGain(faderDb(std::min(v, 1.f))); }

inline void atomicMax(std::atomic<float>& a, float v) {
    float cur = a.load(std::memory_order_relaxed);
    while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
}

// Lets a control thread wait until the audio callback can no longer hold a pointer it loaded earlier.
class CallbackGate {
public:
    void enter() { count_.fetch_add(1); }    // odd: inside the callback
    void leave() { count_.fetch_add(1); }
    void waitQuiescent() const {
        const uint32_t c = count_.load();
        if (!(c & 1)) return;
        while (count_.load() == c) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
private:
    std::atomic<uint32_t> count_{0};
};

}  // namespace t4
