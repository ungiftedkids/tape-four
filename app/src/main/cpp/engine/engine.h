#pragma once
#include <memory>
#include <thread>
#include "input_link.h"
#include "mixer.h"

namespace t4 {

enum class Transport : int { Stop = 0, Play = 1, Rewind = 2, Forward = 3 };

class Engine {
public:
    Engine();
    ~Engine();

    // ---- audio callbacks ----
    void input(const float* in, int channels, int n, int64_t nowNs) { inGate_.enter(); link.push(in, channels, n, nowNs); inGate_.leave(); }
    void output(float* out, int channels, int n, int64_t nowNs);

    // ---- control (one thread at a time, never the audio thread) ----
    bool openTape(const std::string& dir);
    void inputStarting(double rate);                  // before the input stream starts
    void inputStopped();
    void outputStopped();                             // after the output stream is closed: finishes a running take
    void play()   { send({Cmd::Play, 0}); }
    void stop()   { send({Cmd::Stop, 0}); }
    void record() { send({Cmd::Record, 0}); }         // from stop: play + record. While playing: punch in / out
    void wind(int dir) { send({dir < 0 ? Cmd::Rewind : Cmd::Forward, 0}); }
    void locate(int64_t pos);
    bool undo();
    bool erase(int track);

    // Mixes the whole tape into a 24-bit stereo WAV (track < 0) or one raw track. Runs on the caller's thread.
    bool exportWav(int fd, int track);

    std::shared_ptr<Tape> tape() const { return std::atomic_load(&tape_); }   // any thread but the audio one

    // ---- settings ----
    MixParams mix;
    std::atomic<int> armed{0};                        // the track REC writes to
    std::atomic<float> inputGain{1.f}, monitorGain{1.f}, volume{1.f};
    std::atomic<bool> monitorOn{true};
    std::atomic<bool> outputIsSource{false};          // output goes back into the synth: monitoring would howl
    std::atomic<float> latencyFrames{0};              // output + input stream latency, measured by the platform layer
    std::atomic<float> syncTrimFrames{0};             // manual correction

    // ---- state for the display ----
    std::atomic<int64_t> position{0};
    std::atomic<int> transport{0};
    std::atomic<bool> recording{false}, inputLive{false}, blocksLost{false}, exportCancel{false};
    std::atomic<int> recordingTrack{0};
    std::atomic<float> exportProgress{0};
    std::atomic<float> inPeak[2] = {}, outPeak[2] = {}, trackPeak[kTracks] = {};

    InputLink link;

private:
    struct Cmd { enum Type { None, Play, Stop, Record, Rewind, Forward, Locate } type = None; int64_t arg = 0; };
    struct Packet { enum Type : int32_t { Begin, Data, End } type; int32_t track, n; int64_t pos; float d[kBlock * 2]; };
    static constexpr uint32_t kCmds = 64, kPackets = 8192;       // 8192 blocks: about 20 s of patience with slow storage

    void send(Cmd c);
    void block(float* out, int n);
    void apply(const Cmd& c);
    void punchIn();
    void punchOut();
    void capture(const float* in, int n);
    void emit(Packet::Type type, int64_t pos, const float* d, int n);
    void diskLoop();
    void drain();                                                 // tape lock held

    std::shared_ptr<Tape> tape_;                                  // owner, control side
    std::atomic<Tape*> live_{nullptr};                            // what the callback uses
    CallbackGate gate_, inGate_;
    Mixer mixer_{mix};

    Cmd cmds_[kCmds];
    std::atomic<uint32_t> cmdW_{0}, cmdR_{0};
    std::vector<Packet> packets_;
    std::atomic<uint32_t> pktW_{0}, pktR_{0};

    // audio thread
    Transport state_ = Transport::Stop;
    int64_t pos_ = 0;
    bool fadeIn_ = false;
    double windSpeed_ = 0;
    float gainNow_ = 1.f, volNow_ = 0.f;
    bool rec_ = false, tail_ = false;                             // recording / waiting for the last late samples
    int recTrack_ = 0;
    int64_t recStart_ = 0, recEnd_ = 0, recPos_ = 0, recShift_ = 0;

    std::thread disk_;
    std::atomic<bool> quit_{false};
    std::mutex tapeSwap_;
};

}  // namespace t4
