// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — the capture engine: display selection, the vblank-paced capture/encode thread, audio tracks, the
// replay ring, live recording and clip saving.
#pragma once

#include "../audio/app_audio.hpp"
#include "../audio/pw_capture.hpp"
#include "../capture/windows.hpp"
#include "../capture/kms_client.hpp"
#include "../encode/audio_encoder.hpp"
#include "../encode/video_encoder.hpp"
#include "../gpu/converter.hpp"
#include "../replay/ring.hpp"
#include "../replay/writer.hpp"
#include "config.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ls {

struct EngineStatus {
    bool running = false;
    std::string state;          // "capturing", "waiting for display", "error: ..."
    std::string monitor;
    uint32_t width = 0, height = 0;
    double fps = 0, measuredFps = 0;
    std::string codec;
    bool hdr = false;
    double bitrateMbps = 0;
    double replayHeldS = 0;
    double replayMb = 0;
    bool recording = false;
    double recordingS = 0;
    std::string recordingPath;
    std::string clipsDir;
    double avgFrameCostMs = 0;  // capture thread time per frame (snapshot + GPU convert + submit)
    uint64_t framesEncoded = 0, framesMissed = 0;
    std::vector<std::string> audioTracks;
};

class Engine {
public:
    explicit Engine(Config cfg, std::string clipsDir);
    ~Engine();

    bool start(std::string& error);
    void stop();
    // Settings that take effect without restarting capture: replay length/RAM, container, clips folder.
    // Called on the control thread (the same thread that saves and starts recordings).
    void applyLive(const Config& cfg, const std::string& clipsDir);
    void configureRing();
    // "Record selected apps": the desktop's windows (owned by the caller, outlives the engine; may be null).
    void setWindowTracker(WindowTracker* t) { windows_ = t; }
    // Windows or the chosen apps changed: follow them (any thread).
    void windowsChanged();

    // Saves the last `seconds` (<= 0: whole buffer). Returns the file path, or "" with `error`.
    std::string saveReplay(int seconds, std::string& error);
    std::string startRecording(std::string& error);
    std::string stopRecording(std::string& error);
    bool recording() const;

    EngineStatus status() const;

private:
    struct RecordQueue;

    void captureLoop();
    bool setupVideo(const proto::OutputInfo& out, std::string& error);
    void setupAudio();
    void onPacket(EncodedPacket&& p);
    bool selectOutput(std::string& error);
    std::string clipPath(const char* kind) const;
    std::vector<TrackInfo> tracks() const;
    bool startWindowCapture(std::string& error);
    // Builds a one-plane frame from the window to show (letterboxed into the encoder size); no plane = black.
    void buildAppFrame(KmsFrame& frame, const proto::OutputInfo& display);

    Config cfg_;
    std::string clipsDir_;

    DisplayDevice device_;
    std::string outputName_;
    uint32_t crtcId_ = 0, crtcIndex_ = 0;
    double refreshHz_ = 60;

    KmsClient kms_;
    VblankWaiter vblank_;
    std::unique_ptr<GpuConverter> gpu_;
    VideoEncoder video_;
    ConvertParams convert_;
    uint32_t encW_ = 0, encH_ = 0;
    double encFps_ = 0;
    Transfer srcTransfer_ = Transfer::Sdr;
    bool encHdr_ = false;

    WindowTracker* windows_ = nullptr;
    std::unique_ptr<class WindowCapture> winCap_;
    std::unique_ptr<AppAudioCapture> appAudio_;
    mutable std::mutex appsMutex_;
    std::vector<AppChoice> apps_;
    std::vector<std::string> appWindows_;  // uuids of the chosen apps' windows, in window-list order
    std::string shownUuid_;                // capture thread: the window being recorded

    std::vector<std::unique_ptr<PwCapture>> captures_;
    std::vector<std::unique_ptr<AudioEncoder>> audioEncoders_;
    std::vector<std::string> audioTitles_;

    ReplayRing ring_;
    mutable std::mutex tracksMutex_;
    std::vector<TrackInfo> tracks_;
    bool trackReady_ = false;  // tracks_[0] carries the encoder's real stream headers (from its first keyframe)

    std::unique_ptr<RecordQueue> rec_;

    std::thread thread_;
    std::atomic<bool> run_{false};
    mutable std::mutex statusMutex_;
    EngineStatus status_;
};

}  // namespace ls
