// Android side of the engine: Oboe streams and the JNI surface used by Native.kt.
#include <android/log.h>
#include <jni.h>
#include <oboe/Oboe.h>
#include <time.h>
#include "engine/engine.h"
#if defined(__x86_64__)
#include <immintrin.h>
#endif

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "TapeFour", __VA_ARGS__)

using namespace t4;

namespace {

int64_t nowNs() { timespec t{}; clock_gettime(CLOCK_MONOTONIC, &t); return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec; }

// Fading reverb and filter tails end in denormals, which some cores process a hundred times slower.
void flushDenormals() {
#if defined(__aarch64__)
    uint64_t v; asm volatile("mrs %0, fpcr" : "=r"(v)); asm volatile("msr fpcr, %0" : : "r"(v | (1u << 24)));
#elif defined(__x86_64__)
    _mm_setcsr(_mm_getcsr() | 0x8040);
#endif
}

struct Port : oboe::AudioStreamDataCallback, oboe::AudioStreamErrorCallback {
    Engine& engine; const bool isInput;
    std::shared_ptr<oboe::AudioStream> stream;
    std::atomic<bool> dead{false}, open{false};
    int xruns = 0;
    Port(Engine& e, bool in) : engine(e), isInput(in) {}

    oboe::DataCallbackResult onAudioReady(oboe::AudioStream* s, void* data, int32_t n) override {
        flushDenormals();
        if (isInput) engine.input(static_cast<float*>(data), s->getChannelCount(), n, nowNs());
        else engine.output(static_cast<float*>(data), s->getChannelCount(), n, nowNs());
        return oboe::DataCallbackResult::Continue;
    }
    void onErrorAfterClose(oboe::AudioStream*, oboe::Result r) override {
        LOGI("%s stream lost: %s", isInput ? "input" : "output", oboe::convertToText(r));
        dead = true;                                              // the control thread reopens it
    }
    void close() {
        open = false;
        if (stream) { stream->stop(); stream->close(); stream.reset(); }
        dead = false; xruns = 0;
    }
};

#ifdef T4_DEMO_SYNTH
// Debug builds: plucked notes from a thread with its own idea of time, in place of a synth.
struct DemoSynth {
    std::thread th; std::atomic<bool> on{false};
    void start(Engine& e) {
        on = true;
        th = std::thread([this, &e] {
            std::vector<float> tune(66150 * 2), d(882 * 2);
            const double notes[] = {220, 261.63, 329.63, 392, 329.63, 261.63};
            for (int k = 0; k < 66150; k++) {
                const double s = double(k % 11025) / 44100, f = notes[k / 11025], env = std::exp(-6 * s) * std::min(1.0, s * 400);
                tune[k * 2] = tune[k * 2 + 1] = float(0.4 * env * std::sin(2 * M_PI * f * s + 1.5 * env * std::sin(4 * M_PI * f * s)));
            }
            auto t = std::chrono::steady_clock::now(); int k = 0;
            while (on) {
                std::copy_n(&tune[k * 2], d.size(), d.begin()); k = (k + 882) % 66150;
                e.input(d.data(), 2, 882, nowNs());
                t += std::chrono::milliseconds(20); std::this_thread::sleep_until(t);
            }
        });
    }
    void stop() { on = false; if (th.joinable()) th.join(); }
};
#endif

struct App {
#ifdef T4_DEMO_SYNTH
    DemoSynth demo;
#endif
    Engine engine;
    Port in{engine, true}, out{engine, false};

    bool openOutput(int device) {
        closeOutput();
        struct Try { oboe::SharingMode share; oboe::PerformanceMode perf; };
        for (const Try& t : {Try{oboe::SharingMode::Exclusive, oboe::PerformanceMode::LowLatency}, Try{oboe::SharingMode::Shared, oboe::PerformanceMode::LowLatency},
                             Try{oboe::SharingMode::Shared, oboe::PerformanceMode::None}}) {
            oboe::AudioStreamBuilder b;
            b.setDirection(oboe::Direction::Output)->setSharingMode(t.share)->setPerformanceMode(t.perf)
                ->setFormat(oboe::AudioFormat::Float)->setFormatConversionAllowed(true)->setChannelCount(2)->setChannelConversionAllowed(true)
                ->setSampleRate(kRate)->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium)
                ->setUsage(oboe::Usage::Media)->setContentType(oboe::ContentType::Music)
                ->setDeviceId(device)->setDataCallback(&out)->setErrorCallback(&out);
            std::shared_ptr<oboe::AudioStream> s;
            oboe::Result r = b.openStream(s);
            if (r != oboe::Result::OK) { LOGI("output open: %s", oboe::convertToText(r)); continue; }
            s->setBufferSizeInFrames(s->getFramesPerBurst() * 2);
            out.dead = false; out.stream = s;
            r = s->requestStart();
            if (r != oboe::Result::OK) { LOGI("output start: %s", oboe::convertToText(r)); closeOutput(); continue; }
            LOGI("output: device %d (asked %d) rate %d burst %d perf %d share %d", s->getDeviceId(), device, s->getSampleRate(), s->getFramesPerBurst(),
                 int(s->getPerformanceMode()), int(s->getSharingMode()));
            out.open = true;
            return true;
        }
        return false;
    }
    void closeOutput() { out.close(); engine.outputStopped(); }

    bool openInput(int device, int rate) {
        closeInput();
#ifdef T4_DEMO_SYNTH
        if (device < 0) { engine.inputStarting(44100); demo.start(engine); return true; }
#endif
        struct Try { oboe::PerformanceMode perf; oboe::InputPreset preset; int rate; };
        for (const Try& t : {Try{oboe::PerformanceMode::LowLatency, oboe::InputPreset::Unprocessed, rate},
                             Try{oboe::PerformanceMode::LowLatency, oboe::InputPreset::VoiceRecognition, rate},
                             Try{oboe::PerformanceMode::LowLatency, oboe::InputPreset::VoiceRecognition, oboe::kUnspecified},
                             Try{oboe::PerformanceMode::None, oboe::InputPreset::VoiceRecognition, oboe::kUnspecified}}) {
            oboe::AudioStreamBuilder b;
            // No rate conversion here: the engine's own resampler is better and has to run anyway.
            b.setDirection(oboe::Direction::Input)->setSharingMode(oboe::SharingMode::Exclusive)->setPerformanceMode(t.perf)->setInputPreset(t.preset)
                ->setFormat(oboe::AudioFormat::Float)->setFormatConversionAllowed(true)->setChannelCount(2)->setChannelConversionAllowed(true)
                ->setSampleRate(t.rate)->setSampleRateConversionQuality(oboe::SampleRateConversionQuality::None)
                ->setDeviceId(device)->setDataCallback(&in)->setErrorCallback(&in);
            std::shared_ptr<oboe::AudioStream> s;
            oboe::Result r = b.openStream(s);
            if (r != oboe::Result::OK) { LOGI("input open: %s", oboe::convertToText(r)); continue; }
            const int got = s->getDeviceId();
            if (got > 0 && got != device) { LOGI("input went to device %d instead of %d", got, device); s->close(); continue; }   // never record the phone's microphone
            in.dead = false; in.stream = s;
            engine.inputStarting(s->getSampleRate());
            r = s->requestStart();
            if (r != oboe::Result::OK) { LOGI("input start: %s", oboe::convertToText(r)); closeInput(); continue; }
            LOGI("input: device %d rate %d ch %d burst %d perf %d", got, s->getSampleRate(), s->getChannelCount(), s->getFramesPerBurst(), int(s->getPerformanceMode()));
            return true;
        }
        return false;
    }
    void closeInput() {
        engine.inputStopped();
#ifdef T4_DEMO_SYNTH
        demo.stop();
#endif
        in.close();
    }

    // A few times per second: grow the output buffer when the phone could not keep up, and measure the round trip.
    void tick() {
        if (auto s = out.stream) {
            if (auto x = s->getXRunCount(); x && x.value() > out.xruns) {
                out.xruns = x.value();
                s->setBufferSizeInFrames(std::min(s->getBufferSizeInFrames() + s->getFramesPerBurst(), s->getBufferCapacityInFrames()));
            }
        }
        if (engine.recording) return;
        auto latency = [](const std::shared_ptr<oboe::AudioStream>& s, bool input) {
            if (!s) return 0.0;
            if (auto l = s->calculateLatencyMillis(); l && l.value() > 0 && l.value() < 600) return l.value();
            return 1000.0 * (input ? 2.0 * s->getFramesPerBurst() : double(s->getBufferSizeInFrames()) + s->getFramesPerBurst()) / s->getSampleRate() + 5;
        };
        const float now = float((latency(out.stream, false) + latency(in.stream, true)) * kRate / 1000), old = engine.latencyFrames;
        engine.latencyFrames = old == 0 || std::fabs(now - old) > 960 ? now : old + (now - old) * 0.2f;
    }
};

App* app = nullptr;
}  // namespace

#define FN(ret, name, ...) extern "C" JNIEXPORT ret JNICALL Java_hr_juso_tapefour_Native_##name(JNIEnv *env, jobject __VA_OPT__(,) __VA_ARGS__)
#define UNUSED (void)env

FN(void, init) { UNUSED; if (!app) app = new App(); }
FN(jboolean, openTape, jstring dir) {
    const char* d = env->GetStringUTFChars(dir, nullptr);
    const bool ok = app->engine.openTape(d);
    env->ReleaseStringUTFChars(dir, d);
    return ok;
}
FN(jboolean, openOutput, jint dev) { UNUSED; return app->openOutput(dev); }
FN(jboolean, openInput, jint dev, jint rate) { UNUSED; return app->openInput(dev, rate); }
FN(void, closeOutput) { UNUSED; app->closeOutput(); }
FN(void, closeInput) { UNUSED; app->closeInput(); }
FN(jint, outputDevice) { UNUSED; return app->out.stream ? app->out.stream->getDeviceId() : 0; }
FN(jint, lost) { UNUSED; return (app->in.dead ? 1 : 0) | (app->out.dead ? 2 : 0); }
FN(void, tick) { UNUSED; app->tick(); }

FN(void, play) { UNUSED; app->engine.play(); }
FN(void, stop) { UNUSED; app->engine.stop(); }
FN(void, record) { UNUSED; app->engine.record(); }
FN(void, wind, jint dir) { UNUSED; app->engine.wind(dir); }
FN(void, locate, jlong pos) { UNUSED; app->engine.locate(pos); }
FN(jboolean, undo) { UNUSED; return app->engine.undo(); }
FN(jboolean, erase, jint t) { UNUSED; return app->engine.erase(t); }
FN(jboolean, exportWav, jint fd, jint t) { UNUSED; return app->engine.exportWav(fd, t); }
FN(jfloat, exportProgress) { UNUSED; return app->engine.exportProgress; }
FN(void, exportCancel) { UNUSED; app->engine.exportCancel = true; }

FN(void, setTrack, jint t, jfloat fader, jfloat pan, jboolean mute) {
    UNUSED; if (t < 0 || t >= kTracks) return;
    app->engine.mix.fader[t] = fader; app->engine.mix.pan[t] = pan; app->engine.mix.mute[t] = mute;
}
FN(void, setTape, jfloat color, jfloat wobble) { UNUSED; app->engine.mix.color = color; app->engine.mix.wobble = wobble; }
FN(void, setLevels, jfloat inputDb, jfloat monitor, jboolean monitorOn, jfloat volume) {
    UNUSED; auto& e = app->engine;
    e.inputGain = dbToGain(inputDb); e.monitorGain = faderGain(monitor); e.monitorOn = monitorOn;
    e.volume = volume <= 0.001f ? 0.f : faderGain(volume) * 2.f;      // up to +12 dB: phone speakers need the help
}
FN(void, setArmed, jint t) { UNUSED; app->engine.armed = t; }
FN(void, setSyncTrim, jfloat ms) { UNUSED; app->engine.syncTrimFrames = ms * kRate / 1000; }
FN(void, setOutputIsSource, jboolean v) { UNUSED; app->engine.outputIsSource = v; }

// longs: position, end 1-4, overview version. floats: input L R, output L R, tracks 1-4 (peaks since the last call), latency ms.
// Returns flags: 0-1 transport, 2 recording, 3-4 recording track, 5 input live, 6 can undo, 7 disk error, 8 blocks lost.
FN(jint, poll, jlongArray jl, jfloatArray jf) {
    auto& e = app->engine;
    auto t = e.tape();
    jlong l[6] = {e.position};
    for (int i = 0; i < kTracks; i++) l[1 + i] = t ? t->end(i) : 0;
    l[5] = t ? jlong(t->version.load()) : 0;
    jfloat f[9] = {e.inPeak[0].exchange(0), e.inPeak[1].exchange(0), e.outPeak[0].exchange(0), e.outPeak[1].exchange(0)};
    for (int i = 0; i < kTracks; i++) f[4 + i] = e.trackPeak[i].exchange(0);
    f[8] = (e.latencyFrames + e.link.delay) * 1000 / kRate;
    env->SetLongArrayRegion(jl, 0, 6, l);
    env->SetFloatArrayRegion(jf, 0, 9, f);
    return e.transport | (e.recording ? 4 : 0) | (e.recordingTrack << 3) | (e.inputLive && e.link.active() && app->out.open ? 32 : 0) | (t && t->canUndo() ? 64 : 0) |
           (t && t->diskError.exchange(false) ? 128 : 0) | (e.blocksLost.exchange(false) ? 256 : 0);
}
FN(void, overview, jint track, jfloatArray jout) {
    auto t = app->engine.tape();
    if (!t || track < 0 || track >= kTracks) return;
    const int n = std::min<int>(env->GetArrayLength(jout), kPeakBins);
    std::vector<jfloat> v(size_t(n), 0.f);
    for (int i = 0; i < n; i++) v[size_t(i)] = t->peak(track, i);
    env->SetFloatArrayRegion(jout, 0, n, v.data());
}
