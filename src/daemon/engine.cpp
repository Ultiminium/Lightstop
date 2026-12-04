// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "engine.hpp"

#include "../common/util.hpp"
#ifdef LIGHTSTOP_WINDOW_CAPTURE
#include "../capture/window_capture.hpp"
#endif

#include <drm_fourcc.h>
#include <xf86drmMode.h>

#include <signal.h>

#include <cmath>
#include <cstring>
#include <map>
#include <ctime>

namespace ls {

using namespace proto;

// ---------------------------------------------------------------------------------------------------------------
// Live recording: packets are handed to a writer thread so disk latency never stalls capture.
// ---------------------------------------------------------------------------------------------------------------

struct Engine::RecordQueue {
    FileWriter writer;
    std::string path;
    std::string container;
    bool needOpen = false;  // waiting for the video track's stream headers before the file can be created
    std::mutex m;
    std::condition_variable cv;
    std::deque<EncodedPacket> q;
    bool stop = false;
    std::atomic<bool> failed{false};
    int64_t startUs = 0;
    std::thread th;

    void run() {
        for (;;) {
            std::deque<EncodedPacket> batch;
            {
                std::unique_lock lk(m);
                cv.wait(lk, [&] { return stop || !q.empty(); });
                batch.swap(q);
                if (batch.empty() && stop) return;
            }
            for (const auto& p : batch)
                if (!failed && !writer.write(p)) failed = true;
        }
    }
    void push(const EncodedPacket& p) {
        {
            std::lock_guard lk(m);
            q.push_back(p);
        }
        cv.notify_one();
    }
};

// ---------------------------------------------------------------------------------------------------------------

Engine::Engine(Config cfg, std::string clipsDir) : cfg_(std::move(cfg)), clipsDir_(std::move(clipsDir)) { apps_ = cfg_.apps; }

#ifndef LIGHTSTOP_WINDOW_CAPTURE
// Built without KWin's protocol: a stand-in so the engine compiles the same way.
class WindowCapture {
public:
    void setWindows(const std::vector<std::string>&, bool) {}
};
#endif

Engine::~Engine() { stop(); }

bool Engine::selectOutput(std::string& error) {
    auto devices = enumerateDisplays();
    if (devices.empty()) {
        error = "no lit monitor found";
        return false;
    }
    const DisplayDevice* bestDev = nullptr;
    const DisplayOutput* best = nullptr;
    for (const auto& d : devices)
        for (const auto& o : d.outputs) {
            if (cfg_.monitor != "auto") {
                if (o.name == cfg_.monitor) {
                    bestDev = &d;
                    best = &o;
                }
                continue;
            }
            auto score = [](const DisplayOutput& x) { return static_cast<uint64_t>(x.width) * x.height * 1000000ull + x.refreshMhz; };
            if (!best || score(o) > score(*best)) {
                bestDev = &d;
                best = &o;
            }
        }
    if (!best) {
        std::string names;
        for (const auto& d : devices)
            for (const auto& o : d.outputs) names += (names.empty() ? "" : ", ") + o.name;
        error = "monitor '" + cfg_.monitor + "' not found (lit monitors: " + names + ")";
        return false;
    }
    if (bestDev->renderPath.empty()) {
        error = "GPU " + bestDev->cardPath + " has no render node";
        return false;
    }
    device_ = *bestDev;
    outputName_ = best->name;
    crtcId_ = best->crtcId;
    crtcIndex_ = best->crtcIndex;
    refreshHz_ = best->refreshMhz / 1000.0;
    LS_INFO("display: %s on %s (%s, render node %s), %ux%u @ %.3f Hz", outputName_.c_str(), device_.cardPath.c_str(),
            device_.driver.c_str(), device_.renderPath.c_str(), best->width, best->height, refreshHz_);
    return true;
}

bool Engine::setupVideo(const OutputInfo& out, std::string& error) {
    {
        std::lock_guard lk(tracksMutex_);
        trackReady_ = false;  // a new encoder: its stream headers come with its first keyframe
    }
    srcTransfer_ = Transfer::Sdr;
    if (out.hdr.present && out.hdr.eotf == 2) srcTransfer_ = Transfer::Pq;
    else if (out.hdr.present && out.hdr.eotf == 3) srcTransfer_ = Transfer::Hlg;
    if (cfg_.appsMode()) srcTransfer_ = Transfer::Sdr;  // window streams are SDR (KWin converts HDR windows)
    bool hdr = cfg_.hdr == "on" || (cfg_.hdr == "auto" && srcTransfer_ != Transfer::Sdr);

    VideoEncoderConfig vc;
    vc.renderNode = device_.renderPath;
    vc.width = cfg_.videoWidth() ? cfg_.videoWidth() : out.mode_w;
    vc.height = cfg_.videoHeight() ? cfg_.videoHeight() : out.mode_h;
    refreshHz_ = out.refresh_mhz ? out.refresh_mhz / 1000.0 : refreshHz_;
    vc.fps = cfg_.videoFps(refreshHz_);
    vc.preset = cfg_.preset == "performance" ? Preset::Performance : cfg_.preset == "maximum" ? Preset::Maximum
              : cfg_.preset == "custom" ? Preset::Custom : Preset::Balanced;
    vc.codec = cfg_.codec == "h264" ? Codec::H264 : cfg_.codec == "hevc" ? Codec::Hevc : cfg_.codec == "av1" ? Codec::Av1 : Codec::Auto;
    vc.bitrate = static_cast<int64_t>(cfg_.videoBitrateMbps() * 1e6);
    vc.hdr = hdr;
    vc.hdrMeta = out.hdr;
    if (hdr && !out.hdr.present) {
        // Forced HDR from an SDR screen: describe a 1000-nit BT.2020 master.
        vc.hdrMeta.present = 1;
        vc.hdrMeta.max_mastering_nits = 1000;
    }

    if (!video_.open(vc, *gpu_, error)) {
        if (!hdr) return false;
        LS_WARN("video: 10-bit HDR encode unavailable (%s); recording tone-mapped SDR instead", error.c_str());
        vc.hdr = hdr = false;
        if (!video_.open(vc, *gpu_, error)) return false;
    }
    convert_ = {};
    convert_.srcTransfer = srcTransfer_;
    convert_.outTransfer = hdr ? Transfer::Pq : Transfer::Sdr;
    convert_.sdrWhiteNits = static_cast<float>(cfg_.sdrWhiteNits);
    float peak = out.hdr.max_cll ? out.hdr.max_cll : out.hdr.max_mastering_nits ? out.hdr.max_mastering_nits : 1000.0f;
    convert_.srcPeakNits = peak;
    convert_.includeCursor = cfg_.cursor;
    encW_ = video_.width();
    encH_ = video_.height();
    encFps_ = vc.fps;
    encHdr_ = hdr;

    // New codec parameters: older packets can no longer share a file with new ones.
    if (recording()) {
        std::string e;
        std::string p = stopRecording(e);
        LS_WARN("recording stopped because the video format changed%s%s", p.empty() ? "" : ": saved ", p.c_str());
    }
    ring_.clear();
    {
        std::lock_guard lk(tracksMutex_);
        if (tracks_.empty()) tracks_.resize(1);
        tracks_[0] = video_.track();
    }
    configureRing();  // the automatic RAM budget follows the bitrate
    std::lock_guard lk(statusMutex_);
    status_.monitor = outputName_;
    status_.width = encW_;
    status_.height = encH_;
    status_.fps = encFps_;
    status_.codec = video_.codecName();
    status_.hdr = hdr;
    status_.bitrateMbps = video_.bitrate() / 1e6;
    return true;
}

void Engine::setupAudio() {
    struct Want { bool on; PwCapture::Source src; std::string device; const char* title; };
    if (cfg_.appsMode() && cfg_.anyAppAudio()) {
        int track = 1 + static_cast<int>(audioEncoders_.size());
        auto enc = std::make_unique<AudioEncoder>();
        auto cap = std::make_unique<AppAudioCapture>();
        std::string err;
        AudioEncoder* raw = enc.get();
        if (!enc->open(track, cfg_.audioBitrateKbps * 1000, "App audio", [this](EncodedPacket&& p) { onPacket(std::move(p)); }, err) ||
            !cap->start(nullptr, [raw](const float* s, int n, int64_t t) { raw->push(s, n, t); }, err)) {
            LS_WARN("audio: app audio disabled: %s", err.c_str());
        } else {
            {
                std::lock_guard lk(tracksMutex_);
                if (tracks_.empty()) tracks_.resize(1);
                tracks_.push_back(enc->track());
            }
            audioTitles_.push_back("App audio");
            audioEncoders_.push_back(std::move(enc));
            appAudio_ = std::move(cap);
            windowsChanged();  // link the apps already playing
        }
    }
    Want wants[] = {{cfg_.desktopAudio && !cfg_.appsMode(), PwCapture::Source::Desktop, cfg_.desktopAudioDevice, "Desktop audio"},
                    {cfg_.microphone, PwCapture::Source::Microphone, cfg_.microphoneDevice, "Microphone"}};
    for (const Want& w : wants) {
        if (!w.on) continue;
        int track = 1 + static_cast<int>(audioEncoders_.size());
        auto enc = std::make_unique<AudioEncoder>();
        std::string err;
        if (!enc->open(track, cfg_.audioBitrateKbps * 1000, w.title, [this](EncodedPacket&& p) { onPacket(std::move(p)); }, err)) {
            LS_WARN("audio: %s disabled: %s", w.title, err.c_str());
            continue;
        }
        auto cap = std::make_unique<PwCapture>();
        AudioEncoder* raw = enc.get();
        if (!cap->start(w.src, w.device, [raw](const float* s, int n, int64_t t) { raw->push(s, n, t); }, err)) {
            LS_WARN("audio: %s disabled: %s", w.title, err.c_str());
            continue;
        }
        {
            std::lock_guard lk(tracksMutex_);
            if (tracks_.empty()) tracks_.resize(1);
            tracks_.push_back(enc->track());
        }
        audioTitles_.push_back(w.title);
        audioEncoders_.push_back(std::move(enc));
        captures_.push_back(std::move(cap));
    }
    std::lock_guard lk(statusMutex_);
    status_.audioTracks = audioTitles_;
}

bool Engine::start(std::string& error) {
    if (!selectOutput(error)) return false;
    if (!kms_.start(device_.cardPath, error)) return false;
    gpu_ = std::make_unique<GpuConverter>();
    if (!gpu_->init(device_.renderPath, error)) return false;
    if (cfg_.appsMode() && !startWindowCapture(error)) return false;
    if (!vblank_.open(device_.cardPath, crtcIndex_))
        LS_WARN("display: vblank events unavailable on %s; pacing with a timer", device_.cardPath.c_str());

    KmsFrame frame;
    if (!kms_.snapshot(frame, error)) return false;
    const OutputInfo* out = frame.findOutput(crtcId_);
    if (!out) {
        error = "monitor " + outputName_ + " disappeared during start-up";
        return false;
    }
    {
        std::lock_guard lk(tracksMutex_);
        tracks_.clear();
        tracks_.resize(1);
    }
    if (!setupVideo(*out, error)) return false;
    gpu_->releaseCurrent();  // the capture thread owns the GL context from here on
    setupAudio();  // after video: audio tracks are appended behind track 0
    configureRing();

    {
        std::lock_guard lk(statusMutex_);
        status_.running = true;
        status_.state = "capturing";
        status_.clipsDir = clipsDir_;
    }
    run_ = true;
    thread_ = std::thread([this] { captureLoop(); });
    return true;
}

void Engine::stop() {
    if (recording()) {
        std::string e;
        std::string p = stopRecording(e);
        if (!p.empty()) LS_INFO("recording saved: %s", p.c_str());
    }
    run_ = false;
    if (thread_.joinable()) thread_.join();
    for (auto& c : captures_) c->stop();
    captures_.clear();
    appAudio_.reset();
    winCap_.reset();
    audioEncoders_.clear();
    video_.close();
    if (gpu_) gpu_->makeCurrent();  // destroy GL objects on this thread
    gpu_.reset();
    kms_.stop();
    std::lock_guard lk(statusMutex_);
    status_.running = false;
}

bool Engine::startWindowCapture(std::string& error) {
#ifdef LIGHTSTOP_WINDOW_CAPTURE
    if (!windows_ || !windows_->running()) {
        error = "recording single apps needs KDE Plasma";
        return false;
    }
    std::map<uint32_t, std::vector<uint64_t>> mods;
    for (uint32_t f : {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888}) {
        auto m = gpu_->importModifiers(f);
        if (m.empty()) m.push_back(DRM_FORMAT_MOD_LINEAR);
        mods[f] = std::move(m);
    }
    auto wc = std::make_unique<WindowCapture>();
    if (!wc->start(mods, error)) return false;
    winCap_ = std::move(wc);
    windowsChanged();
    return true;
#else
    error = "this build of Lightstop cannot record single apps";
    return false;
#endif
}

void Engine::windowsChanged() {
    if (!cfg_.appsMode() || !windows_) return;
    auto list = windows_->list();
    std::vector<std::string> uuids;
    std::vector<int> audioPids;
    {
        std::lock_guard lk(appsMutex_);
        for (const WindowInfo& w : list->windows)
            for (const AppChoice& a : apps_)
                if (a.id == w.appId) {
                    uuids.push_back(w.uuid);
                    if (a.audio && w.pid > 0) audioPids.push_back(w.pid);
                }
        appWindows_ = uuids;
    }
    if (winCap_) winCap_->setWindows(uuids, cfg_.cursor);
    if (appAudio_) {
        // An app's sound comes from its window's process or one of that process' children (browsers and
        // launchers play audio from helper processes).
        appAudio_->setMatcher([audioPids](const AudioStreamInfo& s) {
            int host = s.sandbox.empty() ? s.pid : hostPidFromSandbox(s.pid, s.sandbox);
            for (int pid : audioPids)
                if (pidDescendsFrom(host, pid)) return true;
            // Some other sandbox (a pid namespace without a Flatpak id): try the namespaced pid.
            if (s.sandbox.empty() && host > 0 && kill(host, 0) != 0) {
                int alt = hostPidFromSandbox(s.pid, "");
                for (int pid : audioPids)
                    if (pidDescendsFrom(alt, pid)) return true;
            }
            return false;
        });
    }
}

void Engine::buildAppFrame(KmsFrame& frame, const OutputInfo& display) {
    frame.fds.clear();
    frame.snap = {};
    frame.snap.num_outputs = 1;
    OutputInfo& o = frame.snap.outputs[0];
    o.crtc_id = crtcId_;
    std::memcpy(o.name, display.name, sizeof o.name);
    o.mode_w = encW_;
    o.mode_h = encH_;
    o.refresh_mhz = display.refresh_mhz;
    o.lut_fd_index = -1;
#ifdef LIGHTSTOP_WINDOW_CAPTURE
    if (!winCap_ || !windows_) return;
    // Which window: the focused one if it belongs to a chosen app; otherwise stay on the last one shown.
    std::string active = windows_->list()->activeUuid;
    {
        std::lock_guard lk(appsMutex_);
        bool activeChosen = false, shownAlive = false;
        for (const auto& u : appWindows_) {
            activeChosen |= u == active;
            shownAlive |= u == shownUuid_;
        }
        if (activeChosen) shownUuid_ = active;
        else if (!shownAlive) shownUuid_ = appWindows_.empty() ? std::string() : appWindows_.front();
    }
    WindowFrame wf;
    if (shownUuid_.empty() || !winCap_->acquire(shownUuid_, wf)) return;
    PlaneInfo& p = o.planes[0];
    o.num_planes = 1;
    p.fourcc = wf.fourcc;
    p.modifier = wf.modifier;
    p.width = wf.width;
    p.height = wf.height;
    p.num_fb_planes = wf.planes;
    for (uint32_t i = 0; i < wf.planes && i < kMaxFbPlanes; ++i) {
        p.fd_index[i] = static_cast<int32_t>(frame.fds.size());
        frame.fds.emplace_back(wf.fds[i]);
        p.offsets[i] = wf.offsets[i];
        p.pitches[i] = wf.pitches[i];
    }
    p.src_x = wf.cropX << 16;
    p.src_y = wf.cropY << 16;
    p.src_w = wf.cropW << 16;
    p.src_h = wf.cropH << 16;
    // Fit the window into the video, keeping its shape (a full-screen game fills it exactly).
    double sc = std::min(static_cast<double>(encW_) / wf.cropW, static_cast<double>(encH_) / wf.cropH);
    uint32_t w = std::min(encW_, static_cast<uint32_t>(std::lround(wf.cropW * sc)));
    uint32_t h = std::min(encH_, static_cast<uint32_t>(std::lround(wf.cropH * sc)));
    p.crtc_x = static_cast<int32_t>((encW_ - w) / 2);
    p.crtc_y = static_cast<int32_t>((encH_ - h) / 2);
    p.crtc_w = w;
    p.crtc_h = h;
    p.rotation = DRM_MODE_ROTATE_0;
    p.alpha = 0xffff;
    p.type = kPrimary;
    p.blend = kBlendNone;  // a window's transparent corners/shadow show as black, like any player would
#endif
}

void Engine::configureRing() {
    double mbps = video_.bitrate() / 1e6 + (cfg_.audioBitrateKbps / 1000.0) * 2;
    ring_.configure(static_cast<int64_t>(cfg_.replaySeconds) * 1000000, cfg_.replayBudgetBytes(mbps));
}

void Engine::applyLive(const Config& cfg, const std::string& clipsDir) {
    cfg_.replaySeconds = cfg.replaySeconds;
    cfg_.replayMaxMb = cfg.replayMaxMb;
    cfg_.container = cfg.container;
    cfg_.notifications = cfg.notifications;
    cfg_.instantReplay = cfg.instantReplay;
    cfg_.tray = cfg.tray;
    {
        std::lock_guard lk(appsMutex_);
        apps_ = cfg.apps;
    }
    windowsChanged();
    clipsDir_ = clipsDir;
    configureRing();
    std::lock_guard lk(statusMutex_);
    status_.clipsDir = clipsDir_;
}

void Engine::onPacket(EncodedPacket&& p) {
    {
        std::lock_guard lk(tracksMutex_);  // also orders against recording start/stop
        if (rec_) rec_->push(p);
    }
    ring_.push(std::move(p));
}

void Engine::captureLoop() {
    pthread_setname_np(pthread_self(), "ls-capture");
    if (!gpu_->makeCurrent()) {
        std::lock_guard lk(statusMutex_);
        status_.state = "error: cannot use the GPU context on the capture thread";
        LS_ERROR("capture: eglMakeCurrent failed");
        return;
    }
    KmsFrame frame, appFrame;
    std::vector<EncodedPacket> packets;
    uint64_t tick = 0;
    const bool apps = cfg_.appsMode();
    int64_t nextDue = 0;
    int64_t lastFrameUs = 0;
    int64_t statWindowStart = monotonicUs();
    uint64_t statFrames = 0;
    double costSum = 0;
    uint64_t missed = 0, encoded = 0;
    int consecutiveErrors = 0;

    auto setState = [&](const std::string& s) {
        std::lock_guard lk(statusMutex_);
        if (status_.state != s) {
            status_.state = s;
            if (s != "capturing") LS_WARN("capture: %s", s.c_str());
            else LS_INFO("capture: running");
        }
    };

    while (run_) {
        // ---- pacing: the display's vblank, or a timer at the target rate ----
        int64_t t;
        if (vblank_.valid()) {
            t = vblank_.wait();
            if (t < 0) {  // display off / CRTC disabled: back off and re-detect
                setState("waiting for display");
                timespec ts{0, 200 * 1000000};
                nanosleep(&ts, nullptr);
                if (!vblank_.open(device_.cardPath, crtcIndex_)) continue;
                continue;
            }
        } else {
            int64_t period = static_cast<int64_t>(1e6 / std::max(1.0, encFps_));
            if (nextDue == 0) nextDue = monotonicUs();
            nextDue += period;
            int64_t now = monotonicUs();
            if (nextDue < now - period) nextDue = now;
            timespec ts{static_cast<time_t>(nextDue / 1000000), static_cast<long>((nextDue % 1000000) * 1000)};
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr);
            t = nextDue;
        }
        if (vblank_.valid() && encFps_ < refreshHz_ * 0.995) {
            // Fewer frames than the refresh rate: take the vblanks closest to an even cadence.
            int64_t period = static_cast<int64_t>(1e6 / encFps_);
            int64_t half = static_cast<int64_t>(5e5 / refreshHz_);
            if (nextDue == 0) nextDue = t;
            if (t + half < nextDue) continue;
            nextDue += period;
            if (nextDue < t) nextDue = t + period;
        }
        if (lastFrameUs && encFps_ > 0) {
            double gap = (t - lastFrameUs) * encFps_ / 1e6;
            if (gap > 1.5 && gap < 1000 && refreshHz_ * 0.995 <= encFps_) missed += static_cast<uint64_t>(gap - 0.5);
        }
        if (t <= lastFrameUs) continue;  // timestamps must strictly increase

        const int64_t workStart = monotonicUs();
        std::string err;
        // Recording apps, the display itself is only needed to notice mode changes: look a few times a second.
        const bool needSnapshot = !apps || frame.snap.num_outputs == 0 || tick++ % 30 == 0;
        if (needSnapshot && !kms_.snapshot(frame, err)) {
            setState("error: " + err);
            if (++consecutiveErrors > 3) {
                // Helper died or lost permission: restart it, with back-off.
                timespec ts{1, 0};
                nanosleep(&ts, nullptr);
                std::string e2;
                if (!kms_.start(device_.cardPath, e2)) setState("error: " + e2);
            }
            continue;
        }
        const OutputInfo* out = frame.findOutput(crtcId_);
        if (!out || out->num_planes == 0) {
            setState("waiting for display");
            if (!out && ++consecutiveErrors > 30) {
                // CRTC reassigned (hotplug, monitor re-arranged): find our monitor again.
                std::string e2;
                if (selectOutput(e2)) vblank_.open(device_.cardPath, crtcIndex_);
                consecutiveErrors = 0;
            }
            continue;
        }

        // ---- format changes: monitor mode, HDR toggled ----
        Transfer tf = out->hdr.present && out->hdr.eotf == 2 ? Transfer::Pq : out->hdr.present && out->hdr.eotf == 3 ? Transfer::Hlg : Transfer::Sdr;
        if (apps) tf = Transfer::Sdr;
        uint32_t wantW = cfg_.videoWidth() ? cfg_.videoWidth() : (out->mode_w & ~1u);
        uint32_t wantH = cfg_.videoHeight() ? cfg_.videoHeight() : (out->mode_h & ~1u);
        double hz = out->refresh_mhz / 1000.0;
        bool fpsChanged = std::fabs(cfg_.videoFps(hz) - encFps_) > 0.5;
        if (tf != srcTransfer_ || wantW != encW_ || wantH != encH_ || fpsChanged) {
            LS_INFO("display: format changed (%ux%u @ %.2f Hz, %s): restarting the encoder", out->mode_w, out->mode_h, hz,
                    tf == Transfer::Pq ? "HDR PQ" : tf == Transfer::Hlg ? "HDR HLG" : "SDR");
            std::vector<EncodedPacket> tail;
            video_.flush(tail);
            for (auto& p : tail) onPacket(std::move(p));
            if (!setupVideo(*out, err)) {
                setState("error: " + err);
                timespec ts{1, 0};
                nanosleep(&ts, nullptr);
                continue;
            }
            nextDue = 0;
            lastFrameUs = 0;
        }

        packets.clear();
        if (apps) buildAppFrame(appFrame, *out);
        const KmsFrame& src = apps ? appFrame : frame;
        const OutputInfo& srcOut = apps ? appFrame.snap.outputs[0] : *out;
        if (!video_.encode(*gpu_, src, srcOut, convert_, t, packets, err)) {
            setState("error: " + err);
            ++consecutiveErrors;
            continue;
        }
        consecutiveErrors = 0;
        setState("capturing");
        if (video_.takeTrackUpdate()) {
            // Must be in place before the packets that need it can be saved.
            std::lock_guard lk(tracksMutex_);
            tracks_[0] = video_.track();
            trackReady_ = true;
            if (rec_ && rec_->needOpen) {  // a recording started before the first keyframe: create its file now
                std::string err;
                if (!rec_->writer.open(rec_->path, rec_->container, tracks_, err)) {
                    LS_ERROR("recording: %s", err.c_str());
                    rec_->failed = true;
                }
                rec_->needOpen = false;
            }
        }
        for (auto& p : packets) onPacket(std::move(p));
        lastFrameUs = t;
        ++encoded;
        ++statFrames;
        costSum += (monotonicUs() - workStart) / 1000.0;

        int64_t now = monotonicUs();
        if (now - statWindowStart >= 1000000) {
            std::lock_guard lk(statusMutex_);
            status_.measuredFps = statFrames * 1e6 / static_cast<double>(now - statWindowStart);
            status_.avgFrameCostMs = statFrames ? costSum / statFrames : 0;
            status_.framesEncoded = encoded;
            status_.framesMissed = missed;
            statWindowStart = now;
            statFrames = 0;
            costSum = 0;
        }
    }
    std::vector<EncodedPacket> tail;
    video_.flush(tail);
    for (auto& p : tail) onPacket(std::move(p));
    gpu_->releaseCurrent();
}

std::vector<TrackInfo> Engine::tracks() const {
    std::lock_guard lk(tracksMutex_);
    return tracks_;
}

std::string Engine::clipPath(const char* kind) const {
    time_t now = time(nullptr);
    tm t;
    localtime_r(&now, &t);
    char name[128];
    std::snprintf(name, sizeof name, "%s %04d-%02d-%02d %02d-%02d-%02d.%s", kind, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                  t.tm_hour, t.tm_min, t.tm_sec, cfg_.container.c_str());
    return clipsDir_ + "/" + name;
}

std::string Engine::saveReplay(int seconds, std::string& error) {
    auto pkts = ring_.snapshot(seconds > 0 ? static_cast<int64_t>(seconds) * 1000000 : 0);
    if (pkts.empty()) {
        error = "the replay buffer is empty";
        return {};
    }
    if (!makeDirs(clipsDir_)) {
        error = "cannot create " + clipsDir_;
        return {};
    }
    return FileWriter::writeSnapshot(clipPath("Replay"), cfg_.container, tracks(), pkts, error);
}

bool Engine::recording() const {
    std::lock_guard lk(tracksMutex_);
    return rec_ != nullptr;
}

std::string Engine::startRecording(std::string& error) {
    std::lock_guard lk(tracksMutex_);
    if (rec_) {
        error = "already recording";
        return {};
    }
    if (!makeDirs(clipsDir_)) {
        error = "cannot create " + clipsDir_;
        return {};
    }
    auto r = std::make_unique<RecordQueue>();
    r->path = clipPath("Recording");
    r->container = cfg_.container;
    // The file's codec header must be the encoder's real stream headers, known from its first keyframe. Capture
    // that has only just started (instant replay off) hasn't produced one yet: the file is created when it has.
    if (trackReady_) {
        if (!r->writer.open(r->path, cfg_.container, tracks_, error)) return {};
    } else {
        r->needOpen = true;
    }
    // Start at the latest keyframe already in the replay buffer: recording begins "now", not at the next keyframe.
    auto seed = ring_.fromLastKeyframe();
    for (const auto& p : seed)
        if (p.track == 0 && p.key) {
            r->writer.setStart(p.ptsUs);
            break;
        }
    for (auto& p : seed) r->q.push_back(p);
    r->startUs = monotonicUs();
    RecordQueue* raw = r.get();
    r->th = std::thread([raw] {
        pthread_setname_np(pthread_self(), "ls-record");
        raw->run();
    });
    rec_ = std::move(r);
    std::lock_guard sl(statusMutex_);
    status_.recording = true;
    status_.recordingPath = rec_->path;
    return rec_->path;
}

std::string Engine::stopRecording(std::string& error) {
    std::unique_ptr<RecordQueue> r;
    {
        std::lock_guard lk(tracksMutex_);
        r = std::move(rec_);
    }
    if (!r) {
        error = "not recording";
        return {};
    }
    {
        std::lock_guard lk(r->m);
        r->stop = true;
    }
    r->cv.notify_one();
    r->th.join();
    {
        std::lock_guard sl(statusMutex_);
        status_.recording = false;
        status_.recordingPath.clear();
    }
    if (r->failed) {
        error = "writing the recording failed (disk full?)";
        r->writer.abort();
        return {};
    }
    return r->writer.finish(error);
}

EngineStatus Engine::status() const {
    EngineStatus s;
    {
        std::lock_guard lk(statusMutex_);
        s = status_;
    }
    s.replayHeldS = ring_.heldUs() / 1e6;
    s.replayMb = ring_.bytes() / 1048576.0;
    {
        std::lock_guard lk(tracksMutex_);
        if (rec_) s.recordingS = (monotonicUs() - rec_->startUs) / 1e6;
    }
    return s;
}

}  // namespace ls
