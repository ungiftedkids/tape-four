#include "engine.h"
#include <cerrno>
#include <unistd.h>

namespace t4 {

Engine::Engine() : packets_(kPackets) { disk_ = std::thread([this] { diskLoop(); }); }

Engine::~Engine() {
    quit_ = true;
    disk_.join();
    live_ = nullptr;
    gate_.waitQuiescent();
}

// ---------------------------------------------------------------- control side

void Engine::send(Cmd c) {
    const uint32_t w = cmdW_.load(std::memory_order_relaxed);
    if (w - cmdR_.load(std::memory_order_acquire) >= kCmds) return;
    cmds_[w % kCmds] = c;
    cmdW_.store(w + 1, std::memory_order_release);
}

void Engine::locate(int64_t pos) {
    pos = std::clamp<int64_t>(pos, 0, kTapeFrames);
    if (auto t = tape()) t->warm(pos);                                  // so the jump itself never waits for storage
    send({Cmd::Locate, pos});
}

bool Engine::openTape(const std::string& dir) {
    auto t = std::make_shared<Tape>();
    if (!t->open(dir)) return false;
    live_ = nullptr;
    gate_.waitQuiescent();                                        // from here on the callback plays no tape and records nothing
    std::lock_guard<std::mutex> swap(tapeSwap_);
    if (tape_) { std::lock_guard<std::mutex> l(tape_->lock); drain(); tape_->endTake(); }
    // the callback is not touching transport state: without a tape it only monitors
    state_ = Transport::Stop; pos_ = 0; rec_ = tail_ = false;
    position = 0; transport = 0; recording = false;
    std::atomic_store(&tape_, t);
    tape_->warm(0);
    live_ = t.get();
    return true;
}

void Engine::inputStarting(double rate) {
    link.setActive(false);
    gate_.waitQuiescent();
    inGate_.waitQuiescent();
    link.configure(rate);
    link.setActive(true);
}

void Engine::inputStopped() { link.setActive(false); }

void Engine::outputStopped() {
    if (rec_ || tail_) { emit(Packet::End, 0, nullptr, 0); rec_ = tail_ = false; }
    state_ = Transport::Stop;
    recording = false; transport = 0;
}

bool Engine::undo() {
    if (recording || transport.load() == int(Transport::Play)) return false;
    std::lock_guard<std::mutex> swap(tapeSwap_);
    if (!tape_) return false;
    std::lock_guard<std::mutex> l(tape_->lock);
    drain();
    return tape_->swapUndo();
}

bool Engine::erase(int track) {
    if (recording || transport.load() == int(Transport::Play)) return false;
    std::lock_guard<std::mutex> swap(tapeSwap_);
    if (!tape_) return false;
    std::lock_guard<std::mutex> l(tape_->lock);
    drain();
    return tape_->erase(track);
}

bool Engine::exportWav(int fd, int track) {
    auto t = tape();
    exportProgress = 0; exportCancel = false;
    if (!t) return false;
    const int64_t end = track < 0 ? t->longest() : t->end(track);
    if (end <= 0) return false;
    const int64_t total = end + (track < 0 ? kRate / 4 : 0);
    auto put = [fd](const void* p, size_t n) {
        auto* b = static_cast<const char*>(p);
        while (n) { const ssize_t r = ::write(fd, b, n); if (r < 0 && errno == EINTR) continue; if (r <= 0) return false; b += r; n -= size_t(r); }
        return true;
    };
    uint8_t h[44];
    auto u32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; i++) h[o + i] = uint8_t(v >> (8 * i)); };
    auto u16 = [&](int o, uint32_t v) { h[o] = uint8_t(v); h[o + 1] = uint8_t(v >> 8); };
    const uint32_t bytes = uint32_t(total * 6);
    std::memcpy(h, "RIFF", 4); u32(4, bytes + 36); std::memcpy(h + 8, "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 2);
    u32(24, kRate); u32(28, kRate * 6); u16(32, 6); u16(34, 24); std::memcpy(h + 36, "data", 4); u32(40, bytes);
    if (!put(h, sizeof h)) return false;

    Mixer m(mix);
    { float warmup[kBlock * 2]; for (int i = 0; i < 400; i++) m.run(nullptr, 0, kBlock, 1, 1, -1, nullptr, 0, warmup, nullptr); }   // let the smoothers settle
    std::vector<uint8_t> pcm;
    pcm.reserve(1 << 16);
    uint32_t seed = 1;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(int32_t(seed)) * 2.3283e-10f; };
    float buf[kBlock * 2];
    for (int64_t p = 0; p < total; p += kBlock) {
        const int n = int(std::min<int64_t>(kBlock, total - p));
        if (track < 0) m.run(t.get(), p, n, 1, 1, -1, nullptr, 0, buf, nullptr);
        else t->read(track, p, n, buf);
        for (int i = 0; i < n * 2; i++) {
            const float x = track < 0 ? softLimit(buf[i]) : std::clamp(buf[i], -1.f, 1.f);
            const int32_t v = std::clamp(int32_t(std::lrintf(x * 8388607.f + rnd() + rnd())), -8388608, 8388607);
            pcm.push_back(uint8_t(v)); pcm.push_back(uint8_t(v >> 8)); pcm.push_back(uint8_t(v >> 16));
        }
        if (pcm.size() > 60000 || p + n >= total) {
            if (!put(pcm.data(), pcm.size()) || exportCancel) return false;
            pcm.clear();
            exportProgress = float(double(p + n) / double(total));
        }
    }
    return true;
}

// ---------------------------------------------------------------- disk thread

void Engine::drain() {
    uint32_t r = pktR_.load(std::memory_order_relaxed);
    while (r != pktW_.load(std::memory_order_acquire)) {
        const Packet& k = packets_[r % kPackets];
        if (k.type == Packet::Begin) tape_->beginTake(k.track, k.pos);
        else if (k.type == Packet::Data) tape_->append(k.pos, k.d, k.n);
        else tape_->endTake();
        pktR_.store(++r, std::memory_order_release);
    }
}

void Engine::diskLoop() {
    int tick = 0;
    while (!quit_) {
        {
            std::lock_guard<std::mutex> swap(tapeSwap_);
            if (tape_) {
                std::lock_guard<std::mutex> l(tape_->lock);
                drain();
                if (tick % 3 == 0 && transport.load() != 0) tape_->warm(position);
                if (tick % 200 == 199 && tape_->taking()) tape_->saveMeta();    // a crash costs at most two seconds
            }
        }
        tick++;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::lock_guard<std::mutex> swap(tapeSwap_);
    if (tape_) { std::lock_guard<std::mutex> l(tape_->lock); drain(); tape_->endTake(); }
}

// ---------------------------------------------------------------- audio thread

void Engine::emit(Packet::Type type, int64_t pos, const float* d, int n) {
    const uint32_t w = pktW_.load(std::memory_order_relaxed);
    const uint32_t used = w - pktR_.load(std::memory_order_acquire);
    if (used >= kPackets - (type == Packet::Data ? 8 : 0)) { blocksLost = true; return; }   // Begin and End always find room
    Packet& k = packets_[w % kPackets];
    k.type = type; k.track = recTrack_; k.pos = pos; k.n = n;
    if (d) std::memcpy(k.d, d, size_t(n) * kFrameBytes);
    pktW_.store(w + 1, std::memory_order_release);
}

void Engine::punchIn() {
    if (tail_) { emit(Packet::End, 0, nullptr, 0); tail_ = false; }
    rec_ = true;
    recTrack_ = std::clamp(armed.load(), 0, kTracks - 1);
    recStart_ = recPos_ = pos_;
    // What arrives now was played against tape that left the engine this long ago.
    recShift_ = std::max<int64_t>(0, std::llround(latencyFrames + link.delay + syncTrimFrames));
    emit(Packet::Begin, pos_, nullptr, 0);
    recordingTrack = recTrack_;
    recording = true;
}

void Engine::punchOut() {
    if (!rec_) return;
    rec_ = false; tail_ = true; recEnd_ = pos_;
    recording = false;
}

void Engine::capture(const float* in, int n) {
    if (!rec_ && !tail_) return;
    const int64_t at = recPos_ - recShift_;                       // where this block belongs on the tape
    const int64_t hi = tail_ ? recEnd_ : kTapeFrames;
    const int64_t a = std::max(at, recStart_), b = std::min(at + n, hi);
    if (b > a) emit(Packet::Data, a, in + (a - at) * 2, int(b - a));
    recPos_ += n;
    if (tail_ && at + n >= hi) { emit(Packet::End, 0, nullptr, 0); tail_ = false; }
}

void Engine::apply(const Cmd& c) {
    switch (c.type) {
        case Cmd::Play:    if (state_ != Transport::Play) { state_ = Transport::Play; fadeIn_ = true; } break;
        case Cmd::Stop:    punchOut(); state_ = Transport::Stop; break;
        case Cmd::Record:
            if (rec_) { punchOut(); break; }
            if (!inputLive || pos_ >= kTapeFrames) break;
            if (state_ != Transport::Play) { state_ = Transport::Play; fadeIn_ = true; }
            punchIn();
            break;
        case Cmd::Rewind:
        case Cmd::Forward: punchOut(); state_ = c.type == Cmd::Rewind ? Transport::Rewind : Transport::Forward; windSpeed_ = 3; break;
        case Cmd::Locate:  punchOut(); pos_ = c.arg; fadeIn_ = true; if (state_ != Transport::Play) state_ = Transport::Stop; break;
        case Cmd::None: break;
    }
}

void Engine::block(float* out, int n) {
    // live input
    float in[kBlock * 2];
    const bool alive = link.pull(in, n);
    inputLive.store(alive, std::memory_order_relaxed);
    const float g1 = inputGain, g0 = gainNow_;
    gainNow_ += (g1 - gainNow_) * 0.2f;
    float pl = 0, pr = 0;
    for (int i = 0; i < n; i++) {
        const float g = g0 + (gainNow_ - g0) * float(i + 1) / float(n);
        pl = std::max(pl, std::fabs(in[i * 2] *= g)); pr = std::max(pr, std::fabs(in[i * 2 + 1] *= g));
    }
    atomicMax(inPeak[0], pl); atomicMax(inPeak[1], pr);

    // transport
    Tape* tape = live_.load(std::memory_order_acquire);
    Cmd cmd;
    const uint32_t r = cmdR_.load(std::memory_order_relaxed);
    if (r != cmdW_.load(std::memory_order_acquire)) { cmd = cmds_[r % kCmds]; cmdR_.store(r + 1, std::memory_order_release); }
    if (!tape) cmd = {};
    const bool leaves = cmd.type == Cmd::Stop || cmd.type == Cmd::Rewind || cmd.type == Cmd::Forward || cmd.type == Cmd::Locate;
    if (!leaves) apply(cmd);                                      // the others first play one block of fade-out
    const bool playing = tape && state_ == Transport::Play;
    const float r0 = playing && fadeIn_ ? 0.f : 1.f, r1 = leaves ? 0.f : 1.f;
    if (playing) fadeIn_ = false;

    const bool monitor = monitorOn && !outputIsSource;
    float tp[kTracks] = {};
    mixer_.run(playing ? tape : nullptr, playing ? pos_ : 0, n, r0, r1, playing && rec_ ? recTrack_ : -1, in, monitor ? monitorGain.load() : 0.f, out, tp);
    for (int t = 0; t < kTracks; t++) atomicMax(trackPeak[t], tp[t]);

    if (tape) capture(in, n);
    if (tape && rec_ && !alive && !link.active()) punchOut();             // cable pulled: keep what is there
    if (playing) {
        pos_ += n;
        const int64_t last = tape->longest();
        if (pos_ >= kTapeFrames) { pos_ = kTapeFrames; punchOut(); state_ = Transport::Stop; }
        else if (!rec_ && last > 0 && pos_ - n < last + 2 * kRate && pos_ >= last + 2 * kRate) state_ = Transport::Stop;   // nothing left to play
    } else if (tape && (state_ == Transport::Rewind || state_ == Transport::Forward)) {
        const bool back = state_ == Transport::Rewind;
        windSpeed_ = std::min(windSpeed_ + 26.0 * n / kRate, 45.0);
        const int64_t limit = back ? 0 : std::max(tape->longest(), pos_);
        pos_ += int64_t(back ? -windSpeed_ * n : windSpeed_ * n);
        if (back ? pos_ <= limit : pos_ >= limit) { pos_ = limit; state_ = Transport::Stop; }
    }
    if (leaves) apply(cmd);

    // output
    const float v1 = volume, v0 = volNow_;
    volNow_ += (v1 - volNow_) * 0.2f;
    float ol = 0, or_ = 0;
    for (int i = 0; i < n; i++) {
        const float v = v0 + (volNow_ - v0) * float(i + 1) / float(n);
        out[i * 2] = softLimit(out[i * 2] * v); out[i * 2 + 1] = softLimit(out[i * 2 + 1] * v);
        ol = std::max(ol, std::fabs(out[i * 2])); or_ = std::max(or_, std::fabs(out[i * 2 + 1]));
    }
    atomicMax(outPeak[0], ol); atomicMax(outPeak[1], or_);
    if (tape) { position.store(pos_, std::memory_order_relaxed); transport.store(int(state_), std::memory_order_relaxed); }
}

void Engine::output(float* out, int channels, int n, int64_t nowNs) {
    gate_.enter();
    link.beginPull(n, nowNs);
    float buf[kBlock * 2];
    for (int done = 0; done < n;) {
        const int k = std::min(kBlock, n - done);
        if (channels == 2) block(out + done * 2, k);
        else {
            block(buf, k);
            for (int i = 0; i < k; i++)
                for (int c = 0; c < channels; c++) out[(done + i) * channels + c] = channels == 1 ? 0.5f * (buf[i * 2] + buf[i * 2 + 1]) : c < 2 ? buf[i * 2 + c] : 0.f;
        }
        done += k;
    }
    gate_.leave();
}

}  // namespace t4
