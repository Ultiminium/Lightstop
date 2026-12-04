// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — the desktop's open windows and which one has focus (KDE Plasma).
//
// A small KWin script, loaded at runtime over D-Bus, reports every window change and focus change back to us on a
// private D-Bus connection. No dialog, no permission prompt. Other desktops: unavailable (start() fails).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

typedef struct _GDBusConnection GDBusConnection;
typedef struct _GMainContext GMainContext;
typedef struct _GMainLoop GMainLoop;

namespace ls {

struct WindowInfo {
    std::string uuid;    // KWin's window id, what screencasting takes
    std::string appId;   // desktop file name, or the window class when there is none
    std::string title;
    int pid = 0;
    uint32_t width = 0, height = 0;
};

struct WindowList {
    std::vector<WindowInfo> windows;
    std::string activeUuid;
};

class WindowTracker {
public:
    WindowTracker();
    ~WindowTracker();
    WindowTracker(const WindowTracker&) = delete;
    WindowTracker& operator=(const WindowTracker&) = delete;

    static bool supported();  // KWin is running
    bool start(std::string& error);
    void stop();
    bool running() const { return th_.joinable(); }

    std::shared_ptr<const WindowList> list() const;
    // Called on the tracker's thread after every change.
    std::function<void()> onChanged;

private:
    void threadMain();
    bool loadScript(std::string& error);
    void unloadScript();
    void update(const std::string& json);
    static void onMethod(GDBusConnection*, const char*, const char*, const char*, const char*, void* params, void* invocation, void* self);

    GDBusConnection* bus_ = nullptr;     // private connection: its unique name is where the script reports
    GDBusConnection* kwinBus_ = nullptr; // shared session connection for calls to KWin
    GMainContext* ctx_ = nullptr;
    GMainLoop* loop_ = nullptr;
    std::thread th_;
    unsigned regId_ = 0, watchId_ = 0;
    std::string scriptPath_;
    bool scriptLoaded_ = false;
    mutable std::mutex m_;
    std::shared_ptr<const WindowList> list_ = std::make_shared<WindowList>();
};

// Parses the script's report (exposed for tests).
WindowList parseWindowReport(const std::string& json);

// True if `pid` is `ancestor` or one of its descendants (via /proc).
bool pidDescendsFrom(int pid, int ancestor);

// The host pid of a process known by its pid inside a sandbox (Flatpak: PipeWire reports the sandbox's own
// pids). `instance`: the Flatpak instance id, or empty to accept any namespace. 0 if not found.
int hostPidFromSandbox(int innerPid, const std::string& instance);

}  // namespace ls
