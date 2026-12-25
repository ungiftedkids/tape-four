#include "../app/src/main/cpp/engine/engine.h"
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <random>
#include <unistd.h>
#include <sys/stat.h>
using namespace t4;
static int fails = 0;
#define CHECK(c, ...) do { bool ok_ = (c); printf("%s  ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); if (!ok_) fails++; } while (0)
static void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(60)); }
static std::string fresh(const char* n) { std::string d = std::string("/tmp/t4_") + n; (void)!system(("rm -rf " + d).c_str()); return d; }

// Event-driven simulation of two devices with their own clocks.
struct Rig {
    Engine& e; double inRate, inPpm, outPpm; int inBurst, outBurst; double jitterMs;
    double tIn = 0.0031, tOut = 0; int64_t outFrames = 0, inFrames = 0; std::mt19937 rng{1};
    std::function<void(int64_t, float*)> source{};                 // input frame index -> stereo sample
    std::function<void(int64_t, const float*, int)> sink{};
    void run(double seconds) {
        const double endT = std::max(tIn, tOut) + seconds;
        std::uniform_real_distribution<double> j(0, jitterMs * 1e-3);
        std::vector<float> ib(inBurst * 2), ob(outBurst * 2);
        double evIn = tIn + j(rng), evOut = tOut + j(rng);
        while (std::min(tIn, tOut) < endT) {
            if (evIn <= evOut) {
                for (int i = 0; i < inBurst; i++) { ib[i*2] = ib[i*2+1] = 0; if (source) source(inFrames + i, &ib[i*2]); }
                inFrames += inBurst; e.input(ib.data(), 2, inBurst, int64_t(evIn * 1e9));
                tIn += inBurst / (inRate * (1 + inPpm * 1e-6)); evIn = std::max(evIn, tIn + j(rng));
            } else {
                e.output(ob.data(), 2, outBurst, int64_t(evOut * 1e9));
                if (sink) sink(outFrames, ob.data(), outBurst);
                outFrames += outBurst; tOut += outBurst / (48000.0 * (1 + outPpm * 1e-6)); evOut = std::max(evOut, tOut + j(rng));
            }
        }
    }
};

// residual after removing the best-fitting sine near f (local, in 0.1 s windows so slow pitch glide does not count)
static double thdn(const std::vector<float>& x, double f) {
    double sig = 0, res = 0; const int W = 4800;
    for (size_t o = 0; o + W <= x.size(); o += W) {
        double bs = 0;
        auto residual = [&](double df) {
            double w = 2 * M_PI * f * (1 + df) / 48000, cc = 0, ss = 0, cs = 0, xc = 0, xs = 0, xx = 0;
            for (int i = 0; i < W; i++) { double c = cos(w * i), s = sin(w * i), v = x[o + i]; cc += c*c; ss += s*s; cs += c*s; xc += v*c; xs += v*s; xx += v*v; }
            double det = cc*ss - cs*cs, a = (xc*ss - xs*cs)/det, b = (xs*cc - xc*cs)/det; bs = xx; return xx - a*xc - b*xs; };
        double lo = -0.001, hi = 0.001;
        for (int k = 0; k < 40; k++) { double m1 = lo + (hi - lo) * 0.382, m2 = lo + (hi - lo) * 0.618; if (residual(m1) < residual(m2)) hi = m2; else lo = m1; }
        double best = residual((lo + hi) / 2);
        sig += bs; res += std::max(best, 0.0);
    }
    return 10 * log10(res / sig);
}

static void clean(Engine& e) { e.mix.color = 0; e.mix.wobble = 0; }

static void testLink() {
    puts("-- USB link: two clocks, 44.1 -> 48 kHz");
    struct C { double rate, ip, op; int ib, ob; double j; } cs[] = {{44100, 150, -100, 441, 192, 1.0}, {44100, -300, 200, 882, 96, 2.0}, {48000, 80, 0, 480, 240, 1.0}, {44100, 0, 0, 1024, 960, 3.0}};
    for (auto& c : cs) {
        Engine e; clean(e); e.inputStarting(c.rate);
        Rig r{e, c.rate, c.ip, c.op, c.ib, c.ob, c.j};
        r.source = [&](int64_t i, float* s) { s[0] = 0.25f * float(sin(2 * M_PI * 1000 * i / c.rate)); s[1] = s[0]; };
        r.run(40);
        const int u0 = e.link.underruns; std::vector<float> l;
        r.sink = [&](int64_t, const float* o, int n) { for (int i = 0; i < n; i++) l.push_back(o[i * 2]); };
        r.run(120);
        const float delay = e.link.delay / 48.f;
        std::vector<float> tail(l.end() - 48000, l.end());
        const double t = thdn(tail, 1000);
        CHECK(e.link.underruns == u0 && t < -80 && fabs(e.link.correction() * 1e6 - (c.ip - c.op)) < 60, "%.0f Hz, drift %+.0f ppm, bursts %d/%d: underruns %d then %d, THD+N %.1f dB, measured drift %+.0f ppm, delay %.1f ms",
              c.rate, c.ip - c.op, c.ib, c.ob, u0, e.link.underruns.load() - u0, t, e.link.correction() * 1e6, delay);
    }
}

static int64_t firstOver(Tape& t, int tr, int64_t from, int64_t to, float th) { float f[2]; for (int64_t p = from; p < to; p++) { t.read(tr, p, 1, f); if (fabs(f[0]) > th) return p; } return -1; }

static void testSync() {
    puts("-- overdub lands in time");
    for (double latMs : {18.0, 55.0, 220.0}) {
        Engine e; clean(e); e.openTape(fresh("sync")); e.inputStarting(44100);
        const double outLat = latMs * 0.6e-3, inLat = latMs * 0.4e-3;
        e.latencyFrames = float((outLat + inLat) * 48000);
        Rig r{e, 44100, 60, -60, 441, 192, 1.0};
        // track 1: a pulse every half second
        r.source = [&](int64_t i, float* s) { s[0] = s[1] = (i % 22050) < 20 ? 0.5f : 0.f; };
        r.run(5); e.record(); r.run(6); e.stop(); r.run(0.5); settle();
        CHECK(e.tape()->end(0) > 5.8 * 48000, "track 1 recorded, %.2f s", e.tape()->end(0) / 48000.0);
        // track 2: a perfect player answers exactly what comes out of the speaker
        e.monitorOn = false; e.armed = 1; e.locate(0); r.run(0.2);
        std::deque<std::pair<double, float>> air; double lastV = 0; (void)lastV;
        r.sink = [&](int64_t, const float* o, int n) { const double t0 = r.tOut; for (int i = 0; i < n; i++) air.push_back({t0 + i / 48000.0 + outLat, o[i * 2]}); };
        r.source = [&](int64_t i, float* s) {
            const int64_t inBurstPos = i - r.inFrames; const double t = r.tIn - (441 - inBurstPos) / 44100.0 - inLat;
            float v = 0; while (!air.empty() && air.front().first <= t) { v = std::max(v, air.front().second); air.pop_front(); } s[0] = s[1] = v; };
        e.record(); r.run(5.5); e.stop(); r.run(0.6); settle();
        double worst = 0; int count = 0; Tape& t = *e.tape();
        for (int64_t p = 24000; p < 4.5 * 48000;) { int64_t a = firstOver(t, 0, p, p + 24000, 0.2f); if (a < 0) break; int64_t b = firstOver(t, 1, std::max<int64_t>(a - 5000, 0), a + 5000, 0.2f); worst = std::max(worst, b < 0 ? 9999. : fabs(double(b - a)) / 48); count++; p = a + 12000; }
        CHECK(count >= 6 && worst < 2.0, "round trip %.0f ms: %d hits, worst offset %.2f ms", latMs, count, worst);
        CHECK(llabs(t.end(1) - int64_t(5.5 * 48000)) < 1000, "late tail kept: take is %.3f s", t.end(1) / 48000.0);
    }
}

static void testTape() {
    puts("-- punch in/out, undo, erase, reopen");
    const std::string dir = fresh("tape");
    std::vector<float> before, after(96000 * 2);
    {
        Engine e; clean(e); e.openTape(dir); e.inputStarting(48000);
        Rig r{e, 48000, 0, 0, 480, 192, 0.5}; float level = 0.3f;
        r.source = [&](int64_t i, float* s) { s[0] = level * float(sin(i * 0.05)); s[1] = -s[0]; };
        r.run(3); e.record(); r.run(4); e.stop(); r.run(0.3); settle();
        Tape& t = *e.tape(); const int64_t end0 = t.end(0);
        before.resize(size_t(end0) * 2); t.read(0, 0, int(end0), before.data());
        level = 0.8f; e.locate(48000); e.play(); r.run(0.2); e.record(); r.run(1); e.record(); r.run(0.5);
        CHECK(e.transport == int(Transport::Play) && !e.recording, "punch out keeps playing");
        e.stop(); r.run(0.2); settle();
        CHECK(t.end(0) == end0, "punching inside a take does not change its length");
        std::vector<float> now(before.size()); t.read(0, 0, int(end0), now.data());
        size_t a = 0, b = now.size(); while (a < b && now[a] == before[a]) a++; while (b > a && now[b - 1] == before[b - 1]) b--;
        float step = 0; for (size_t i = 2; i < now.size(); i += 2) step = std::max(step, fabsf(now[i] - now[i - 2]));
        CHECK(fabs((b - a) / 96000.0 - 1.0) < 0.02 && step < 0.05, "only the punched second changed (%.3f s), biggest step %.4f = no click", (b - a) / 96000.0, step);
        CHECK(t.canUndo() && e.undo(), "undo runs"); std::vector<float> back(before.size()); t.read(0, 0, int(end0), back.data());
        CHECK(back == before, "undo is bit exact"); e.undo(); t.read(0, 0, int(end0), back.data()); CHECK(back == now, "redo is bit exact"); e.undo();
        e.armed = 2; e.locate(10 * 48000); r.run(0.1); e.record(); r.run(1); e.stop(); r.run(0.3); settle();
        float g[2]; t.read(2, 5 * 48000, 1, g);
        CHECK(t.end(2) > 10.9 * 48000 && g[0] == 0, "recording past blank tape leaves silence in the gap"); e.undo(); CHECK(t.end(2) == 0, "undo of a first take empties the track");
        e.undo(); CHECK(e.erase(2) && t.end(2) == 0 && !t.canUndo(), "erase");
        CHECK(t.peak(0, 4) > 0.25f && t.peak(0, 4) < 0.35f && t.peak(2, 41) == 0, "overview follows undo and erase");
        // cable pulled in the middle of a take
        e.armed = 3; e.locate(0); r.run(0.1); e.record(); r.run(1); e.inputStopped(); r.run(0.3); settle();
        CHECK(!e.recording && t.end(3) > 0.9 * 48000, "cable pulled while recording: take is kept (%.2f s)", t.end(3) / 48000.0);
        e.inputStarting(48000); r.run(1); e.locate(0); e.record(); r.run(1); e.outputStopped(); settle(); CHECK(!t.taking(), "speaker lost while recording: take is closed");
        e.locate(0); e.play(); r.run(9); CHECK(e.transport == 0, "stops by itself after the last sound");
        e.wind(-1); r.run(2); CHECK(e.position == 0 && e.transport == 0, "rewind stops at zero"); e.wind(1); r.run(2); CHECK(e.position == t.longest(), "fast forward stops at the end");
    }
    Engine e; e.openTape(dir); std::vector<float> back(before.size()); e.tape()->read(0, 0, int(before.size() / 2), back.data());
    CHECK(back == before && e.tape()->peak(0, 4) > 0.25f, "tape reopens identical");
    struct stat st; stat((dir + "/track1.f32").c_str(), &st); CHECK(st.st_blocks * 512 < 4 * 1024 * 1024, "blank tape takes no space (%.1f MB on disk)", st.st_blocks / 2048.0);
    int fd = ::open("/tmp/t4_mix.wav", O_CREAT | O_TRUNC | O_RDWR, 0600); CHECK(e.exportWav(fd, -1), "export mix"); CHECK(e.exportWav(::open("/tmp/t4_tr.wav", O_CREAT | O_TRUNC | O_RDWR, 0600), 0), "export track"); close(fd);
    CHECK(system("python3 - <<'P'\nimport wave\nw=wave.open('/tmp/t4_mix.wav');assert (w.getnchannels(),w.getsampwidth(),w.getframerate())==(2,3,48000);d=w.readframes(w.getnframes());assert len(d)==w.getnframes()*6;print('      mix',w.getnframes()/48000,'s')\nP") == 0, "wav is valid");
}

static void testSound() {
    puts("-- sound");
    Engine e; clean(e); e.volume = 1; e.inputStarting(48000);
    Rig r{e, 48000, 0, 0, 480, 192, 0}; r.source = [&](int64_t i, float* s) { s[0] = 0.3f * float(sin(2 * M_PI * 997 * i / 48000)); s[1] = s[0] * 0.5f; };
    r.run(30); std::vector<float> l; float rmax = 0;
    r.sink = [&](int64_t, const float* o, int n) { for (int i = 0; i < n; i++) { l.push_back(o[i*2]); rmax = std::max(rmax, fabsf(o[i*2+1])); } };
    r.run(1); l.resize(48000); double c = thdn(l, 997); float m = 0; for (float v : l) m = std::max(m, fabsf(v));
    CHECK(c < -85 && fabs(m - 0.3) < 0.002 && fabs(rmax - 0.15) < 0.002, "TAPE=0 is transparent: THD+N %.1f dB, level %.4f / %.4f", c, m, rmax);
    for (float col : {0.35f, 1.f}) { e.mix.color = col; r.run(1); l.clear(); r.run(1); l.resize(48000); m = 0; for (float v : l) m = std::max(m, fabsf(v)); double t = thdn(l, 997);
        CHECK(m > 0.2 && m < 0.45 && t > -60 && t < -14, "TAPE=%.2f: distortion %.1f dB, level %.3f", col, t, m); }
    e.mix.wobble = 1; r.run(2); bool finite = true; l.clear(); r.run(3); for (float v : l) finite &= std::isfinite(v) && fabsf(v) <= 1; CHECK(finite, "wobble stays sane");
    e.inputGain = 16; e.volume = 4; l.clear(); r.run(1); m = 0; for (float v : l) m = std::max(m, fabsf(v)); CHECK(m <= 1.f, "never passes full scale (%.4f)", m);
    e.outputIsSource = true; r.run(0.5); l.clear(); e.inputGain = 1; e.volume = 1; r.run(0.5); l.clear(); r.run(0.2); m = 0; for (float v : l) m = std::max(m, fabsf(v)); CHECK(m < 1e-3, "monitor mutes when output would feed the synth");
}

static void testThreads() {
    puts("-- real threads");
    Engine e; const std::string a = fresh("thrA"), b = fresh("thrB"); e.openTape(a); e.inputStarting(44100);
    std::atomic<bool> stop{false}; auto now = [] { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    std::atomic<double> worst{0};
    std::thread in([&] { std::vector<float> d(882, 0.1f); auto t = std::chrono::steady_clock::now(); while (!stop) { e.input(d.data(), 2, 441, now()); t += std::chrono::milliseconds(10); std::this_thread::sleep_until(t); } });
    std::thread out([&] { std::vector<float> d(384); auto t = std::chrono::steady_clock::now(); while (!stop) { auto s = now(); e.output(d.data(), 2, 192, s); worst = std::max(worst.load(), (now() - s) * 1e-6); t += std::chrono::milliseconds(4); std::this_thread::sleep_until(t); } });
    std::mt19937 g(5);
    for (int i = 0; i < 150; i++) {
        switch (g() % 11) { case 0: e.play(); break; case 1: case 2: e.record(); break; case 3: e.stop(); break; case 4: e.locate(g() % 480000); break; case 5: e.wind(g() % 2 ? 1 : -1); break;
            case 6: e.stop(); std::this_thread::sleep_for(std::chrono::milliseconds(30)); e.undo(); break; case 7: e.erase(g() % 4); break; case 8: e.openTape(g() % 2 ? a : b); break; case 9: e.inputStopped(); e.inputStarting(44100); break; case 10: e.armed = g() % 4; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(g() % 60));
    }
    stop = true; in.join(); out.join(); CHECK(!e.tape()->diskError && !e.blocksLost, "150 random actions survived, slowest callback %.2f ms of 4", worst.load());
}
int main(int argc, char**) { if (argc < 2) { testLink(); testSync(); testTape(); testSound(); } testThreads(); printf(fails ? "\n%d FAILED\n" : "\nall ok\n", fails); return fails != 0; }
