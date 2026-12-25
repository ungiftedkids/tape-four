// Just enough of Oboe to run jni.cpp on a PC: an output stream is a thread that asks for sound in real time.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>
namespace oboe {
enum class Direction { Output, Input }; enum class SharingMode { Exclusive, Shared }; enum class PerformanceMode { None, LowLatency };
enum class AudioFormat { Float }; enum class Usage { Media }; enum class ContentType { Music }; enum class InputPreset { Unprocessed, VoiceRecognition };
enum class SampleRateConversionQuality { None, Medium }; enum class DataCallbackResult { Continue, Stop }; enum class Result { OK, Error };
constexpr int kUnspecified = 0;
inline const char* convertToText(Result) { return "result"; }
template <class T> struct ResultWithValue { T v; explicit operator bool() const { return true; } T value() const { return v; } };
class AudioStream;
struct AudioStreamDataCallback { virtual ~AudioStreamDataCallback() = default; virtual DataCallbackResult onAudioReady(AudioStream*, void*, int32_t) = 0; };
struct AudioStreamErrorCallback { virtual ~AudioStreamErrorCallback() = default; virtual void onErrorAfterClose(AudioStream*, Result) {} };
class AudioStream {
public:
    AudioStreamDataCallback* cb = nullptr; int rate = 48000, ch = 2, dev = 0, buf = 384; std::thread th; std::atomic<bool> on{false};
    ~AudioStream() { close(); }
    Result requestStart() { on = true; th = std::thread([this] { std::vector<float> d(192 * 2); auto t = std::chrono::steady_clock::now(); while (on) { cb->onAudioReady(this, d.data(), 192); t += std::chrono::milliseconds(4); std::this_thread::sleep_until(t); } }); return Result::OK; }
    Result stop() { on = false; if (th.joinable()) th.join(); return Result::OK; } Result close() { return stop(); }
    int getChannelCount() { return ch; } int getSampleRate() { return rate; } int getDeviceId() { return dev; } int getFramesPerBurst() { return 192; }
    int getBufferSizeInFrames() { return buf; } int getBufferCapacityInFrames() { return 1920; } int setBufferSizeInFrames(int n) { return buf = n; }
    PerformanceMode getPerformanceMode() { return PerformanceMode::LowLatency; } SharingMode getSharingMode() { return SharingMode::Shared; }
    ResultWithValue<int> getXRunCount() { return {0}; } ResultWithValue<double> calculateLatencyMillis() { return {12.0}; }
};
class AudioStreamBuilder {
    AudioStreamDataCallback* cb = nullptr; int dev = 0;
public:
#define S(n, T) AudioStreamBuilder* n(T) { return this; }
    S(setDirection, Direction) S(setSharingMode, SharingMode) S(setPerformanceMode, PerformanceMode) S(setFormat, AudioFormat) S(setFormatConversionAllowed, bool) S(setChannelCount, int) S(setChannelConversionAllowed, bool)
    S(setSampleRate, int) S(setSampleRateConversionQuality, SampleRateConversionQuality) S(setUsage, Usage) S(setContentType, ContentType) S(setInputPreset, InputPreset) S(setErrorCallback, AudioStreamErrorCallback*)
#undef S
    AudioStreamBuilder* setDeviceId(int d) { dev = d; return this; } AudioStreamBuilder* setDataCallback(AudioStreamDataCallback* c) { cb = c; return this; }
    Result openStream(std::shared_ptr<AudioStream>& s) { s = std::make_shared<AudioStream>(); s->cb = cb; s->dev = dev; return Result::OK; }
};
}  // namespace oboe
