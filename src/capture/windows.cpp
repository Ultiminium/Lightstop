// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "windows.hpp"

#include "../common/util.hpp"

#include <gio/gio.h>

#include <dirent.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <future>

namespace ls {

namespace {

constexpr const char* kKwin = "org.kde.KWin";
constexpr const char* kScriptName = "lightstop-windows";
constexpr const char* kObjPath = "/io/github/ultiminium/Lightstop/Windows";
constexpr const char* kIface = "io.github.ultiminium.Lightstop.Windows";
constexpr const char* kIntrospection =
    "<node><interface name='io.github.ultiminium.Lightstop.Windows'>"
    "<method name='Update'><arg type='s' name='report' direction='in'/></method>"
    "</interface></node>";

// Report format: active uuid, then one record per window; records separated by \x1e, fields by \x1f:
// uuid, app id, title, pid, width, height. (KWin's script engine has no D-Bus struct marshalling worth relying on.)
std::string scriptSource(const std::string& target) {
    return R"JS(
const target = ")JS" + target + R"JS(";
function clean(s) { return String(s || "").replace(/[\x1e\x1f]/g, " "); }
function appId(w) { return w.desktopFileName || w.resourceClass || w.resourceName || ""; }
function report() {
    const parts = [];
    const a = workspace.activeWindow;
    parts.push(a ? a.internalId.toString() : "");
    for (const w of workspace.windowList()) {
        if (!w.normalWindow || w.skipTaskbar || w.deleted) continue;
        parts.push([w.internalId.toString(), clean(appId(w)), clean(w.caption), w.pid, Math.round(w.width), Math.round(w.height)].join("\x1f"));
    }
    callDBus(target, ")JS" + std::string(kObjPath) + R"JS(", ")JS" + std::string(kIface) + R"JS(", "Update", parts.join("\x1e"));
}
let pending = false;
function schedule() {  // coalesce bursts (a window opening fires several signals)
    if (pending) return;
    pending = true;
    const t = new QTimer();
    t.singleShot = true;
    t.interval = 30;
    t.timeout.connect(() => { pending = false; report(); });
    t.start();
}
function watch(w) {
    w.captionChanged.connect(schedule);
    w.desktopFileNameChanged.connect(schedule);
    w.frameGeometryChanged.connect(schedule);
}
for (const w of workspace.windowList()) watch(w);
workspace.windowAdded.connect((w) => { watch(w); schedule(); });
workspace.windowRemoved.connect(schedule);
workspace.windowActivated.connect(report);
report();
)JS";
}

}  // namespace

WindowList parseWindowReport(const std::string& s) {
    WindowList out;
    size_t pos = 0;
    bool first = true;
    while (pos <= s.size()) {
        size_t end = s.find('\x1e', pos);
        std::string rec = s.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? s.size() + 1 : end + 1;
        if (first) {
            out.activeUuid = rec;
            first = false;
            continue;
        }
        std::vector<std::string> f;
        size_t p = 0;
        while (true) {
            size_t e = rec.find('\x1f', p);
            f.push_back(rec.substr(p, e == std::string::npos ? std::string::npos : e - p));
            if (e == std::string::npos) break;
            p = e + 1;
        }
        if (f.size() < 6 || f[0].empty()) continue;
        WindowInfo w;
        w.uuid = f[0];
        w.appId = f[1];
        w.title = f[2];
        w.pid = std::atoi(f[3].c_str());
        w.width = static_cast<uint32_t>(std::max(0, std::atoi(f[4].c_str())));
        w.height = static_cast<uint32_t>(std::max(0, std::atoi(f[5].c_str())));
        out.windows.push_back(std::move(w));
    }
    return out;
}

bool pidDescendsFrom(int pid, int ancestor) {
    if (pid <= 0 || ancestor <= 0) return false;
    for (int depth = 0; depth < 64 && pid > 1; ++depth) {
        if (pid == ancestor) return true;
        char path[64];
        std::snprintf(path, sizeof path, "/proc/%d/stat", pid);
        std::ifstream f(path);
        std::string stat;
        if (!std::getline(f, stat)) return false;
        size_t rp = stat.rfind(')');  // the command name may contain spaces and parentheses
        if (rp == std::string::npos) return false;
        char state = 0;
        int ppid = 0;
        if (std::sscanf(stat.c_str() + rp + 1, " %c %d", &state, &ppid) != 2) return false;
        pid = ppid;
    }
    return false;
}

int hostPidFromSandbox(int innerPid, const std::string& instance) {
    if (innerPid <= 0) return 0;
    DIR* d = opendir("/proc");
    if (!d) return 0;
    int found = 0;
    while (dirent* e = readdir(d)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        std::ifstream st(std::string("/proc/") + e->d_name + "/status");
        std::string line;
        while (std::getline(st, line)) {
            if (line.compare(0, 6, "NSpid:") != 0) continue;
            // "NSpid:\t<host> ... <innermost>": only processes in a nested pid namespace have two or more.
            std::vector<int> ids;
            const char* c = line.c_str() + 6;
            char* end = nullptr;
            for (long v; (v = std::strtol(c, &end, 10)), end != c; c = end) ids.push_back(static_cast<int>(v));
            if (ids.size() >= 2 && ids.back() == innerPid) {
                bool ok = instance.empty();
                if (!ok) {
                    std::ifstream info(std::string("/proc/") + e->d_name + "/root/.flatpak-info");
                    std::string l;
                    while (std::getline(info, l))
                        if (l == "instance-id=" + instance) ok = true;
                }
                if (ok) found = ids.front();
            }
            break;
        }
        if (found) break;
    }
    closedir(d);
    return found;
}

WindowTracker::WindowTracker() = default;
WindowTracker::~WindowTracker() { stop(); }

bool WindowTracker::supported() {
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return false;
    GVariant* r = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                              "NameHasOwner", g_variant_new("(s)", kKwin), G_VARIANT_TYPE("(b)"),
                                              G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
    gboolean has = FALSE;  // a gboolean is an int: never pass a bool* to g_variant_get
    if (r) {
        g_variant_get(r, "(b)", &has);
        g_variant_unref(r);
    }
    g_object_unref(bus);
    return has != FALSE;
}

std::shared_ptr<const WindowList> WindowTracker::list() const {
    std::lock_guard lk(m_);
    return list_;
}

void WindowTracker::update(const std::string& report) {
    auto l = std::make_shared<WindowList>(parseWindowReport(report));
    {
        std::lock_guard lk(m_);
        list_ = l;
    }
    if (onChanged) onChanged();
}

void WindowTracker::onMethod(GDBusConnection*, const char*, const char*, const char*, const char* method, void* params,
                             void* invocation, void* self) {
    auto* inv = static_cast<GDBusMethodInvocation*>(invocation);
    if (std::string(method) == "Update") {
        const char* s = nullptr;
        g_variant_get(static_cast<GVariant*>(params), "(&s)", &s);
        static_cast<WindowTracker*>(self)->update(s ? s : "");
    }
    g_dbus_method_invocation_return_value(inv, nullptr);
}

bool WindowTracker::loadScript(std::string& error) {
    unloadScript();
    const char* unique = g_dbus_connection_get_unique_name(bus_);
    scriptPath_ = runtimeDir() + "/lightstop-windows.js";
    {
        std::ofstream f(scriptPath_, std::ios::trunc);
        f << scriptSource(unique ? unique : "");
        if (!f) {
            error = "cannot write " + scriptPath_;
            return false;
        }
    }
    GError* err = nullptr;
    // A copy left over from a crashed daemon would make loadScript refuse the name.
    GVariant* r = g_dbus_connection_call_sync(kwinBus_, kKwin, "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
                                              g_variant_new("(s)", kScriptName), nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
    if (r) g_variant_unref(r);
    r = g_dbus_connection_call_sync(kwinBus_, kKwin, "/Scripting", "org.kde.kwin.Scripting", "loadScript",
                                    g_variant_new("(ss)", scriptPath_.c_str(), kScriptName), G_VARIANT_TYPE("(i)"),
                                    G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (!r) {
        error = std::string("KWin refused the window script: ") + (err ? err->message : "?");
        if (err) g_error_free(err);
        return false;
    }
    int id = -1;
    g_variant_get(r, "(i)", &id);
    g_variant_unref(r);
    if (id < 0) {
        error = "KWin refused the window script";
        return false;
    }
    std::string path = "/Scripting/Script" + std::to_string(id);
    r = g_dbus_connection_call_sync(kwinBus_, kKwin, path.c_str(), "org.kde.kwin.Script", "run", nullptr, nullptr,
                                    G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (!r) {
        error = std::string("KWin did not run the window script: ") + (err ? err->message : "?");
        if (err) g_error_free(err);
        return false;
    }
    g_variant_unref(r);
    scriptLoaded_ = true;
    return true;
}

void WindowTracker::unloadScript() {
    if (!scriptLoaded_ || !kwinBus_) return;
    GVariant* r = g_dbus_connection_call_sync(kwinBus_, kKwin, "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
                                              g_variant_new("(s)", kScriptName), nullptr, G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
    if (r) g_variant_unref(r);
    scriptLoaded_ = false;
}

bool WindowTracker::start(std::string& error) {
    if (running()) return true;
    std::promise<std::string> ready;
    auto fut = ready.get_future();
    th_ = std::thread([this, &ready] {
        pthread_setname_np(pthread_self(), "ls-windows");
        ctx_ = g_main_context_new();
        loop_ = g_main_loop_new(ctx_, FALSE);
        g_main_context_push_thread_default(ctx_);
        std::string err;
        GError* gerr = nullptr;
        char* addr = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &gerr);
        if (addr) {
            bus_ = g_dbus_connection_new_for_address_sync(
                addr, static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
                nullptr, nullptr, &gerr);
            g_free(addr);
        }
        kwinBus_ = bus_ ? g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &gerr) : nullptr;
        if (!bus_ || !kwinBus_) err = std::string("no session bus: ") + (gerr ? gerr->message : "?");
        if (gerr) g_error_free(gerr);
        if (err.empty()) {
            static GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(kIntrospection, nullptr);
            static const GDBusInterfaceVTable vt = {
                reinterpret_cast<GDBusInterfaceMethodCallFunc>(&WindowTracker::onMethod), nullptr, nullptr, {}};
            regId_ = g_dbus_connection_register_object(bus_, kObjPath, info->interfaces[0], &vt, this, nullptr, nullptr);
            if (!regId_) err = "cannot register the window report object";
        }
        if (err.empty() && !loadScript(err)) {
        }
        if (err.empty()) {
            // KWin restarted (crash, or `kwin_wayland --replace`): load the script again.
            watchId_ = g_bus_watch_name_on_connection(
                kwinBus_, kKwin, G_BUS_NAME_WATCHER_FLAGS_NONE,
                [](GDBusConnection*, const char*, const char*, gpointer self) {
                    auto* t = static_cast<WindowTracker*>(self);
                    if (t->scriptLoaded_) return;  // the first "appeared" is the KWin we already loaded into
                    std::string e;
                    if (!t->loadScript(e)) LS_WARN("windows: %s", e.c_str());
                },
                [](GDBusConnection*, const char*, gpointer self) { static_cast<WindowTracker*>(self)->scriptLoaded_ = false; },
                this, nullptr);
        }
        ready.set_value(err);
        if (err.empty()) g_main_loop_run(loop_);
        unloadScript();
        if (watchId_) g_bus_unwatch_name(watchId_);
        if (regId_) g_dbus_connection_unregister_object(bus_, regId_);
        watchId_ = regId_ = 0;
        if (bus_) {
            g_dbus_connection_close_sync(bus_, nullptr, nullptr);
            g_object_unref(bus_);
        }
        if (kwinBus_) g_object_unref(kwinBus_);
        bus_ = kwinBus_ = nullptr;
        g_main_context_pop_thread_default(ctx_);
        g_main_loop_unref(loop_);
        g_main_context_unref(ctx_);
        loop_ = nullptr;
        ctx_ = nullptr;
    });
    error = fut.get();
    if (!error.empty()) {
        th_.join();
        return false;
    }
    return true;
}

void WindowTracker::stop() {
    if (!th_.joinable()) return;
    if (loop_) {
        GMainLoop* l = loop_;
        g_main_context_invoke(ctx_, [](gpointer d) -> gboolean { g_main_loop_quit(static_cast<GMainLoop*>(d)); return G_SOURCE_REMOVE; }, l);
    }
    th_.join();
    if (!scriptPath_.empty()) std::remove(scriptPath_.c_str());
}

}  // namespace ls
