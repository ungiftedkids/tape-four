#include "tape.h"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef FALLOC_FL_KEEP_SIZE
#include <linux/falloc.h>
#endif

namespace t4 {
namespace {
constexpr size_t kMapBytes = size_t(kTapeFrames) * kFrameBytes;

bool writeAll(int fd, const void* p, size_t n, int64_t off) {
    auto* b = static_cast<const char*>(p);
    while (n) {
        const ssize_t r = pwrite64(fd, b, n, off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        b += r; off += r; n -= size_t(r);
    }
    return true;
}
bool readAll(int fd, void* p, size_t n, int64_t off) {   // past the end reads as zeros
    auto* b = static_cast<char*>(p);
    while (n) {
        const ssize_t r = pread64(fd, b, n, off);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return false;
        if (r == 0) { std::memset(b, 0, n); return true; }
        b += r; off += r; n -= size_t(r);
    }
    return true;
}
}  // namespace

Tape::~Tape() {
    for (int t = 0; t < kTracks; t++) {
        if (map_[t]) munmap(map_[t], kMapBytes);
        if (fd_[t] >= 0) close(fd_[t]);
    }
    if (undoFd_ >= 0) close(undoFd_);
}

bool Tape::open(const std::string& dir) {
    dir_ = dir;
    mkdir(dir.c_str(), 0700);
    long long e[kTracks] = {};
    if (FILE* f = std::fopen((dir + "/ends.txt").c_str(), "r")) {
        if (std::fscanf(f, "%lld %lld %lld %lld", &e[0], &e[1], &e[2], &e[3]) != kTracks) for (auto& v : e) v = 0;
        std::fclose(f);
    }
    for (int t = 0; t < kTracks; t++) {
        const std::string path = dir + "/track" + std::to_string(t + 1) + ".f32";
        fd_[t] = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd_[t] < 0) return false;
        struct stat st {};
        fstat(fd_[t], &st);
        if (size_t(st.st_size) < kMapBytes && ftruncate64(fd_[t], off64_t(kMapBytes)) != 0) return false;   // sparse: costs no space
        void* m = mmap64(nullptr, kMapBytes, PROT_READ, MAP_SHARED, fd_[t], 0);
        if (m == MAP_FAILED) return false;
        map_[t] = static_cast<float*>(m);
        ends_[t] = std::clamp<int64_t>(e[t], 0, kTapeFrames);
        peaks_[t] = std::vector<std::atomic<float>>(size_t(kPeakBins));
    }
    bool havePeaks = false;
    if (FILE* f = std::fopen((dir + "/peaks.bin").c_str(), "rb")) {      // saves reading the whole tape just to draw it
        std::vector<float> p(size_t(kPeakBins) * kTracks);
        havePeaks = std::fread(p.data(), sizeof(float), p.size(), f) == p.size();
        std::fclose(f);
        if (havePeaks) for (size_t i = 0; i < p.size(); i++) peaks_[i / kPeakBins][i % kPeakBins] = p[i];
    }
    if (!havePeaks) for (int t = 0; t < kTracks; t++) rebuildPeaks(t, 0, ends_[t]);
    undoFd_ = ::open((dir + "/undo.f32").c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    return undoFd_ >= 0;
}

void Tape::warm(int64_t pos) const {
    static const int64_t page = sysconf(_SC_PAGESIZE);
    float sink = 0;
    for (int t = 0; t < kTracks; t++) {
        const int64_t from = std::max<int64_t>(pos - kRate / 2, 0), to = std::min(pos + 6 * kRate, end(t));
        if (from >= to) continue;
        auto* base = reinterpret_cast<const volatile char*>(map_[t]);
        const int64_t a = from * kFrameBytes / page * page, b = to * kFrameBytes;
        madvise(const_cast<char*>(reinterpret_cast<const char*>(map_[t])) + a, size_t(b - a), MADV_WILLNEED);
        for (int64_t o = a; o < b; o += page) sink += base[o];
    }
    volatile float keep = sink; (void)keep;
}

void Tape::rebuildPeaks(int track, int64_t from, int64_t to) {
    const int b0 = int(from / kPeakFrames), b1 = int(std::min<int64_t>((to + kPeakFrames - 1) / kPeakFrames, kPeakBins));
    const int64_t e = end(track);
    for (int b = b0; b < b1; b++) {
        float m = 0;
        const int64_t a = int64_t(b) * kPeakFrames, z = std::min(a + kPeakFrames, e);
        for (int64_t i = a * 2; i < z * 2; i += 3) m = std::max(m, std::fabs(map_[track][i]));   // every third value is plenty for a drawing
        peaks_[track][size_t(b)].store(m, std::memory_order_relaxed);
    }
    version.fetch_add(1);
}

bool Tape::put(int track, int64_t pos, const float* data, int n) {
    if (const int64_t e = end(track); pos > e)                      // blank tape between the old end and this take
        fallocate64(fd_[track], FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, e * kFrameBytes, (pos - e) * kFrameBytes);
    if (!writeAll(fd_[track], data, size_t(n) * kFrameBytes, pos * kFrameBytes)) { diskError = true; return false; }
    if (pos + n > end(track)) ends_[track].store(pos + n, std::memory_order_release);
    return true;
}

void Tape::beginTake(int track, int64_t start) {
    if (taking_) endTake();
    undoValid_ = false;
    if (ftruncate64(undoFd_, 0) != 0) { /* old undo data is simply overwritten */ }
    undo_ = {track, start, 0, end(track)};
    takePos_ = start;
    hold_.clear();
    taking_ = true;
}

bool Tape::flushTake(const float* data, int n) {
    if (n <= 0) return true;
    old_.resize(size_t(n) * 2);
    read(undo_.track, takePos_, n, old_.data());
    if (!writeAll(undoFd_, old_.data(), size_t(n) * kFrameBytes, (takePos_ - undo_.start) * kFrameBytes)) { diskError = true; return false; }
    std::vector<float> mix(data, data + size_t(n) * 2);
    for (int i = 0; i < n; i++) {                                   // punch in: old fades out while new fades in
        const int64_t k = takePos_ + i - undo_.start;
        if (k >= kFade) break;
        const float g = (float(k) + 0.5f) / kFade;
        for (int c = 0; c < 2; c++) mix[i * 2 + c] = mix[i * 2 + c] * g + old_[i * 2 + c] * (1 - g);
    }
    if (!put(undo_.track, takePos_, mix.data(), n)) return false;
    rebuildPeaks(undo_.track, takePos_, takePos_ + n);
    takePos_ += n;
    undo_.len = takePos_ - undo_.start;
    return true;
}

bool Tape::append(int64_t pos, const float* data, int n) {
    if (!taking_) return false;
    const int64_t expect = takePos_ + int64_t(hold_.size() / 2);
    if (pos > expect) hold_.resize(hold_.size() + size_t(pos - expect) * 2, 0.f);   // lost blocks: keep the timing right
    hold_.insert(hold_.end(), data, data + size_t(n) * 2);
    const int have = int(hold_.size() / 2);
    if (have < kFade + 2048) return true;                           // write in larger pieces, and keep the last 5 ms for the fade
    const int out = have - kFade;
    if (!flushTake(hold_.data(), out)) return false;
    hold_.erase(hold_.begin(), hold_.begin() + out * 2);
    return true;
}

void Tape::endTake() {
    if (!taking_) return;
    const int n = int(hold_.size() / 2);
    if (n > 0) {
        old_.resize(size_t(n) * 2);
        read(undo_.track, takePos_, n, old_.data());
        std::vector<float> under = old_;
        const int f = std::min(n, kFade);
        for (int i = 0; i < f; i++) {                               // punch out
            const int k = n - f + i;
            const float g = 1.f - (float(i) + 0.5f) / float(f);
            for (int c = 0; c < 2; c++) hold_[k * 2 + c] = hold_[k * 2 + c] * g + under[k * 2 + c] * (1 - g);
        }
        flushTake(hold_.data(), n);
        hold_.clear();
    }
    taking_ = false;
    undoValid_ = undo_.len > 0;
    saveMeta();
}

bool Tape::swapUndo() {
    if (!undoValid_ || taking_) return false;
    constexpr int kChunk = 32768;
    std::vector<float> a(kChunk * 2), b(kChunk * 2);
    const int t = undo_.track;
    const int64_t curEnd = end(t);
    for (int64_t o = 0; o < undo_.len; o += kChunk) {
        const int n = int(std::min<int64_t>(kChunk, undo_.len - o));
        const size_t bytes = size_t(n) * kFrameBytes;
        const int64_t at = (undo_.start + o) * kFrameBytes;
        if (!readAll(fd_[t], a.data(), bytes, at) || !readAll(undoFd_, b.data(), bytes, o * kFrameBytes) ||
            !writeAll(fd_[t], b.data(), bytes, at) || !writeAll(undoFd_, a.data(), bytes, o * kFrameBytes)) { diskError = true; return false; }
    }
    ends_[t].store(undo_.otherEnd, std::memory_order_release);
    undo_.otherEnd = curEnd;
    rebuildPeaks(t, undo_.start, undo_.start + undo_.len);
    saveMeta();
    return true;
}

bool Tape::erase(int track) {
    if (taking_) return false;
    const int64_t e = end(track);
    ends_[track].store(0, std::memory_order_release);
    if (undo_.track == track) undoValid_ = false;
    if (e > 0 && fallocate64(fd_[track], FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, e * kFrameBytes) != 0) {
        std::vector<float> z(65536, 0.f);
        for (int64_t o = 0; o < e; o += 32768)
            if (!writeAll(fd_[track], z.data(), size_t(std::min<int64_t>(32768, e - o)) * kFrameBytes, o * kFrameBytes)) { diskError = true; return false; }
    }
    rebuildPeaks(track, 0, e);
    saveMeta();
    return true;
}

void Tape::saveMeta() {
    if (FILE* p = std::fopen((dir_ + "/peaks.bin").c_str(), "wb")) {
        for (auto& tr : peaks_) for (auto& v : tr) { const float x = v; std::fwrite(&x, sizeof x, 1, p); }
        std::fclose(p);
    }
    const std::string tmp = dir_ + "/ends.tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) { diskError = true; return; }
    std::fprintf(f, "%lld %lld %lld %lld\n", (long long)end(0), (long long)end(1), (long long)end(2), (long long)end(3));
    const bool ok = std::fflush(f) == 0 && fsync(fileno(f)) == 0;
    std::fclose(f);
    if (!ok || std::rename(tmp.c_str(), (dir_ + "/ends.txt").c_str()) != 0) diskError = true;
}

}  // namespace t4
