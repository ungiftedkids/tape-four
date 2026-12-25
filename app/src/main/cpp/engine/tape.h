// One cassette: four stereo float tracks, each a sparse file on disk.
//
// The audio callback only reads, from memory-mapped pages that the disk thread keeps warm around the playhead.
// Only the disk thread (or a UI operation holding the same lock) writes, with pwrite, so a full disk is an error code
// and not a crash, and whatever was recorded survives the app being killed.
#pragma once
#include <mutex>
#include <string>
#include <vector>
#include "common.h"

namespace t4 {

class Tape {
public:
    ~Tape();
    bool open(const std::string& dir);

    // Audio thread. Copies n frames (silence past the recorded end).
    void read(int track, int64_t pos, int n, float* out) const {
        const int64_t end = ends_[track].load(std::memory_order_acquire);
        const int have = pos < 0 ? 0 : int(std::clamp<int64_t>(end - pos, 0, n));
        if (have > 0) std::memcpy(out, map_[track] + pos * 2, size_t(have) * kFrameBytes);
        if (have < n) std::memset(out + have * 2, 0, size_t(n - have) * kFrameBytes);
    }
    int64_t end(int track) const { return ends_[track].load(std::memory_order_acquire); }
    int64_t longest() const { int64_t m = 0; for (int t = 0; t < kTracks; t++) m = std::max(m, end(t)); return m; }
    float peak(int track, int bin) const { return peaks_[track][size_t(bin)].load(std::memory_order_relaxed); }

    // Pull the pages around pos into memory so that the audio thread never waits for storage.
    void warm(int64_t pos) const;

    // Recording, disk thread. Every take keeps what it overwrites, so it can be undone.
    void beginTake(int track, int64_t start);
    bool append(int64_t pos, const float* data, int n);
    void endTake();
    bool taking() const { return taking_; }

    bool canUndo() const { return undoValid_.load(); }
    bool swapUndo();                    // undo; called again it is redo
    int undoTrack() const { return undo_.track; }
    bool erase(int track);
    void saveMeta();

    std::mutex lock;                    // disk thread and UI operations; never taken by the audio thread
    std::atomic<bool> diskError{false};
    std::atomic<uint32_t> version{0};   // changes when the overview changes

private:
    static constexpr int kFade = 240;   // 5 ms crossfade at punch in and punch out
    bool put(int track, int64_t pos, const float* data, int n);
    bool flushTake(const float* data, int n);
    void rebuildPeaks(int track, int64_t from, int64_t to);

    struct Undo { int track = 0; int64_t start = 0, len = 0, otherEnd = 0; };
    std::string dir_;
    int fd_[kTracks] = {-1, -1, -1, -1}, undoFd_ = -1;
    float* map_[kTracks] = {};
    std::atomic<int64_t> ends_[kTracks] = {};
    std::vector<std::atomic<float>> peaks_[kTracks];
    std::atomic<bool> undoValid_{false};
    Undo undo_;
    bool taking_ = false;
    int64_t takePos_ = 0;               // where the next held-back frame goes
    std::vector<float> hold_, old_;
};

}  // namespace t4
