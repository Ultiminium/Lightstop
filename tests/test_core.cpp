// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — tests for the logic whose bugs would only show up as broken clips: the replay ring, the audio
// timeline, the clips-folder rule and config parsing. Run: ctest --test-dir build (or build/lightstop-tests).
#include "../src/audio/pw_capture.hpp"
#include "../src/common/util.hpp"
#include "../src/common/keys.hpp"
#include "../src/daemon/config.hpp"
#include "../src/daemon/paths.hpp"
#include "../src/encode/audio_encoder.hpp"
#include "../src/replay/ring.hpp"

extern "C" {
#include <libavutil/log.h>
}

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

using namespace ls;

namespace {

int gFailures = 0;
int gChecks = 0;

#define CHECK(cond)                                                                                     \
    do {                                                                                                \
        ++gChecks;                                                                                      \
        if (!(cond)) {                                                                                  \
            ++gFailures;                                                                                \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                      \
        }                                                                                               \
    } while (0)

void run(const char* name, const std::function<void()>& fn) {
    int before = gFailures;
    fn();
    std::printf("%s %s\n", gFailures == before ? "[pass]" : "[FAIL]", name);
}

EncodedPacket pkt(int track, int64_t us, bool key, int size) {
    AVPacket* p = av_packet_alloc();
    av_new_packet(p, size);
    EncodedPacket e;
    e.track = track;
    e.ptsUs = e.dtsUs = us;
    e.key = key;
    e.pkt = makePacketRef(p);
    return e;
}

// 120 fps video with a keyframe every second, audio every 21.333 ms (AAC frames), for `seconds`, pushed in the
// order they really arrive: audio ~10 ms after capture, video ~33 ms after (the encoder pipeline is deeper).
void feed(ReplayRing& r, int seconds, int64_t t0 = 1'000'000'000, int keySize = 100000, int frameSize = 10000) {
    struct Ev { int64_t arrival; EncodedPacket p; };
    std::vector<Ev> ev;
    for (int f = 0; f < seconds * 120; ++f) {
        int64_t t = t0 + static_cast<int64_t>(f) * 1000000 / 120;
        bool key = f % 120 == 0;
        ev.push_back({t + 33000, pkt(0, t, key, key ? keySize : frameSize)});
    }
    for (int64_t a = t0 - 15000; a < t0 + seconds * 1000000ll; a += 21333) ev.push_back({a + 10000, pkt(1, a, true, 400)});
    std::stable_sort(ev.begin(), ev.end(), [](const Ev& x, const Ev& y) { return x.arrival < y.arrival; });
    for (auto& e : ev) r.push(std::move(e.p));
}

// The clip's start: its first video keyframe. Packets before it in a snapshot are allowed (the writer drops them),
// but none of them may be a picture the file would need, i.e. all have earlier timestamps.
const EncodedPacket* firstVideo(const std::vector<EncodedPacket>& v) {
    for (const auto& p : v)
        if (p.track == 0 && p.key) {
            for (const auto& q : v) {
                if (&q == &p) break;
                if (q.track == 0 && q.ptsUs >= p.ptsUs) return nullptr;
            }
            return &p;
        }
    return nullptr;
}

int64_t newestVideo(const std::vector<EncodedPacket>& v) {
    int64_t m = INT64_MIN;
    for (const auto& p : v)
        if (p.track == 0) m = std::max(m, p.ptsUs);
    return m;
}

// ---------------------------------------------------------------------------------------------------------------

void testRingWindow() {
    ReplayRing r;
    r.configure(10'000'000, size_t(4) << 30);
    feed(r, 30);
    auto all = r.snapshot(0);
    const EncodedPacket* v = firstVideo(all);
    CHECK(v && v->key);
    int64_t newest = newestVideo(all);
    // Keeps at least the window, and at most one GOP (1 s) more, always starting on a keyframe.
    CHECK(v && newest - v->ptsUs >= 10'000'000);
    CHECK(v && newest - v->ptsUs < 11'000'000);
    CHECK(r.heldUs() >= 10'000'000 && r.heldUs() < 11'000'000);
    // No audio long before the first picture survives trimming.
    CHECK(all.front().ptsUs >= v->ptsUs - 200000);
}

void testRingSnapshotDuration() {
    ReplayRing r;
    r.configure(60'000'000, size_t(4) << 30);
    feed(r, 30);
    auto s = r.snapshot(5'000'000);
    const EncodedPacket* v = firstVideo(s);
    int64_t newest = newestVideo(s);
    CHECK(v && v->key);
    CHECK(v && newest - v->ptsUs >= 5'000'000);   // the requested 5 s are all there
    CHECK(v && newest - v->ptsUs < 6'000'000);    // and at most one GOP more
    // Every audio packet that plays at/after the clip's first frame is in the snapshot, including those that
    // arrived before the keyframe packet (no missing sound at the start of a clip).
    auto all0 = r.snapshot(0);
    size_t want = 0, have = 0;
    for (const auto& p : all0)
        if (p.track == 1 && p.ptsUs >= v->ptsUs) ++want;
    for (const auto& p : s)
        if (p.track == 1 && p.ptsUs >= v->ptsUs) ++have;
    CHECK(want > 0 && have == want);
    // More than held: everything.
    auto all = r.snapshot(3600'000'000);
    CHECK(firstVideo(all) && firstVideo(all)->ptsUs == firstVideo(r.snapshot(0))->ptsUs);
}

void testRingByteCap() {
    ReplayRing r;
    // Each 1 s GOP here is 100 kB + 119 x 10 kB ~= 1.29 MB; cap at 5 MB with a 60 s window.
    r.configure(60'000'000, 5u << 20);
    feed(r, 30);
    if (r.bytes() > (5u << 20) + 1400000) std::fprintf(stderr, "  bytes=%zu held=%.2fs\n", r.bytes(), r.heldUs() / 1e6);
    CHECK(r.bytes() <= (5u << 20) + 1400000);  // never more than the cap plus one GOP
    auto s = r.snapshot(0);
    CHECK(firstVideo(s) && firstVideo(s)->key);
    CHECK(r.heldUs() >= 2'000'000);            // still a useful replay, not emptied
}

void testRingLastKeyframe() {
    ReplayRing r;
    r.configure(60'000'000, size_t(4) << 30);
    feed(r, 3);  // keyframes at 0, 1, 2 s; 2.99 s held
    auto s = r.fromLastKeyframe();
    const EncodedPacket* v = firstVideo(s);
    CHECK(v && v->key);
    CHECK(v && v->ptsUs == 1'000'000'000 + 2'000'000);
    CHECK(r.fromLastKeyframe().size() < r.snapshot(0).size());
}

void testRingEmpty() {
    ReplayRing r;
    CHECK(r.snapshot(0).empty());
    CHECK(r.fromLastKeyframe().empty());
    CHECK(r.heldUs() == 0);
    // Audio only (display off): nothing saveable, no crash.
    r.push(pkt(1, 5, true, 10));
    CHECK(r.snapshot(0).empty());
}

// ---------------------------------------------------------------------------------------------------------------

struct AudioRun {
    std::vector<EncodedPacket> out;
    AudioEncoder enc;
    int64_t sentSamples = 0;
    AudioRun() {
        std::string err;
        bool ok = enc.open(1, 192000, "test", [this](EncodedPacket&& p) { out.push_back(std::move(p)); }, err);
        CHECK(ok);
    }
    // Pushes `seconds` of 440 Hz tone in 480-frame chunks; capture time advances at `rate` x real time.
    void pushTone(int64_t& clockUs, double seconds, double rate = 1.0) {
        std::vector<float> buf(480 * 2);
        int chunks = static_cast<int>(seconds * kAudioRate / 480);
        for (int c = 0; c < chunks; ++c) {
            for (int i = 0; i < 480; ++i) {
                float v = 0.3f * std::sin(2 * M_PI * 440 * (sentSamples + i) / kAudioRate);
                buf[i * 2] = buf[i * 2 + 1] = v;
            }
            enc.push(buf.data(), 480, clockUs);
            sentSamples += 480;
            clockUs += static_cast<int64_t>(10000 * rate);
        }
    }
    bool strictlyIncreasing() const {
        for (size_t i = 1; i < out.size(); ++i)
            if (out[i].ptsUs <= out[i - 1].ptsUs) return false;
        return true;
    }
    int64_t maxStepUs() const {
        int64_t m = 0;
        for (size_t i = 1; i < out.size(); ++i) m = std::max(m, out[i].ptsUs - out[i - 1].ptsUs);
        return m;
    }
};

void testAudioContinuous() {
    AudioRun a;
    int64_t clock = 5'000'000;
    a.pushTone(clock, 3.0);
    CHECK(a.out.size() > 130);
    CHECK(a.strictlyIncreasing());
    // AAC frames are 1024 samples = 21333 us, back to back.
    CHECK(a.maxStepUs() <= 21334);
    // The timeline is anchored at the capture time of the first sample (AAC priming shifts the first packet).
    CHECK(std::llabs(a.out.front().ptsUs - 5'000'000) <= 25000);
}

void testAudioDriftCorrection() {
    AudioRun a;
    int64_t clock = 5'000'000;
    // Device clock 0.5% slow relative to the system clock: 60 s => 300 ms of drift without correction.
    a.pushTone(clock, 60.0, 1.005);
    CHECK(a.strictlyIncreasing());
    // Where the encoder's timeline ends vs where the capture clock ended. Uncorrected this would be 300 ms off;
    // corrected it is within the slew threshold plus the AAC encoder's internal delay (~3 frames).
    int64_t lastPts = a.out.back().ptsUs + 21333;
    CHECK(std::llabs(lastPts - clock) < 100000);
    // Correction is gentle: never a jump bigger than one AAC frame.
    CHECK(a.maxStepUs() <= 21334);
}

void testAudioGaps() {
    {
        AudioRun a;  // short gap (2 s, e.g. device paused): filled with silence, timeline stays continuous
        int64_t clock = 5'000'000;
        a.pushTone(clock, 1.0);
        clock += 2'000'000;
        a.pushTone(clock, 1.0);
        CHECK(a.strictlyIncreasing());
        CHECK(a.maxStepUs() <= 21334);
        CHECK(std::llabs(a.out.back().ptsUs + 21333 - clock) < 100000);
    }
    {
        AudioRun a;  // long gap (30 s, device suspended): timeline jumps, no 30 s of encoded silence
        int64_t clock = 5'000'000;
        a.pushTone(clock, 1.0);
        size_t before = a.out.size();
        clock += 30'000'000;
        a.pushTone(clock, 1.0);
        CHECK(a.strictlyIncreasing());
        CHECK(a.out.size() - before < 100);  // ~47 frames of real audio, not ~1400 of silence
        CHECK(a.maxStepUs() > 29'000'000);
    }
    {
        AudioRun a;  // capture clock jumps back 1 s: never produces decreasing timestamps
        int64_t clock = 5'000'000;
        a.pushTone(clock, 1.0);
        clock -= 1'000'000;
        a.pushTone(clock, 2.0);
        CHECK(a.strictlyIncreasing());
    }
}

// ---------------------------------------------------------------------------------------------------------------

std::string gTmp;

std::string fresh(const std::string& name) {
    std::string d = gTmp + "/" + name;
    std::system(("rm -rf '" + d + "'").c_str());
    makeDirs(d + "/home");
    makeDirs(d + "/state");
    setenv("HOME", (d + "/home").c_str(), 1);
    setenv("XDG_STATE_HOME", (d + "/state").c_str(), 1);
    return d;
}

bool isLinkTo(const std::string& link, const std::string& target) {
    char b[4096] = {};
    ssize_t n = readlink(link.c_str(), b, sizeof b - 1);
    return n > 0 && target == std::string(b, static_cast<size_t>(n));
}

void testClipsCreatesShared() {
    std::string d = fresh("create");
    ClipsDir c = resolveClipsDirFor("", d + "/replay", false);
    CHECK(c.path == d + "/replay");
    std::ifstream m(d + "/replay/.lightstop");
    unsigned long uid = ~0ul;
    m >> uid;
    CHECK(uid == getuid());
    // Second start: same folder, it is ours now.
    CHECK(resolveClipsDirFor("", d + "/replay", false).path == d + "/replay");
}

void testClipsExistingFallsBack() {
    std::string d = fresh("existing");
    makeDirs(d + "/replay");  // someone else's /home/replay (no marker)
    ClipsDir c = resolveClipsDirFor("", d + "/replay", false);
    CHECK(c.path == d + "/home/.var/replay");
    struct stat st{};
    CHECK(stat((d + "/home/.var/replay").c_str(), &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(isLinkTo(d + "/home/replay", d + "/home/.var/replay"));
    // Sticky: even if the shared folder later carries our marker, the first decision stands.
    std::ofstream(d + "/replay/.lightstop") << getuid() << "\n";
    CHECK(resolveClipsDirFor("", d + "/replay", false).path == d + "/home/.var/replay");
}

void testClipsMarkerOfOtherUser() {
    std::string d = fresh("otheruser");
    makeDirs(d + "/replay");
    std::ofstream(d + "/replay/.lightstop") << (getuid() + 1) << "\n";  // Lightstop's, but another user's
    CHECK(resolveClipsDirFor("", d + "/replay", false).path == d + "/home/.var/replay");
}

void testClipsPackageShared() {
    std::string d = fresh("shared");
    makeDirs(d + "/replay");  // created by the package: marker "shared", writable by everyone
    std::ofstream(d + "/replay/.lightstop") << "shared\n";
    CHECK(resolveClipsDirFor("", d + "/replay", false).path == d + "/replay");
    // A "shared" folder that this user cannot write to is not usable.
    std::string e = fresh("sharedro");
    makeDirs(e + "/replay");
    std::ofstream(e + "/replay/.lightstop") << "shared\n";
    chmod((e + "/replay").c_str(), 0555);
    ClipsDir c = resolveClipsDirFor("", e + "/replay", false);
    chmod((e + "/replay").c_str(), 0755);
    if (getuid() != 0) CHECK(c.path == e + "/home/.var/replay");
    // Garbage marker: not Lightstop's.
    std::string g = fresh("garbage");
    makeDirs(g + "/replay");
    std::ofstream(g + "/replay/.lightstop") << "1000abc\n";
    CHECK(resolveClipsDirFor("", g + "/replay", false).path == g + "/home/.var/replay");
}

void testKeyNames() {
    bool ok = true;
    CHECK(normalizeKeyText("alt+shift+f10", ok) == "Alt+Shift+F10" && ok);
    CHECK(normalizeKeyText("Shift + Ctrl + s", ok) == "Ctrl+Shift+S" && ok);  // any order, spaces, case
    CHECK(normalizeKeyText("Super+Print", ok) == "Meta+Print" && ok);
    CHECK(normalizeKeyText("none", ok).empty() && ok);
    CHECK(normalizeKeyText("", ok).empty() && ok);
    normalizeKeyText("Alt+Banana", ok);
    CHECK(!ok);
    normalizeKeyText("Hyper+F1", ok);
    CHECK(!ok);
    normalizeKeyText("F36", ok);
    CHECK(!ok);
    CHECK(normalizeKeyText("Ctrl++", ok) == "Ctrl++" && ok);
    // Qt key codes (KDE): Alt+F10 is what kglobalaccel stores for it.
    CHECK(keyCodeFromText("Alt+F10") == 150995001);
    CHECK(keyTextFromCode(150995001) == "Alt+F10");
    CHECK(keyTextFromCode(keyCodeFromText("Ctrl+Alt+Shift+Meta+PgDown")) == "Ctrl+Alt+Shift+Meta+PgDown");
    // GNOME and portal forms.
    CHECK(gtkAccelFromText("Alt+Shift+F10") == "<Alt><Shift>F10");
    CHECK(gtkAccelFromText("Ctrl+S") == "<Control>s");
    CHECK(gtkAccelFromText("Meta+PgUp") == "<Super>Page_Up");
    CHECK(portalTriggerFromText("Alt+Shift+F10") == "ALT+SHIFT+F10");
    CHECK(portalTriggerFromText("Meta+-") == "LOGO+minus");
}

void testConfigRoundTrip() {
    std::string d = fresh("cfgsave");
    std::string path = d + "/lightstop.conf";
    Config c;
    c.hotkeySave = "Ctrl+F8";
    c.hotkeyReplay = "";
    c.instantReplay = false;
    c.replaySeconds = 300;
    c.width = 1920;
    c.height = 1080;
    c.fps = 60;
    c.bitrateMbps = 40;
    c.microphoneDevice = "alsa_input.usb-mic";
    std::string err, warn;
    CHECK(c.save(path, err));
    Config r = Config::load(path, warn);
    CHECK(warn.empty());
    CHECK(r.hotkeySave == "Ctrl+F8" && r.hotkeyReplay.empty() && r.hotkeyRecord == "Alt+F9");
    CHECK(!r.instantReplay && r.replaySeconds == 300 && r.width == 1920 && r.height == 1080 && r.fps == 60);
    CHECK(r.bitrateMbps == 40 && r.microphoneDevice == "alsa_input.usb-mic");
    CHECK(r.captureEquals(c));
    Config live = r;
    live.replaySeconds = 30;  // live settings don't restart capture
    live.hotkeySave = "F9";
    CHECK(live.captureEquals(r));
    live.fps = 30;
    CHECK(!live.captureEquals(r));
}

void testClipsShortcutNameTaken() {
    std::string d = fresh("taken");
    makeDirs(d + "/replay");
    std::ofstream(d + "/home/replay") << "user's own file\n";  // ~/replay exists and is not ours
    ClipsDir c = resolveClipsDirFor("", d + "/replay", false);
    CHECK(c.path == d + "/home/.var/replay");
    std::ifstream f(d + "/home/replay");
    std::string line;
    std::getline(f, line);
    CHECK(line == "user's own file");  // untouched
}

void testClipsCannotCreate() {
    std::string d = fresh("nocreate");
    makeDirs(d + "/ro");
    chmod((d + "/ro").c_str(), 0555);  // like a root-owned /home, with no prompt allowed
    ClipsDir c = resolveClipsDirFor("", d + "/ro/replay", false);
    chmod((d + "/ro").c_str(), 0755);
    if (getuid() == 0) return;  // root ignores permissions; nothing to test
    CHECK(c.path == d + "/home/.var/replay");
}

void testClipsConfigured() {
    std::string d = fresh("configured");
    ClipsDir c = resolveClipsDirFor(d + "/my clips", d + "/replay", false);
    CHECK(c.path == d + "/my clips");
    struct stat st{};
    CHECK(stat((d + "/my clips").c_str(), &st) == 0);
    CHECK(stat((d + "/replay").c_str(), &st) != 0);  // the shared folder was not created
}

// ---------------------------------------------------------------------------------------------------------------

void testConfigParsing() {
    std::string d = fresh("config");
    std::string path = d + "/lightstop.conf";
    std::ofstream(path) << "# comment\n"
                           "fps = 144\n"
                           "resolution = 1919x1081\n"
                           "codec = H265\n"
                           "hdr = no\n"
                           "bitrate_mbps = auto\n"
                           "replay_seconds = 0\n"          // below minimum: rejected
                           "replay_max_mb = unlimited\n"
                           "preset = ultra\n"              // not a preset: rejected
                           "microphone = maybe\n"          // not a boolean: rejected
                           "clips_dir = ~/clips  # trailing comment\n"
                           "bogus = 1\n"
                           "no equals sign\n";
    std::string warnings;
    Config c = Config::load(path, warnings);
    CHECK(c.fps == 144);
    CHECK(c.width == 1918 && c.height == 1080);  // forced even for 4:2:0
    CHECK(c.codec == "hevc");
    CHECK(c.hdr == "off");
    CHECK(c.bitrateMbps == 0);
    CHECK(c.replaySeconds == 120);  // default kept
    CHECK(!c.microphone);
    CHECK(c.clipsDir == d + "/home/clips");
    CHECK(warnings.find("replay_seconds") != std::string::npos);
    CHECK(warnings.find("microphone") != std::string::npos);
    CHECK(warnings.find("bogus") != std::string::npos);
    CHECK(warnings.find("key = value") != std::string::npos);
    CHECK(warnings.find("preset") != std::string::npos);
    CHECK(c.replayMaxMb == -1 && c.replayBudgetBytes(100) == SIZE_MAX);

    // Presets: only custom uses fps/resolution/bitrate; nothing goes above the refresh rate.
    CHECK(c.preset == "balanced" && c.videoWidth() == 0 && c.videoBitrateMbps() == 0);
    CHECK(c.videoFps(240) == 240);
    c.preset = "performance";
    CHECK(c.videoFps(240) == 60 && c.videoFps(50) == 50);
    c.preset = "custom";
    c.fps = 241;
    c.bitrateMbps = 333;
    CHECK(c.videoFps(240) == 240 && c.videoFps(360) == 241);
    CHECK(c.videoWidth() == 1918 && c.videoBitrateMbps() == 333);
    // Automatic replay RAM grows with length and bitrate; a fixed size is exact.
    c.replayMaxMb = 0;
    c.replaySeconds = 60;
    size_t a = c.replayBudgetBytes(50);
    c.replaySeconds = 300;
    CHECK(c.replayBudgetBytes(50) > a);
    c.replayMaxMb = 3000;
    CHECK(c.replayBudgetBytes(50) == size_t(3000) << 20);

    // Missing file: defaults, and a commented default file is written that parses without warnings.
    std::string p2 = d + "/new/lightstop.conf";
    std::string w2;
    Config def = Config::load(p2, w2);
    CHECK(def.fps == 0 && def.width == 0 && def.codec == "auto" && def.replaySeconds == 120);
    std::string w3;
    Config::load(p2, w3);
    CHECK(w3.empty());
}

}  // namespace

int main() {
    av_log_set_level(AV_LOG_ERROR);
    setLogLevel(LogLevel::Error);
    char tmpl[] = "/tmp/lightstop-tests-XXXXXX";
    gTmp = mkdtemp(tmpl);

    run("ring: keeps the window, starts on a keyframe", testRingWindow);
    run("ring: snapshot of the last N seconds", testRingSnapshotDuration);
    run("ring: memory cap", testRingByteCap);
    run("ring: recording starts at the last keyframe", testRingLastKeyframe);
    run("ring: empty / audio-only", testRingEmpty);
    run("audio: continuous timeline", testAudioContinuous);
    run("audio: device clock drift corrected gently", testAudioDriftCorrection);
    run("audio: gaps, suspends and clock jumps", testAudioGaps);
    run("clips: creates the shared folder with a marker", testClipsCreatesShared);
    run("clips: existing shared folder -> ~/.var/replay + ~/replay", testClipsExistingFallsBack);
    run("clips: another user's Lightstop folder", testClipsMarkerOfOtherUser);
    run("clips: package-made shared folder (marker \"shared\")", testClipsPackageShared);
    run("clips: ~/replay already taken", testClipsShortcutNameTaken);
    run("clips: shared folder cannot be created", testClipsCannotCreate);
    run("clips: configured folder", testClipsConfigured);
    run("keys: hotkey names in every desktop's form", testKeyNames);
    run("config: save and load round trip", testConfigRoundTrip);
    run("config: parsing and validation", testConfigParsing);

    std::system(("rm -rf '" + gTmp + "'").c_str());
    std::printf("\n%d checks, %d failed\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
