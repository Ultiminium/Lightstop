// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — command-line entry point.
//
//   lightstop daemon [-v] [--config FILE]   run the capture daemon (normally started by the user service)
//   lightstop save [SECONDS]                save the instant replay (default: the whole buffer)
//   lightstop record [start|stop|toggle]    manual recording (default: toggle)
//   lightstop replay [on|off|toggle]        instant replay on/off (remembered)
//   lightstop reload                        re-read the config file
//   lightstop status                        what the daemon is doing
//   lightstop quit                          stop the daemon
//   lightstop monitors                      list monitors and GPUs (no daemon needed)
//   lightstop codecs                        list hardware encoders of each GPU (no daemon needed)
//   lightstop doctor                        check permissions, helper, VAAPI, PipeWire, clips folder
#include "../common/json.hpp"
#include "../common/util.hpp"
#include "config.hpp"
#include "engine.hpp"
#include "hotkeys.hpp"
#include "paths.hpp"

extern "C" {
#include <libavutil/log.h>
}
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <vector>

extern char** environ;

#ifndef LIGHTSTOP_VERSION
#define LIGHTSTOP_VERSION "0.1.0"
#endif

using namespace ls;

namespace {

// ---------------------------------------------------------------------------------------------------------------
// Control socket (line protocol: one request line, reply lines, server closes)
// ---------------------------------------------------------------------------------------------------------------

int connectControl() {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", controlSocketPath().c_str());
    if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int clientCommand(const std::string& line) {
    int fd = connectControl();
    if (fd < 0) {
        std::fprintf(stderr, "Lightstop is not running. Open the Lightstop app, or run `lightstop daemon &`.\n");
        return 3;
    }
    std::string req = line + "\n";
    if (write(fd, req.data(), req.size()) != static_cast<ssize_t>(req.size())) {
        close(fd);
        return 3;
    }
    shutdown(fd, SHUT_WR);
    std::string reply;
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) reply.append(buf, static_cast<size_t>(n));
    close(fd);
    // First line: "ok" or "error"; the rest is the message.
    size_t nl = reply.find('\n');
    std::string head = reply.substr(0, nl);
    std::string body = nl == std::string::npos ? "" : reply.substr(nl + 1);
    std::fputs(body.c_str(), head == "ok" ? stdout : stderr);
    return head == "ok" ? 0 : 1;
}

// ---------------------------------------------------------------------------------------------------------------
// Notifications
// ---------------------------------------------------------------------------------------------------------------

std::vector<pid_t> gChildren;

void notify(const Config& cfg, const std::string& title, const std::string& body, bool error = false) {
    if (!cfg.notifications) return;
    std::vector<std::string> args = {"notify-send", "--app-name=Lightstop", "--icon=media-record",
                                     error ? "--urgency=critical" : "--urgency=low", "--expire-time=3000", title, body};
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid;
    if (posix_spawnp(&pid, "notify-send", nullptr, nullptr, argv.data(), environ) == 0) gChildren.push_back(pid);
}

void reapChildren() {
    for (auto it = gChildren.begin(); it != gChildren.end();) {
        int st;
        if (waitpid(*it, &st, WNOHANG) != 0) it = gChildren.erase(it);
        else ++it;
    }
}

std::string fmtDuration(double s) {
    int t = static_cast<int>(std::lround(s));
    char b[32];
    if (t >= 3600) std::snprintf(b, sizeof b, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else std::snprintf(b, sizeof b, "%d:%02d", t / 60, t % 60);
    return b;
}

std::string baseName(const std::string& p) { return p.substr(p.rfind('/') + 1); }

// ---------------------------------------------------------------------------------------------------------------
// Daemon
// ---------------------------------------------------------------------------------------------------------------

std::string statusText(const Engine& e) {
    EngineStatus s = e.status();
    std::ostringstream o;
    o << "state:        " << s.state << "\n";
    o << "monitor:      " << s.monitor << "  " << s.width << "x" << s.height << " @ " << s.fps << " fps target, "
      << std::lround(s.measuredFps) << " fps measured\n";
    o << "video:        " << s.codec << ", " << (s.hdr ? "10-bit HDR (BT.2020 PQ)" : "8-bit SDR (BT.709)") << ", "
      << s.bitrateMbps << " Mbit/s\n";
    o << "audio:        ";
    if (s.audioTracks.empty()) o << "none";
    for (size_t i = 0; i < s.audioTracks.size(); ++i) o << (i ? ", " : "") << "track " << i + 1 << " " << s.audioTracks[i];
    o << "\n";
    o << "replay:       " << fmtDuration(s.replayHeldS) << " held, " << std::lround(s.replayMb) << " MB in RAM\n";
    o << "recording:    " << (s.recording ? "yes, " + fmtDuration(s.recordingS) + " -> " + s.recordingPath : std::string("no")) << "\n";
    o << "clips folder: " << s.clipsDir << "\n";
    char cost[64];
    std::snprintf(cost, sizeof cost, "%.2f ms/frame", s.avgFrameCostMs);
    o << "capture cost: " << cost << " on the capture thread, " << s.framesEncoded << " frames, " << s.framesMissed
      << " missed\n";
    return o.str();
}

// The daemon's state outside the engine. The engine exists only while capture runs: with instant replay off it is
// started for a recording and stopped after it. A capture that cannot start (no monitor yet, missing permission)
// is retried, and the reason is reported to the app instead of ending the daemon.
struct Daemon {
    std::string configPath;
    Config cfg;
    ClipsDir clips;
    WindowTracker windows;  // KDE: open windows + focus, for "record selected apps"; outlives the engine
    std::unique_ptr<Engine> engine;
    std::string engineError;
    int64_t nextRetryUs = 0;
    std::unique_ptr<Config> pendingCfg;  // capture settings waiting for the recording to end
    std::string lastClip;
    Hotkeys hotkeys;

    static std::string& hotkeyField(Config& c, const std::string& id) {
        return id == "save-replay" ? c.hotkeySave : id == "toggle-recording" ? c.hotkeyRecord : c.hotkeyReplay;
    }
    // Pushes changed keys to the desktop. Keys the desktop refuses (taken) are reported in the status.
    void applyHotkeys(const Config& next) {
        Config prev = cfg;
        for (const char* id : {"save-replay", "toggle-recording", "toggle-replay"}) {
            std::string want = hotkeyField(const_cast<Config&>(next), id);
            if (want == hotkeyField(prev, id) && hotkeys.problems().count(id) == 0) continue;
            std::string e;
            if (!hotkeys.bind(id, want, e) && hotkeys.editable()) LS_WARN("hotkeys: %s", e.c_str());
        }
    }

    bool recording() const { return engine && engine->recording(); }

    bool startEngine() {
        if (engine) return true;
        auto e = std::make_unique<Engine>(cfg, clips.path);
        e->setWindowTracker(windows.running() ? &windows : nullptr);
        std::string err;
        if (!e->start(err)) {
            e->stop();
            if (err != engineError) {
                LS_ERROR("capture: %s", err.c_str());
                notify(cfg, "Lightstop cannot capture", err, true);
            }
            engineError = err;
            nextRetryUs = monotonicUs() + 5000000;
            return false;
        }
        if (!engineError.empty()) LS_INFO("capture: working again");
        engineError.clear();
        engine = std::move(e);
        LS_INFO("ready: instant replay %s (keeps the last %d s)", cfg.instantReplay ? "on" : "off", cfg.replaySeconds);
        return true;
    }

    void stopEngine() {
        if (!engine) return;
        engine->stop();
        engine.reset();
    }

    // Brings capture in line with the settings: running when instant replay is on or a recording is going.
    void settle() {
        if (cfg.instantReplay && !engine && monotonicUs() >= nextRetryUs) startEngine();
        if (!cfg.instantReplay && engine && !engine->recording()) stopEngine();
    }

    // Takes new settings. Capture restarts only when something it uses changed, and never under a recording.
    std::string apply(const Config& next) {
        applyHotkeys(next);
        ClipsDir nextClips = resolveClipsDir(next.clipsDir);
        bool restart = engine && !next.captureEquals(cfg);
        if (restart && engine->recording()) {
            pendingCfg = std::make_unique<Config>(next);
            Config live = cfg;  // replay length, folder etc. now; capture settings after the recording
            live.replaySeconds = next.replaySeconds;
            live.replayMaxMb = next.replayMaxMb;
            live.container = next.container;
            live.notifications = next.notifications;
            live.tray = next.tray;
            live.clipsDir = next.clipsDir;
            live.hotkeySave = next.hotkeySave;
            live.hotkeyRecord = next.hotkeyRecord;
            live.hotkeyReplay = next.hotkeyReplay;
            cfg = live;
            clips = nextClips;
            engine->applyLive(cfg, clips.path);
            return "Saved. Capture settings apply when the recording ends.";
        }
        pendingCfg.reset();
        bool replayWasOn = cfg.instantReplay;
        cfg = next;
        clips = nextClips;
        if (restart) {
            LS_INFO("settings changed: restarting capture");
            stopEngine();
            nextRetryUs = 0;
        } else if (engine) {
            engine->applyLive(cfg, clips.path);
        }
        if (cfg.instantReplay != replayWasOn) nextRetryUs = 0;
        settle();
        return "Saved.";
    }
};

std::string statusJson(const Daemon& d) {
    Json j;
    j.beginObject();
    j.kv("version", LIGHTSTOP_VERSION);
    j.kv("configPath", d.configPath);
    j.kv("instantReplay", d.cfg.instantReplay);
    j.kv("replaySeconds", d.cfg.replaySeconds);
    j.kv("tray", d.cfg.tray);
    j.kv("clipsDir", d.clips.path);
    j.kv("lastClip", d.lastClip);
    j.kv("pendingRestart", d.pendingCfg != nullptr);
    j.kv("error", d.engineError);
    j.kv("capturing", d.engine != nullptr);
    if (d.engine) {
        EngineStatus s = d.engine->status();
        j.kv("state", s.state);
        j.kv("monitor", s.monitor);
        j.kv("width", s.width);
        j.kv("height", s.height);
        j.kv("fps", s.fps);
        j.kv("measuredFps", s.measuredFps);
        j.kv("codec", s.codec);
        j.kv("hdr", s.hdr);
        j.kv("bitrateMbps", s.bitrateMbps);
        j.kv("replayHeldS", s.replayHeldS);
        j.kv("replayMb", s.replayMb);
        j.kv("recording", s.recording);
        j.kv("recordingS", s.recordingS);
        j.kv("recordingPath", s.recordingPath);
        j.kv("frameCostMs", s.avgFrameCostMs);
        j.kv("framesMissed", static_cast<double>(s.framesMissed));
        j.key("audioTracks").beginArray();
        for (const auto& t : s.audioTracks) j.value(t);
        j.endArray();
    } else {
        j.kv("state", d.engineError.empty() ? std::string(d.cfg.instantReplay ? "starting" : "off") : "error");
        j.kv("recording", false);
    }
    j.kv("hotkeyBackend", d.hotkeys.backendName());
    j.kv("hotkeysEditable", d.hotkeys.editable());
    j.kv("hotkeysStatus", d.hotkeys.status());
    j.key("hotkeys").beginObject();
    for (const auto& [id, trig] : d.hotkeys.triggers()) j.kv(id, trig);
    j.endObject();
    j.key("hotkeyProblems").beginObject();
    for (const auto& [id, p] : d.hotkeys.problems()) j.kv(id, p);
    j.endObject();
    j.endObject();
    return j.str() + "\n";
}

// The apps with open windows, for choosing what to record.
std::string windowsJson(const Daemon& d) {
    Json j;
    j.beginObject();
#ifdef LIGHTSTOP_WINDOW_CAPTURE
    const bool supported = d.windows.running();
#else
    const bool supported = false;
#endif
    j.kv("supported", supported);
    j.key("apps").beginArray();
    if (d.windows.running()) {
        auto list = d.windows.list();
        std::vector<std::string> seen;
        for (const WindowInfo& w : list->windows) {
            if (w.appId.empty() || std::find(seen.begin(), seen.end(), w.appId) != seen.end()) continue;
            seen.push_back(w.appId);
            j.beginObject();
            j.kv("id", w.appId);
            j.kv("title", w.title);
            j.endObject();
        }
    }
    j.endArray();
    j.endObject();
    return j.str() + "\n";
}

std::string devicesJson() {
    Json j;
    j.beginObject();
    auto devs = enumerateDisplays();
    j.key("monitors").beginArray();
    for (const auto& d : devs)
        for (const auto& o : d.outputs) {
            j.beginObject();
            j.kv("name", o.name);
            j.kv("width", o.width);
            j.kv("height", o.height);
            j.kv("refresh", o.refreshMhz / 1000.0);
            j.kv("gpu", d.driver);
            j.endObject();
        }
    j.endArray();
    j.key("codecs").beginArray();
    if (!devs.empty())
        for (const auto& c : VideoEncoder::probeCodecs(devs.front().renderPath)) j.value(c);
    j.endArray();
    j.key("audio").beginArray();
    for (const auto& a : listAudioDevices()) {
        j.beginObject();
        j.kv("name", a.name);
        j.kv("description", a.description);
        j.kv("output", a.output);
        j.endObject();
    }
    j.endArray();
    j.endObject();
    return j.str() + "\n";
}

std::string statusText(const Daemon& d) {
    if (!d.engine) {
        std::string s = d.engineError.empty() ? (d.cfg.instantReplay ? "starting" : "instant replay is off")
                                              : "cannot capture: " + d.engineError;
        return "state:        " + s + "\nclips folder: " + d.clips.path + "\n";
    }
    return statusText(*d.engine);
}

int runDaemon(const std::string& configPath) {
    // Block the control signals before ANY thread exists (GDBus, PipeWire and the capture thread all inherit this
    // mask). A thread with them unblocked would receive a process-directed SIGUSR1 and die of its default action.
    sigset_t mask;
    sigemptyset(&mask);
    for (int s : {SIGINT, SIGTERM, SIGHUP, SIGUSR1, SIGUSR2}) sigaddset(&mask, s);
    pthread_sigmask(SIG_BLOCK, &mask, nullptr);
    signal(SIGPIPE, SIG_IGN);

    Daemon d;
    d.configPath = configPath;
    std::string warnings;
    d.cfg = Config::load(configPath, warnings);
    if (!warnings.empty()) LS_WARN("config:\n%s", warnings.c_str());
    const Config& cfg = d.cfg;

    // Single instance.
    if (int fd = connectControl(); fd >= 0) {
        close(fd);
        std::fprintf(stderr, "Lightstop is already running.\n");
        return 0;  // not a failure: a service manager must not keep restarting a duplicate
    }
    std::string sockPath = controlSocketPath();
    unlink(sockPath.c_str());
    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", sockPath.c_str());
    mode_t old = umask(0077);  // the socket controls screen capture: owner only
    if (bind(lfd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(lfd, 8) != 0) {
        umask(old);
        LS_ERROR("cannot listen on %s: %s", sockPath.c_str(), std::strerror(errno));
        return 1;
    }
    umask(old);

    ensureAppScope();  // before anything that talks to the desktop (portal, notifications) or spawns children

    d.clips = resolveClipsDir(cfg.clipsDir);
    LS_INFO("clips: %s", d.clips.note.c_str());

    int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    // Hotkeys arrive on the portal's thread; they hand their action to the main loop through this pipe.
    static int hotkeyPipe[2] = {-1, -1};
    if (pipe2(hotkeyPipe, O_CLOEXEC | O_NONBLOCK) != 0) hotkeyPipe[0] = hotkeyPipe[1] = -1;
    auto post = [](char c) { return [c] { (void)!write(hotkeyPipe[1], &c, 1); }; };

    LS_INFO("Lightstop %s starting", LIGHTSTOP_VERSION);
    if (WindowTracker::supported()) {
        std::string e;
        d.windows.onChanged = post('w');
        if (!d.windows.start(e)) LS_WARN("windows: %s", e.c_str());
    }
    d.settle();
    if (!cfg.instantReplay) LS_INFO("ready: instant replay is off");

    // Development aid: LIGHTSTOP_NO_HOTKEYS=1 runs a second, test daemon without touching the desktop's hotkeys.
    if (!std::getenv("LIGHTSTOP_NO_HOTKEYS")) {
        Config defaults;
        d.hotkeys.onChanged = post('c');
        d.hotkeys.start({{"save-replay", "Save instant replay", cfg.hotkeySave, defaults.hotkeySave, "save", post('s')},
                         {"toggle-recording", "Start / stop recording", cfg.hotkeyRecord, defaults.hotkeyRecord, "record toggle", post('r')},
                         {"toggle-replay", "Turn instant replay on / off", cfg.hotkeyReplay, defaults.hotkeyReplay, "replay toggle", post('i')}});
    }

    auto doSave = [&](int seconds, std::string& reply) -> bool {
        if (!d.engine) {
            reply = d.cfg.instantReplay ? "Capture is not running: " + (d.engineError.empty() ? std::string("starting") : d.engineError) + "\n"
                                        : std::string("Instant replay is off.\n");
            notify(cfg, "Replay not saved", d.cfg.instantReplay ? d.engineError : "Instant replay is off", true);
            return false;
        }
        std::string e;
        int64_t t0 = monotonicUs();
        std::string path = d.engine->saveReplay(seconds, e);
        if (path.empty()) {
            reply = "Could not save the replay: " + e + "\n";
            notify(cfg, "Replay not saved", e, true);
            return false;
        }
        struct stat st{};
        stat(path.c_str(), &st);
        LS_INFO("replay saved: %s (%.1f MB, %.0f ms)", path.c_str(), st.st_size / 1048576.0, (monotonicUs() - t0) / 1000.0);
        d.lastClip = path;
        reply = path + "\n";
        notify(cfg, "Replay saved", baseName(path));
        return true;
    };
    auto doRecord = [&](const std::string& what, std::string& reply) -> bool {
        bool start = what == "start" || (what == "toggle" && !d.recording());
        std::string e;
        if (start) {
            if (d.recording()) {
                reply = "Already recording.\n";
                return true;
            }
            if (!d.engine && !d.startEngine()) {
                reply = "Could not start recording: " + d.engineError + "\n";
                return false;
            }
            std::string p = d.engine->startRecording(e);
            if (p.empty()) {
                reply = "Could not start recording: " + e + "\n";
                d.settle();
                return false;
            }
            LS_INFO("recording started: %s", p.c_str());
            notify(cfg, "Recording", "Started");
            reply = "Recording to " + p + "\n";
            return true;
        }
        if (!d.recording()) {
            reply = "Not recording.\n";
            return what == "stop";
        }
        std::string p = d.engine->stopRecording(e);
        if (p.empty()) {
            reply = "Could not stop recording: " + e + "\n";
            return false;
        }
        LS_INFO("recording saved: %s", p.c_str());
        d.lastClip = p;
        notify(cfg, "Recording saved", baseName(p));
        reply = p + "\n";
        if (d.pendingCfg) {
            Config next = *d.pendingCfg;
            d.apply(next);
        }
        d.settle();
        return true;
    };
    auto doReplay = [&](const std::string& what, std::string& reply) -> bool {
        bool on = what == "on" || (what == "toggle" && !d.cfg.instantReplay);
        if (on == d.cfg.instantReplay) {
            reply = std::string("Instant replay is already ") + (on ? "on" : "off") + ".\n";
            return true;
        }
        Config next = d.cfg;
        next.instantReplay = on;
        std::string e;
        if (!next.save(d.configPath, e)) LS_WARN("config: %s", e.c_str());  // still switch for this session
        d.apply(next);
        LS_INFO("instant replay %s", on ? "on" : "off");
        notify(cfg, std::string("Instant replay ") + (on ? "on" : "off"), "");
        reply = std::string("Instant replay ") + (on ? "on" : "off") + ".\n";
        return true;
    };
    // A key changed outside Lightstop (KDE System Settings): keep the config in step.
    auto syncHotkeysFromDesktop = [&] {
        if (!d.hotkeys.editable()) return;
        Config next = d.cfg;
        bool changed = false;
        for (const auto& [id, trig] : d.hotkeys.triggers()) {
            if (d.hotkeys.problems().count(id)) continue;
            std::string& f = Daemon::hotkeyField(next, id);
            if (f != trig) {
                f = trig;
                changed = true;
            }
        }
        if (!changed) return;
        std::string e;
        if (!next.save(d.configPath, e)) LS_WARN("config: %s", e.c_str());
        d.cfg.hotkeySave = next.hotkeySave;
        d.cfg.hotkeyRecord = next.hotkeyRecord;
        d.cfg.hotkeyReplay = next.hotkeyReplay;
    };
    auto doBind = [&](const std::string& id, const std::string& keys, std::string& reply) -> bool {
        if (id != "save-replay" && id != "toggle-recording" && id != "toggle-replay") {
            reply = "unknown hotkey '" + id + "' (save-replay, toggle-recording, toggle-replay)\n";
            return false;
        }
        std::string e;
        if (!d.hotkeys.bind(id, keys, e)) {
            reply = e + "\n";
            return false;
        }
        Config next = d.cfg;
        Daemon::hotkeyField(next, id) = d.hotkeys.triggers()[id];
        if (!next.save(d.configPath, e)) LS_WARN("config: %s", e.c_str());
        Daemon::hotkeyField(d.cfg, id) = Daemon::hotkeyField(next, id);
        LS_INFO("hotkeys: %s = %s", id.c_str(), Daemon::hotkeyField(next, id).empty() ? "none" : Daemon::hotkeyField(next, id).c_str());
        reply = "ok\n";
        return true;
    };
    auto doReload = [&](std::string& reply) -> bool {
        std::string w;
        Config next = Config::load(d.configPath, w);
        if (!w.empty()) LS_WARN("config:\n%s", w.c_str());
        reply = d.apply(next) + "\n" + w;
        return true;
    };

    bool quit = false;
    while (!quit) {
        pollfd fds[3] = {{lfd, POLLIN, 0}, {sfd, POLLIN, 0}, {hotkeyPipe[0], POLLIN, 0}};
        int n = poll(fds, 3, 1000);
        reapChildren();
        d.settle();  // retries a capture that could not start
        if (n <= 0) continue;
        if (fds[1].revents & POLLIN) {
            signalfd_siginfo si{};
            while (read(sfd, &si, sizeof si) == sizeof si) {
                std::string reply;
                if (si.ssi_signo == SIGUSR1) doSave(0, reply);
                else if (si.ssi_signo == SIGUSR2) doRecord("toggle", reply);
                else if (si.ssi_signo == SIGHUP) doReload(reply);
                else quit = true;
            }
        }
        if (fds[2].revents & POLLIN) {
            char c;
            while (read(hotkeyPipe[0], &c, 1) == 1) {
                std::string reply;
                if (c == 's') doSave(0, reply);
                else if (c == 'r') doRecord("toggle", reply);
                else if (c == 'i') doReplay("toggle", reply);
                else if (c == 'c') syncHotkeysFromDesktop();
                else if (c == 'w' && d.engine) d.engine->windowsChanged();
            }
        }
        if (fds[0].revents & POLLIN) {
            int cfd;
            while ((cfd = accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC)) >= 0) {
                // Only the same user may control capture (the socket is 0600 already; belt and braces).
                ucred cred{};
                socklen_t cl = sizeof cred;
                if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cl) != 0 || cred.uid != getuid()) {
                    close(cfd);
                    continue;
                }
                timeval tv{2, 0};
                setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
                std::string line;
                char c;
                while (line.size() < 512 && read(cfd, &c, 1) == 1 && c != '\n') line += c;
                std::istringstream is(line);
                std::string cmd, arg;
                is >> cmd >> arg;
                std::string reply;
                bool ok = true;
                if (cmd == "save") {
                    int secs = arg.empty() ? 0 : std::atoi(arg.c_str());
                    ok = doSave(secs, reply);
                } else if (cmd == "record") {
                    if (arg.empty()) arg = "toggle";
                    if (arg != "start" && arg != "stop" && arg != "toggle") {
                        ok = false;
                        reply = "usage: lightstop record [start|stop|toggle]\n";
                    } else {
                        ok = doRecord(arg, reply);
                    }
                } else if (cmd == "replay") {
                    if (arg.empty()) arg = "toggle";
                    if (arg != "on" && arg != "off" && arg != "toggle") {
                        ok = false;
                        reply = "usage: lightstop replay [on|off|toggle]\n";
                    } else {
                        ok = doReplay(arg, reply);
                    }
                } else if (cmd == "reload") {
                    ok = doReload(reply);
                } else if (cmd == "status") {
                    reply = statusText(d);
                } else if (cmd == "status-json") {
                    reply = statusJson(d);
                } else if (cmd == "devices-json") {
                    reply = devicesJson();
                } else if (cmd == "windows-json") {
                    reply = windowsJson(d);
                } else if (cmd == "bind") {
                    std::string keys;
                    is >> keys;
                    ok = doBind(arg, keys.empty() ? "none" : keys, reply);
                } else if (cmd == "hotkeys") {
                    std::string e;
                    ok = d.hotkeys.configure(e);
                    reply = ok ? "ok\n" : e + "\n";
                } else if (cmd == "quit") {
                    reply = "Lightstop stopped.\n";
                    quit = true;
                } else {
                    ok = false;
                    reply = "unknown command '" + cmd + "'\n";
                }
                std::string out = std::string(ok ? "ok" : "error") + "\n" + reply;
                (void)!write(cfd, out.data(), out.size());
                close(cfd);
            }
        }
    }
    LS_INFO("shutting down");
    d.hotkeys.stop();
    d.stopEngine();
    close(lfd);
    unlink(sockPath.c_str());
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------
// Standalone diagnostics
// ---------------------------------------------------------------------------------------------------------------

int listMonitors() {
    auto devs = enumerateDisplays();
    if (devs.empty()) {
        std::printf("No lit monitors found.\n");
        return 1;
    }
    for (const auto& d : devs) {
        std::printf("%s (%s, render node %s)\n", d.cardPath.c_str(), d.driver.c_str(), d.renderPath.c_str());
        for (const auto& o : d.outputs)
            std::printf("  %-10s %ux%u @ %.3f Hz\n", o.name.c_str(), o.width, o.height, o.refreshMhz / 1000.0);
    }
    return 0;
}

int listCodecs() {
    auto devs = enumerateDisplays();
    for (const auto& d : devs) {
        std::printf("%s (%s):\n", d.renderPath.c_str(), d.driver.c_str());
        auto codecs = VideoEncoder::probeCodecs(d.renderPath);
        if (codecs.empty()) std::printf("  no VAAPI encoders\n");
        for (const auto& c : codecs) std::printf("  %s\n", c.c_str());
    }
    return 0;
}

int doctor(const std::string& configPath) {
    int problems = 0;
    auto line = [&](bool ok, const std::string& what, const std::string& fix = "") {
        std::printf("%s %s\n", ok ? "[ ok ]" : "[FAIL]", what.c_str());
        if (!ok && !fix.empty()) std::printf("       -> %s\n", fix.c_str());
        if (!ok) ++problems;
    };
    std::string warnings;
    Config cfg = Config::load(configPath, warnings);
    line(warnings.empty(), "config " + configPath, warnings);
    auto devs = enumerateDisplays();
    line(!devs.empty(), "lit monitor found");
    std::string helper = KmsClient::helperPath();
    line(access(helper.c_str(), X_OK) == 0, "KMS helper " + helper, "reinstall Lightstop");
    for (const auto& d : devs) {
        KmsClient k;
        std::string err;
        KmsFrame f;
        bool ok = k.start(d.cardPath, err) && k.snapshot(f, err);
        line(ok, "framebuffer access on " + d.cardPath, err);
        auto codecs = VideoEncoder::probeCodecs(d.renderPath);
        std::string list;
        for (auto& c : codecs) list += (list.empty() ? "" : ", ") + c;
        line(!codecs.empty(), "hardware encoders on " + d.renderPath + (list.empty() ? "" : ": " + list),
             "install your GPU's VAAPI driver (Mesa for AMD, intel-media-driver for Intel)");
        GpuConverter g;
        line(g.init(d.renderPath, err), "EGL/GLES on " + d.renderPath, err);
    }
    {
        PwCapture c;
        std::string err;
        bool ok = c.start(PwCapture::Source::Desktop, "", nullptr, err);
        c.stop();
        line(ok, "PipeWire audio", err.empty() ? "" : err + " (video still records without it)");
    }
    ClipsDir clips = resolveClipsDir(cfg.clipsDir);
    line(access(clips.path.c_str(), W_OK) == 0, "clips folder: " + clips.note);
    std::printf(problems ? "\n%d problem(s) found.\n" : "\nEverything looks good.\n", problems);
    return problems ? 1 : 0;
}

void usage() {
    std::printf(
        "Lightstop %s — instant replay and recording, straight from the framebuffer\n\n"
        "usage:\n"
        "  lightstop save [SECONDS]               save the instant replay (default: everything held)\n"
        "  lightstop record [start|stop|toggle]   manual recording (default: toggle)\n"
        "  lightstop replay [on|off|toggle]       turn the instant replay on or off\n"
        "  lightstop reload                       apply changes made to the config file\n"
        "  lightstop bind HOTKEY KEYS             set a hotkey, e.g. bind save-replay Alt+F10 (or none);\n"
        "                                         hotkeys: save-replay, toggle-recording, toggle-replay\n"
        "  lightstop status                       what Lightstop is doing\n"
        "  lightstop quit                         stop the daemon\n"
        "  lightstop daemon [-v] [--config FILE]  run the capture daemon\n"
        "  lightstop monitors                     list monitors\n"
        "  lightstop codecs                       list hardware encoders\n"
        "  lightstop doctor                       check that everything Lightstop needs works\n",
        LIGHTSTOP_VERSION);
}

}  // namespace

int main(int argc, char** argv) {
    av_log_set_level(AV_LOG_ERROR);  // FFmpeg chatter (e.g. VAAPI quality defaults) is not user-facing
    std::vector<std::string> args(argv + 1, argv + argc);
    std::string configPath = Config::defaultPath();
    std::vector<std::string> pos;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-v" || args[i] == "--verbose") {
            setLogLevel(LogLevel::Debug);
            av_log_set_level(AV_LOG_WARNING);
        }
        else if (args[i] == "--config" && i + 1 < args.size()) configPath = expandHome(args[++i]);
        else if (args[i] == "-h" || args[i] == "--help") {
            usage();
            return 0;
        } else if (args[i] == "--version") {
            std::printf("%s\n", LIGHTSTOP_VERSION);
            return 0;
        } else pos.push_back(args[i]);
    }
    if (pos.empty()) {
        // Plain `lightstop` on a desktop opens the app.
        if (getenv("WAYLAND_DISPLAY") || getenv("DISPLAY")) {
            char app[] = "lightstop-app";
            char* av[] = {app, nullptr};
            execvp(app, av);
        }
        usage();
        return 2;
    }
    const std::string& cmd = pos[0];
    if (cmd == "daemon") return runDaemon(configPath);
    if (cmd == "monitors") return listMonitors();
    if (cmd == "codecs") return listCodecs();
    if (cmd == "doctor") return doctor(configPath);
    if (cmd == "save") return clientCommand("save " + (pos.size() > 1 ? pos[1] : std::string()));
    if (cmd == "record") return clientCommand("record " + (pos.size() > 1 ? pos[1] : std::string("toggle")));
    if (cmd == "bind" && pos.size() >= 2) return clientCommand("bind " + pos[1] + " " + (pos.size() > 2 ? pos[2] : std::string("none")));
    if (cmd == "replay") return clientCommand("replay " + (pos.size() > 1 ? pos[1] : std::string("toggle")));
    if (cmd == "status" || cmd == "quit" || cmd == "reload" || cmd == "status-json" || cmd == "devices-json" ||
        cmd == "windows-json")
        return clientCommand(cmd);
    usage();
    return 2;
}
