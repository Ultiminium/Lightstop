// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — video of single windows (KDE Plasma: zkde_screencast_unstable_v1 + PipeWire, zero-copy DMA-BUF).
//
// KWin renders each requested window into its own PipeWire stream, also while the window is covered by others.
// Frames stay on the GPU: the converter imports the DMA-BUFs exactly like KMS framebuffers.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct wl_display;
struct wl_registry;
struct zkde_screencast_unstable_v1;
struct pw_thread_loop;
struct pw_context;
struct pw_core;

namespace ls {

// One window frame. The buffer stays ours until the next acquire() of the same window; the fds are duplicates
// the caller owns and closes.
struct WindowFrame {
    int fds[4] = {-1, -1, -1, -1};
    uint32_t offsets[4] = {}, pitches[4] = {};
    uint32_t planes = 0;
    uint32_t fourcc = 0;  // DRM fourcc
    uint64_t modifier = 0;
    uint32_t width = 0, height = 0;                    // buffer size
    uint32_t cropX = 0, cropY = 0, cropW = 0, cropH = 0;  // the window's pixels inside it
    uint64_t sequence = 0;                             // increases with every new frame
};

class WindowCapture {
public:
    WindowCapture();
    ~WindowCapture();
    WindowCapture(const WindowCapture&) = delete;
    WindowCapture& operator=(const WindowCapture&) = delete;

    // `modifiers`: per DRM fourcc, the modifiers the GPU converter can import.
    bool start(const std::map<uint32_t, std::vector<uint64_t>>& modifiers, std::string& error);
    void stop();
    bool running() const { return th_.joinable(); }

    // Keeps streams open for exactly these windows (opens new ones, closes the rest).
    void setWindows(const std::vector<std::string>& uuids, bool cursor);
    // The newest frame of `uuid`; false while it has none yet.
    bool acquire(const std::string& uuid, WindowFrame& out);

    // Internal (called from protocol callbacks).
    struct Stream;
    void connectFromWayland(Stream& s, uint64_t serial, uint32_t nodeId);
    uint32_t screencastVersionForStreams() const;

private:
    void threadMain();
    void runOnThread(std::function<void()> fn);
    void openStream(const std::string& uuid);
    void closeStream(Stream& s);

    wl_display* display_ = nullptr;
    wl_registry* registry_ = nullptr;
    zkde_screencast_unstable_v1* screencast_ = nullptr;
    uint32_t screencastVersion_ = 0;
    pw_thread_loop* pwLoop_ = nullptr;
    pw_context* pwCtx_ = nullptr;
    pw_core* pwCore_ = nullptr;
    std::map<uint32_t, std::vector<uint64_t>> modifiers_;
    bool cursor_ = true;

    std::thread th_;
    int wakeFd_ = -1;
    std::atomic<bool> run_{false};
    std::mutex cmdMutex_;
    std::vector<std::function<void()>> cmds_;

    std::mutex streamsMutex_;  // guards the map; frames are guarded by the PipeWire loop lock
    std::map<std::string, std::unique_ptr<Stream>> streams_;
};

}  // namespace ls
