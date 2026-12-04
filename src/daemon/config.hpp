// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — configuration (~/.config/lightstop/lightstop.conf, simple "key = value" lines).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ls {

// One application chosen for "record selected apps": its video is recorded, its audio optionally.
struct AppChoice {
    std::string id;     // desktop file name, or the window class when the app has none
    bool audio = true;
    bool operator==(const AppChoice& o) const { return id == o.id && audio == o.audio; }
};

struct Config {
    std::string clipsDir;            // empty = automatic (see paths.hpp)
    std::string monitor = "auto";    // connector name or "auto"
    std::string capture = "screen";  // screen | apps (only the windows of `apps`, with their audio)
    std::vector<AppChoice> apps;
    // Quality preset: performance | balanced | maximum | custom. Only custom uses fps, resolution and bitrate
    // below (they stay stored, so switching back to custom restores them).
    std::string preset = "balanced";
    double fps = 0;                  // 0 = native refresh rate
    uint32_t width = 0, height = 0;  // 0 = native resolution
    std::string codec = "auto";      // auto | h264 | hevc | av1
    std::string hdr = "auto";        // auto | on | off
    double bitrateMbps = 0;          // 0 = automatic
    int replaySeconds = 120;
    int replayMaxMb = 0;             // 0 = automatic (from length, bitrate and RAM), -1 = no limit
    std::string container = "mp4";   // mp4 | mkv
    bool cursor = true;
    bool desktopAudio = true;
    std::string desktopAudioDevice;
    bool microphone = false;
    std::string microphoneDevice;
    int audioBitrateKbps = 192;
    double sdrWhiteNits = 203;       // BT.2408 reference white; used when converting between SDR and HDR
    bool notifications = true;
    bool instantReplay = true;       // keep the replay buffer running; off = capture only while recording
    bool tray = true;
    // Hotkeys in Lightstop's key text ("Alt+F10"); "" = none. Set in the app, registered with the desktop.
    std::string hotkeySave = "Alt+F10";
    std::string hotkeyRecord = "Alt+F9";
    std::string hotkeyReplay = "Alt+Shift+F10";                // the app keeps a tray icon (it also decides whether closing hides)

    std::string path;                // file this was loaded from

    // Loads `path` (writing a commented default file if it does not exist). Unknown keys and bad values are
    // reported in `warnings` and ignored, never fatal.
    static Config load(const std::string& path, std::string& warnings);
    static std::string defaultPath();
    // Writes every setting to `path` as a commented file (the same layout as the default one). Atomic.
    bool save(const std::string& path, std::string& error) const;
    // Settings that need capture to restart when they change (everything that shapes the video or audio).
    bool captureEquals(const Config& o) const;

    // What capture actually uses, after the preset.
    bool custom() const { return preset == "custom"; }
    bool appsMode() const { return capture == "apps"; }
    // The app list itself applies live; only whether an app audio track exists needs a capture restart.
    bool anyAppAudio() const {
        for (const auto& a : apps) if (a.audio) return true;
        return false;
    }
    uint32_t videoWidth() const { return custom() ? width : 0; }
    uint32_t videoHeight() const { return custom() ? height : 0; }
    double videoFps(double refreshHz) const;      // never above the refresh rate (frames come from vblank)
    double videoBitrateMbps() const { return custom() ? bitrateMbps : 0; }
    // Replay buffer RAM budget in bytes for a stream of `mbps` total.
    size_t replayBudgetBytes(double mbps) const;
};

// "id:audio, id2" <-> list (the config file's apps value).
std::string formatApps(const std::vector<AppChoice>& apps);
std::vector<AppChoice> parseApps(const std::string& text);

}  // namespace ls
