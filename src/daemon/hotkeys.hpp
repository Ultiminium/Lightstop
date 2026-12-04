// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — global hotkeys, set in the Lightstop app and registered with the desktop without any prompt.
//
// The keys live in Lightstop's config (the app records them like OBS does). The daemon hands them to the desktop
// the way native apps of that desktop do:
//   - KDE Plasma: KDE's own global-shortcut service (kglobalaccel), like every KDE app. Keys changed in System
//     Settings flow back into Lightstop's config.
//   - GNOME: custom keyboard shortcuts in GNOME's settings, running `lightstop save` etc.
//   - Other desktops (Hyprland, ...): the XDG GlobalShortcuts portal; there the desktop owns the keys.
// Without any of these, `lightstop save` / `lightstop record` and SIGUSR1/SIGUSR2 can be bound by hand.
#pragma once

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

typedef struct _GMainContext GMainContext;
typedef struct _GMainLoop GMainLoop;
typedef struct _GDBusConnection GDBusConnection;

namespace ls {

// Reverse-DNS application id: must match the installed .desktop file name.
constexpr const char* kAppId = "io.github.ultiminium.Lightstop";

// Desktops identify a host application by the systemd unit its process lives in. Started from a terminal, the
// daemon would inherit the terminal's scope. Moves the process into "app-<kAppId>-<pid>.scope" unless it already
// runs in a unit named after kAppId. No-op without systemd.
void ensureAppScope();

struct Hotkey {
    std::string id;           // stable id, e.g. "save-replay"
    std::string description;  // shown in the desktop's shortcut settings
    std::string trigger;      // Lightstop key text ("Alt+F10"), "" = none
    std::string defaultTrigger;
    std::string command;      // CLI equivalent ("save"), for desktops that run a command
    std::function<void()> action;
};

class Hotkeys {
public:
    enum class Backend { None, Kde, Gnome, Portal };
    ~Hotkeys();
    void start(std::vector<Hotkey> keys);
    void stop();
    // Sets one hotkey ("" = none). False with a reason, e.g. when another program already uses the key.
    bool bind(const std::string& id, const std::string& trigger, std::string& error);
    // What is bound now, per id ("" = none).
    std::map<std::string, std::string> triggers() const;
    // Per id: why its key is not active (e.g. taken by another shortcut). Empty when fine.
    std::map<std::string, std::string> problems() const;
    Backend backend() const { return backend_; }
    const char* backendName() const;
    bool editable() const { return backend_ == Backend::Kde || backend_ == Backend::Gnome; }
    std::string status() const;
    // Portal desktops: opens the desktop's own shortcut settings for Lightstop (portal v2).
    bool configure(std::string& error);
    // Called (on the hotkey thread) when the desktop changed a key itself, e.g. in KDE System Settings.
    std::function<void()> onChanged;

private:
    void threadMain();
    void setStatus(std::string s);
    Hotkey* find(const std::string& id);

    // KDE
    bool kdeStart();
    bool kdeBind(Hotkey& k, const std::string& trigger, bool isDefault, std::string& error);
    std::string kdeConflict(int code, const std::string& selfId) const;
    // GNOME
    bool gnomeStart();
    bool gnomeBind(const Hotkey& k, const std::string& trigger, std::string& error);
    // Portal
    bool portalSetup();
    std::string requestPath(const std::string& token) const;
    bool callWithResponse(const char* method, void* params, const std::string& token, void** results);
    void portalUpdate(void* shortcuts);

    std::vector<Hotkey> keys_;
    Backend backend_ = Backend::None;
    std::thread th_;
    GMainContext* ctx_ = nullptr;
    GMainLoop* loop_ = nullptr;
    GDBusConnection* bus_ = nullptr;
    std::vector<unsigned> subs_;
    mutable std::mutex m_;  // guards status_, triggers_, problems_, sessionHandle_
    std::string status_ = "not started";
    std::map<std::string, std::string> triggers_, problems_;
    std::string sessionHandle_;
    uint32_t portalVersion_ = 0;
    std::atomic<bool> stopping_{false};
};

}  // namespace ls
