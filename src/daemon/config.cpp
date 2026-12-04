// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "config.hpp"

#include "../common/keys.hpp"
#include "../common/util.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <cstdio>

namespace ls {

namespace {

std::string fmtNum(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", v);
    return b;
}

}  // namespace

std::string formatApps(const std::vector<AppChoice>& apps) {
    std::string o;
    for (const AppChoice& a : apps) {
        if (!o.empty()) o += ", ";
        o += a.id + (a.audio ? ":audio" : "");
    }
    return o;
}

std::vector<AppChoice> parseApps(const std::string& text) {
    std::vector<AppChoice> out;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t comma = text.find(',', pos);
        std::string item = text.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = comma == std::string::npos ? text.size() + 1 : comma + 1;
        size_t a = item.find_first_not_of(" \t"), b = item.find_last_not_of(" \t");
        if (a == std::string::npos) continue;
        item = item.substr(a, b - a + 1);
        AppChoice c;
        c.audio = false;
        if (item.size() > 6 && item.compare(item.size() - 6, 6, ":audio") == 0) {
            c.audio = true;
            item.resize(item.size() - 6);
        }
        c.id = item;
        bool dup = false;
        for (const auto& e : out) dup |= e.id == c.id;
        if (!c.id.empty() && !dup) out.push_back(c);
    }
    return out;
}

namespace {

// The file layout, with the values of `c`. Used for the default file and for saving from the app.
std::string render(const Config& c) {
    std::string res = c.width && c.height ? std::to_string(c.width) + "x" + std::to_string(c.height) : "native";
    std::string o;
    o += "# Lightstop configuration. The Lightstop app edits this file; you can too (then run `lightstop reload`).\n\n";
    o += "# Where clips go. Empty = automatic: /home/replay, or ~/.var/replay (with a ~/replay shortcut) when\n";
    o += "# /home/replay already exists and is not Lightstop's.\n";
    o += "clips_dir = " + c.clipsDir + "\n\n";
    o += "# Which monitor to capture: a connector name such as DP-1, HDMI-A-1, eDP-1 (see `lightstop monitors`),\n";
    o += "# or auto (the largest lit monitor).\n";
    o += "monitor = " + c.monitor + "\n\n";
    o += "# What to record: screen (everything), or apps (only the windows of the apps listed, following the\n";
    o += "# focused one; \":audio\" also records that app's sound). Example: apps = Minecraft* 1.21.11:audio, firefox\n";
    o += "capture = " + c.capture + "\n";
    o += "apps = " + formatApps(c.apps) + "\n\n";
    o += "# Quality: performance, balanced, maximum, or custom (custom uses resolution, fps and bitrate_mbps).\n";
    o += "preset = " + c.preset + "\n\n";
    o += "# Custom only. native = the monitor's own resolution and refresh rate. Otherwise e.g. 1920x1080, 60.\n";
    o += "resolution = " + res + "\n";
    o += "fps = " + (c.fps > 0 ? fmtNum(c.fps) : std::string("native")) + "\n\n";
    o += "# Video codec: auto (H.264 for SDR, HEVC 10-bit for HDR), h264, hevc, av1.\n";
    o += "codec = " + c.codec + "\n";
    o += "# HDR: auto records HDR when the monitor is in HDR mode; off tone maps HDR to SDR; on forces 10-bit HDR.\n";
    o += "hdr = " + c.hdr + "\n";
    o += "# Custom only: video bitrate in Mbit/s, or auto.\n";
    o += "bitrate_mbps = " + (c.bitrateMbps > 0 ? fmtNum(c.bitrateMbps) : std::string("auto")) + "\n\n";
    o += "# Instant replay: on/off, its length in seconds, and the RAM it may use (MB, auto or unlimited).\n";
    o += "instant_replay = " + std::string(c.instantReplay ? "true" : "false") + "\n";
    o += "replay_seconds = " + std::to_string(c.replaySeconds) + "\n";
    o += "replay_max_mb = " + (c.replayMaxMb == 0 ? std::string("auto") : c.replayMaxMb < 0 ? std::string("unlimited") : std::to_string(c.replayMaxMb)) + "\n\n";
    o += "# mp4 or mkv.\n";
    o += "container = " + c.container + "\n";
    o += "cursor = " + std::string(c.cursor ? "true" : "false") + "\n\n";
    o += "# Audio: desktop (what you hear) and microphone, each its own track. Empty device = system default.\n";
    o += "desktop_audio = " + std::string(c.desktopAudio ? "true" : "false") + "\n";
    o += "desktop_audio_device = " + c.desktopAudioDevice + "\n";
    o += "microphone = " + std::string(c.microphone ? "true" : "false") + "\n";
    o += "microphone_device = " + c.microphoneDevice + "\n";
    o += "audio_bitrate_kbps = " + std::to_string(c.audioBitrateKbps) + "\n\n";
    o += "# Reference white in cd/m2 used when converting between SDR and HDR (BT.2408 default: 203).\n";
    o += "sdr_white_nits = " + fmtNum(c.sdrWhiteNits) + "\n\n";
    o += "# Desktop notification when a clip is saved or a recording starts/stops.\n";
    o += "notifications = " + std::string(c.notifications ? "true" : "false") + "\n";
    o += "# The app's icon in the system tray (closing the window then keeps the app in the tray).\n";
    o += "tray = " + std::string(c.tray ? "true" : "false") + "\n\n";
    o += "# Hotkeys, e.g. Alt+F10, Ctrl+Shift+S, F8; none to have no key. Easiest to set in the Lightstop app.\n";
    o += "hotkey_save_replay = " + (c.hotkeySave.empty() ? std::string("none") : c.hotkeySave) + "\n";
    o += "hotkey_toggle_recording = " + (c.hotkeyRecord.empty() ? std::string("none") : c.hotkeyRecord) + "\n";
    o += "hotkey_toggle_replay = " + (c.hotkeyReplay.empty() ? std::string("none") : c.hotkeyReplay) + "\n";
    return o;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r");
    return s.substr(a, b - a + 1);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool parseBool(const std::string& v, bool& out) {
    std::string l = lower(v);
    if (l == "true" || l == "yes" || l == "on" || l == "1") return out = true, true;
    if (l == "false" || l == "no" || l == "off" || l == "0") return out = false, true;
    return false;
}

bool parseNumber(const std::string& v, double& out) {
    char* end = nullptr;
    out = std::strtod(v.c_str(), &end);
    return end && *end == 0 && !v.empty();
}

}  // namespace

std::string Config::defaultPath() { return configDir() + "/lightstop.conf"; }

Config Config::load(const std::string& path, std::string& warnings) {
    Config c;
    c.path = path;
    std::ifstream in(path);
    if (!in) {
        makeDirs(path.substr(0, path.rfind('/')));
        std::ofstream outf(path);
        outf << render(c);
        return c;
    }
    std::string line;
    int lineNo = 0;
    auto warn = [&](const std::string& m) { warnings += path + ":" + std::to_string(lineNo) + ": " + m + "\n"; };
    while (std::getline(in, line)) {
        ++lineNo;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) {
            warn("expected key = value");
            continue;
        }
        std::string key = lower(trim(t.substr(0, eq)));
        std::string val = trim(t.substr(eq + 1));
        size_t hash = val.find(" #");
        if (hash != std::string::npos) val = trim(val.substr(0, hash));
        std::string lv = lower(val);
        double num = 0;
        bool b = false;
        if (key == "clips_dir") c.clipsDir = expandHome(val);
        else if (key == "monitor") c.monitor = val.empty() ? "auto" : val;
        else if (key == "capture") {
            if (lv == "screen" || lv == "apps") c.capture = lv;
            else warn("capture must be screen or apps");
        } else if (key == "apps") c.apps = parseApps(val);
        else if (key == "preset") {
            if (lv == "performance" || lv == "balanced" || lv == "maximum" || lv == "custom") c.preset = lv;
            else warn("preset must be performance, balanced, maximum or custom");
        } else if (key == "fps") {
            if (lv == "native" || lv == "auto" || lv.empty()) c.fps = 0;
            else if (parseNumber(val, num) && num >= 1 && num <= 1000) c.fps = num;
            else warn("fps must be native or a number between 1 and 1000");
        } else if (key == "resolution") {
            unsigned w = 0, h = 0;
            if (lv == "native" || lv == "auto" || lv.empty()) c.width = c.height = 0;
            else if (std::sscanf(lv.c_str(), "%ux%u", &w, &h) == 2 && w >= 16 && h >= 16 && w <= 16384 && h <= 16384) {
                c.width = w & ~1u;
                c.height = h & ~1u;
            } else warn("resolution must be native or WIDTHxHEIGHT");
        } else if (key == "codec") {
            if (lv == "auto" || lv == "h264" || lv == "hevc" || lv == "av1") c.codec = lv;
            else if (lv == "h265") c.codec = "hevc";
            else warn("codec must be auto, h264, hevc or av1");
        } else if (key == "hdr") {
            if (lv == "auto" || lv == "on" || lv == "off") c.hdr = lv;
            else if (parseBool(lv, b)) c.hdr = b ? "on" : "off";
            else warn("hdr must be auto, on or off");
        } else if (key == "bitrate_mbps") {
            if (lv == "auto" || lv.empty()) c.bitrateMbps = 0;
            else if (parseNumber(val, num) && num >= 0.1 && num <= 4000) c.bitrateMbps = num;
            else warn("bitrate_mbps must be auto or 0.1-4000");
        } else if (key == "replay_seconds") {
            if (parseNumber(val, num) && num >= 1 && num <= 86400) c.replaySeconds = static_cast<int>(num);
            else warn("replay_seconds must be 1-86400");
        } else if (key == "replay_max_mb") {
            if (lv == "auto" || lv.empty()) c.replayMaxMb = 0;
            else if (lv == "unlimited" || lv == "none" || lv == "-1") c.replayMaxMb = -1;
            else if (parseNumber(val, num) && num >= 16 && num <= 16777216) c.replayMaxMb = static_cast<int>(num);
            else warn("replay_max_mb must be auto, unlimited or a size in MB");
        } else if (key == "container") {
            if (lv == "mp4" || lv == "mkv") c.container = lv;
            else warn("container must be mp4 or mkv");
        } else if (key == "cursor") {
            if (!parseBool(val, c.cursor)) warn("cursor must be true or false");
        } else if (key == "desktop_audio") {
            if (!parseBool(val, c.desktopAudio)) warn("desktop_audio must be true or false");
        } else if (key == "desktop_audio_device") c.desktopAudioDevice = val;
        else if (key == "microphone") {
            if (!parseBool(val, c.microphone)) warn("microphone must be true or false");
        } else if (key == "microphone_device") c.microphoneDevice = val;
        else if (key == "audio_bitrate_kbps") {
            if (parseNumber(val, num) && num >= 32 && num <= 512) c.audioBitrateKbps = static_cast<int>(num);
            else warn("audio_bitrate_kbps must be 32-512");
        } else if (key == "sdr_white_nits") {
            if (parseNumber(val, num) && num >= 40 && num <= 1000) c.sdrWhiteNits = num;
            else warn("sdr_white_nits must be 40-1000");
        } else if (key == "notifications") {
            if (!parseBool(val, c.notifications)) warn("notifications must be true or false");
        } else if (key == "instant_replay") {
            if (!parseBool(val, c.instantReplay)) warn("instant_replay must be true or false");
        } else if (key == "tray") {
            if (!parseBool(val, c.tray)) warn("tray must be true or false");
        } else if (key == "hotkey_save_replay" || key == "hotkey_toggle_recording" || key == "hotkey_toggle_replay") {
            bool ok = true;
            std::string k = normalizeKeyText(val, ok);
            if (!ok) warn("'" + val + "' is not a key (examples: Alt+F10, Ctrl+Shift+S, none)");
            else (key == "hotkey_save_replay" ? c.hotkeySave : key == "hotkey_toggle_recording" ? c.hotkeyRecord : c.hotkeyReplay) = k;
        } else warn("unknown key '" + key + "'");
    }
    return c;
}

bool Config::save(const std::string& p, std::string& error) const {
    makeDirs(p.substr(0, p.rfind('/')));
    std::string tmp = p + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << render(*this);
        if (!out.flush()) {
            error = "cannot write " + tmp;
            return false;
        }
    }
    if (std::rename(tmp.c_str(), p.c_str()) != 0) {
        error = "cannot replace " + p;
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool Config::captureEquals(const Config& o) const {
    return monitor == o.monitor && capture == o.capture && anyAppAudio() == o.anyAppAudio() && preset == o.preset && fps == o.fps && width == o.width && height == o.height && codec == o.codec &&
           hdr == o.hdr && bitrateMbps == o.bitrateMbps && cursor == o.cursor && desktopAudio == o.desktopAudio &&
           desktopAudioDevice == o.desktopAudioDevice && microphone == o.microphone &&
           microphoneDevice == o.microphoneDevice && audioBitrateKbps == o.audioBitrateKbps &&
           sdrWhiteNits == o.sdrWhiteNits;
}

double Config::videoFps(double refreshHz) const {
    double want = refreshHz;
    if (custom() && fps > 0) want = fps;
    else if (preset == "performance") want = 60;
    return refreshHz > 0 ? std::min(want, refreshHz) : want;
}

size_t Config::replayBudgetBytes(double mbps) const {
    if (replayMaxMb < 0) return SIZE_MAX;
    if (replayMaxMb > 0) return static_cast<size_t>(replayMaxMb) << 20;
    // Automatic: the configured length at this bitrate with room for busy scenes (VBR peaks), capped at half the
    // RAM so a long buffer on a small machine shortens instead of swapping.
    double need = mbps * 1e6 / 8 * replaySeconds * 1.6 + (64 << 20);
    double ram = 0;
    if (FILE* f = std::fopen("/proc/meminfo", "r")) {
        char line[128];
        while (std::fgets(line, sizeof line, f))
            if (std::sscanf(line, "MemTotal: %lf kB", &ram) == 1) break;
        std::fclose(f);
    }
    double cap = ram > 0 ? ram * 1024 / 2 : 4.0 * (1 << 30);
    return static_cast<size_t>(std::max(64.0 * (1 << 20), std::min(need, cap)));
}

}  // namespace ls
