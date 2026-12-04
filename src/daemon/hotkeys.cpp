// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "hotkeys.hpp"

#include "../common/keys.hpp"
#include "../common/util.hpp"

#include <gio/gio.h>

#include <strings.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace ls {

namespace {
constexpr const char* kPortalBus = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kShortcutsIface = "org.freedesktop.portal.GlobalShortcuts";

std::string newToken() {
    static std::atomic<int> n{0};
    return "lightstop" + std::to_string(getpid()) + "_" + std::to_string(n++);
}

struct ResponseWait {
    bool done = false;
    guint32 code = 2;
    GVariant* results = nullptr;
};

void onResponse(GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer data) {
    auto* w = static_cast<ResponseWait*>(data);
    g_variant_get(params, "(u@a{sv})", &w->code, &w->results);
    w->done = true;
}
}  // namespace

void ensureAppScope() {
    {
        FILE* f = std::fopen("/proc/self/cgroup", "r");
        if (!f) return;
        char line[1024];
        bool ours = false;
        while (std::fgets(line, sizeof line, f))
            if (std::strstr(line, (std::string("app-") + kAppId).c_str())) ours = true;
        std::fclose(f);
        if (ours) return;
    }
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return;
    std::string unit = std::string("app-") + kAppId + "-" + std::to_string(getpid()) + ".scope";
    GVariantBuilder props;
    g_variant_builder_init(&props, G_VARIANT_TYPE("a(sv)"));
    GVariantBuilder pids;
    g_variant_builder_init(&pids, G_VARIANT_TYPE("au"));
    g_variant_builder_add(&pids, "u", static_cast<guint32>(getpid()));
    g_variant_builder_add(&props, "(sv)", "PIDs", g_variant_builder_end(&pids));
    g_variant_builder_add(&props, "(sv)", "Description", g_variant_new_string("Lightstop instant replay"));
    g_variant_builder_add(&props, "(sv)", "CollectMode", g_variant_new_string("inactive-or-failed"));
    GError* err = nullptr;
    GVariant* r = g_dbus_connection_call_sync(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                              "org.freedesktop.systemd1.Manager", "StartTransientUnit",
                                              g_variant_new("(ssa(sv)a(sa(sv)))", unit.c_str(), "fail", &props, nullptr),
                                              G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (r) {
        g_variant_unref(r);
        LS_DEBUG("moved into %s", unit.c_str());
    } else {
        LS_DEBUG("could not create %s: %s", unit.c_str(), err ? err->message : "?");
        g_clear_error(&err);
    }
    g_object_unref(bus);
}

namespace {
constexpr const char* kKdeBus = "org.kde.kglobalaccel";
constexpr const char* kKdePath = "/kglobalaccel";
constexpr const char* kKdeIface = "org.kde.KGlobalAccel";
constexpr guint32 kKdeIsDefault = 1, kKdeSetPresent = 2, kKdeNoAutoloading = 4;

constexpr const char* kGnomeSchema = "org.gnome.settings-daemon.plugins.media-keys";
constexpr const char* kGnomeCustomSchema = "org.gnome.settings-daemon.plugins.media-keys.custom-keybinding";
constexpr const char* kGnomeBase = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/";

bool desktopIs(const char* name) {
    const char* d = getenv("XDG_CURRENT_DESKTOP");
    if (!d) return false;
    std::string s = d;
    size_t p = 0;
    while (p <= s.size()) {
        size_t c = s.find(':', p);
        if (c == std::string::npos) c = s.size();
        if (strcasecmp(s.substr(p, c - p).c_str(), name) == 0) return true;
        p = c + 1;
    }
    return false;
}

GVariant* kdeActionId(const Hotkey& k) {
    const gchar* parts[] = {kAppId, k.id.c_str(), "Lightstop", k.description.c_str(), nullptr};
    return g_variant_new_strv(parts, 4);
}

GVariant* intList(int code) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("ai"));
    if (code) g_variant_builder_add(&b, "i", code);
    return g_variant_builder_end(&b);
}
}  // namespace

Hotkeys::~Hotkeys() { stop(); }

const char* Hotkeys::backendName() const {
    switch (backend_) {
        case Backend::Kde: return "kde";
        case Backend::Gnome: return "gnome";
        case Backend::Portal: return "portal";
        default: return "none";
    }
}

void Hotkeys::setStatus(std::string s) {
    std::lock_guard lk(m_);
    status_ = std::move(s);
}

std::string Hotkeys::status() const {
    std::lock_guard lk(m_);
    return status_;
}

std::map<std::string, std::string> Hotkeys::triggers() const {
    std::lock_guard lk(m_);
    return triggers_;
}

std::map<std::string, std::string> Hotkeys::problems() const {
    std::lock_guard lk(m_);
    return problems_;
}

Hotkey* Hotkeys::find(const std::string& id) {
    for (auto& k : keys_)
        if (k.id == id) return &k;
    return nullptr;
}

void Hotkeys::start(std::vector<Hotkey> keys) {
    keys_ = std::move(keys);
    GError* err = nullptr;
    bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!bus_) {
        setStatus(std::string("no session D-Bus: ") + (err ? err->message : "?"));
        g_clear_error(&err);
        return;
    }
    ctx_ = g_main_context_new();
    loop_ = g_main_loop_new(ctx_, FALSE);
    // Signal subscriptions made while ctx_ is this thread's default are dispatched on the hotkey thread.
    g_main_context_push_thread_default(ctx_);
    if (desktopIs("KDE") && kdeStart()) backend_ = Backend::Kde;
    else if (desktopIs("GNOME") && gnomeStart()) backend_ = Backend::Gnome;
    g_main_context_pop_thread_default(ctx_);
    if (backend_ != Backend::None) {
        std::string bound;
        for (const auto& [id, t] : triggers()) bound += std::string(bound.empty() ? "" : ", ") + id + " = " + (t.empty() ? "none" : t);
        setStatus(std::string("active (") + bound + ")");
        LS_INFO("hotkeys (%s): %s", backendName(), status().c_str());
        for (const auto& [id, p] : problems()) LS_WARN("hotkeys: %s: %s", id.c_str(), p.c_str());
    }
    th_ = std::thread([this] { threadMain(); });
}

void Hotkeys::threadMain() {
    pthread_setname_np(pthread_self(), "ls-hotkeys");
    g_main_context_push_thread_default(ctx_);
    if (backend_ == Backend::None) {
        if (portalSetup()) backend_ = Backend::Portal;
        else LS_WARN("hotkeys: %s", status().c_str());
    }
    if (!stopping_) g_main_loop_run(loop_);
    g_main_context_pop_thread_default(ctx_);
}

void Hotkeys::stop() {
    stopping_ = true;
    if (loop_) g_main_loop_quit(loop_);
    if (th_.joinable()) th_.join();
    if (bus_) {
        if (backend_ == Backend::Kde) {
            // Tell KDE the actions are no longer live (they stay in System Settings with their keys).
            for (const auto& k : keys_) {
                GVariant* r = g_dbus_connection_call_sync(bus_, kKdeBus, kKdePath, kKdeIface, "setInactive",
                                                          g_variant_new("(@as)", kdeActionId(k)), nullptr,
                                                          G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
                if (r) g_variant_unref(r);
            }
        }
        std::string session;
        {
            std::lock_guard lk(m_);
            session.swap(sessionHandle_);
        }
        if (!session.empty())
            g_dbus_connection_call_sync(bus_, kPortalBus, session.c_str(), "org.freedesktop.portal.Session", "Close", nullptr,
                                        nullptr, G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
        for (unsigned s : subs_) g_dbus_connection_signal_unsubscribe(bus_, s);
    }
    subs_.clear();
    if (loop_) g_main_loop_unref(loop_);
    if (ctx_) g_main_context_unref(ctx_);
    if (bus_) g_object_unref(bus_);
    loop_ = nullptr;
    ctx_ = nullptr;
    bus_ = nullptr;
    backend_ = Backend::None;
}

bool Hotkeys::bind(const std::string& id, const std::string& trigger, std::string& error) {
    Hotkey* k = find(id);
    if (!k) {
        error = "unknown hotkey '" + id + "'";
        return false;
    }
    bool ok = true;
    std::string text = normalizeKeyText(trigger, ok);
    if (!ok) {
        error = "'" + trigger + "' is not a key Lightstop can use";
        return false;
    }
    switch (backend_) {
        case Backend::Kde: {
            bool hadProblem = problems().count(id) > 0;
            if (!kdeBind(*k, text, false, error)) {
                // A refused change leaves the previous key working: only a key that never worked is a problem.
                if (!hadProblem) {
                    std::lock_guard lk(m_);
                    problems_.erase(id);
                }
                return false;
            }
            break;
        }
        case Backend::Gnome:
            if (!gnomeBind(*k, text, error)) return false;
            break;
        case Backend::Portal:
            error = "on this desktop, change Lightstop's keys in the system's shortcut settings";
            return false;
        default:
            error = "this desktop offers no global shortcuts; bind `lightstop " + k->command + "` to a key in its settings";
            return false;
    }
    k->trigger = text;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// KDE: kglobalaccel, exactly as KDE's own KGlobalAccel library registers an application's actions.
// ---------------------------------------------------------------------------------------------------------------

std::string Hotkeys::kdeConflict(int code, const std::string& selfId) const {
    GVariant* r = g_dbus_connection_call_sync(bus_, kKdeBus, kKdePath, kKdeIface, "getGlobalShortcutsByKey", g_variant_new("(i)", code),
                                              G_VARIANT_TYPE("(a(ssssssaiai))"), G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
    if (!r) return {};
    std::string who;
    GVariantIter* it = nullptr;
    g_variant_get(r, "(a(ssssssaiai))", &it);
    const char *action, *actionName, *comp, *compName, *ctx, *ctxName;
    GVariantIter *keys, *defs;
    while (g_variant_iter_next(it, "(&s&s&s&s&s&saiai)", &action, &actionName, &comp, &compName, &ctx, &ctxName, &keys, &defs)) {
        bool self = std::strcmp(comp, kAppId) == 0 && selfId == action;
        if (who.empty() && !self) who = std::strcmp(comp, kAppId) == 0 ? std::string("Lightstop: ") + actionName
                                                                       : std::string(compName) + ": " + actionName;
        g_variant_iter_free(keys);
        g_variant_iter_free(defs);
    }
    g_variant_iter_free(it);
    g_variant_unref(r);
    return who;
}

bool Hotkeys::kdeBind(Hotkey& k, const std::string& text, bool isDefault, std::string& error) {
    int code = text.empty() ? 0 : keyCodeFromText(text);
    // kglobalaccel accepts a key another action already has (KDE's settings check first, then ask): so check here.
    // Two actions on one key would make it unpredictable which one runs.
    if (code && !isDefault) {
        std::string who = kdeConflict(code, k.id);
        if (!who.empty()) {
            error = text + " is already used by " + who;
            std::lock_guard lk(m_);
            problems_[k.id] = error;
            if (!triggers_.count(k.id)) triggers_[k.id] = "";
            return false;
        }
    }
    guint32 flags = isDefault ? kKdeIsDefault : (kKdeSetPresent | kKdeNoAutoloading);
    GError* err = nullptr;
    GVariant* r = g_dbus_connection_call_sync(bus_, kKdeBus, kKdePath, kKdeIface, "setShortcut",
                                              g_variant_new("(@as@aiu)", kdeActionId(k), intList(code), flags),
                                              G_VARIANT_TYPE("(ai)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, &err);
    if (!r) {
        error = std::string("KDE refused the shortcut: ") + (err ? err->message : "?");
        g_clear_error(&err);
        return false;
    }
    if (isDefault) {
        g_variant_unref(r);
        return true;
    }
    GVariantIter* it = nullptr;
    g_variant_get(r, "(ai)", &it);
    int got = 0;
    gint32 v;
    while (g_variant_iter_next(it, "i", &v))
        if (!got) got = v;
    g_variant_iter_free(it);
    g_variant_unref(r);
    std::lock_guard lk(m_);
    if (code && got != code) {
        // KDE gives a key to one action only.
        std::string who = kdeConflict(code, k.id);
        error = text + " is already used" + (who.empty() ? "" : " by " + who);
        problems_[k.id] = error;
        triggers_[k.id] = got ? keyTextFromCode(got) : "";
        return false;
    }
    problems_.erase(k.id);
    triggers_[k.id] = text;
    return true;
}

bool Hotkeys::kdeStart() {
    GVariant* probe = g_dbus_connection_call_sync(bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                                  "NameHasOwner", g_variant_new("(s)", kKdeBus), G_VARIANT_TYPE("(b)"),
                                                  G_DBUS_CALL_FLAGS_NONE, 2000, nullptr, nullptr);
    gboolean has = FALSE;
    if (probe) {
        g_variant_get(probe, "(b)", &has);
        g_variant_unref(probe);
    }
    if (!has) return false;
    for (auto& k : keys_) {
        GVariant* r = g_dbus_connection_call_sync(bus_, kKdeBus, kKdePath, kKdeIface, "doRegister", g_variant_new("(@as)", kdeActionId(k)),
                                                  nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
        if (!r) return false;
        g_variant_unref(r);
        std::string e;
        kdeBind(k, k.defaultTrigger, true, e);  // what "Reset to default" restores in System Settings
        kdeBind(k, k.trigger, false, e);        // Lightstop's config decides the live key
    }
    GVariant* r = g_dbus_connection_call_sync(bus_, kKdeBus, kKdePath, kKdeIface, "getComponent", g_variant_new("(s)", kAppId),
                                              G_VARIANT_TYPE("(o)"), G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
    if (!r) return false;
    const char* path = nullptr;
    g_variant_get(r, "(&o)", &path);
    std::string componentPath = path ? path : "";
    g_variant_unref(r);

    subs_.push_back(g_dbus_connection_signal_subscribe(
        bus_, kKdeBus, "org.kde.kglobalaccel.Component", "globalShortcutPressed", componentPath.c_str(), nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer data) {
            auto* self = static_cast<Hotkeys*>(data);
            const char *comp = nullptr, *action = nullptr;
            gint64 ts = 0;
            g_variant_get(params, "(&s&sx)", &comp, &action, &ts);
            if (!comp || std::strcmp(comp, kAppId) != 0 || !action) return;
            for (const auto& k : self->keys_)
                if (k.id == action && k.action) {
                    LS_INFO("hotkey: %s", k.description.c_str());
                    k.action();
                }
        },
        this, nullptr));
    // A key changed in System Settings: follow it (the daemon writes it to the config through onChanged).
    subs_.push_back(g_dbus_connection_signal_subscribe(
        bus_, kKdeBus, kKdeIface, "yourShortcutGotChanged", kKdePath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer data) {
            auto* self = static_cast<Hotkeys*>(data);
            GVariant* idv = g_variant_get_child_value(params, 0);
            GVariant* keys = g_variant_get_child_value(params, 1);
            gsize n = 0;
            const gchar** id = g_variant_get_strv(idv, &n);
            if (n >= 2 && std::strcmp(id[0], kAppId) == 0) {
                int code = g_variant_n_children(keys) ? g_variant_get_int32(g_variant_get_child_value(keys, 0)) : 0;
                std::string text = code ? keyTextFromCode(code) : "";
                bool changed = false;
                {
                    std::lock_guard lk(self->m_);
                    auto& cur = self->triggers_[id[1]];
                    if (cur != text) {
                        cur = text;
                        self->problems_.erase(id[1]);
                        changed = true;
                    }
                }
                if (changed) {
                    LS_INFO("hotkeys: %s changed in the system settings to %s", id[1], text.empty() ? "none" : text.c_str());
                    if (self->onChanged) self->onChanged();
                }
            }
            g_free(id);
            g_variant_unref(idv);
            g_variant_unref(keys);
        },
        this, nullptr));
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// GNOME: custom keyboard shortcuts (Settings > Keyboard > Custom Shortcuts) that run the Lightstop command.
// ---------------------------------------------------------------------------------------------------------------

bool Hotkeys::gnomeBind(const Hotkey& k, const std::string& text, std::string& error) {
    std::string accel;
    if (!text.empty()) {
        accel = gtkAccelFromText(text);
        if (accel.empty()) {
            error = text + " cannot be used as a GNOME shortcut";
            return false;
        }
    }
    std::string path = std::string(kGnomeBase) + "lightstop-" + k.id + "/";
    GSettings* s = g_settings_new_with_path(kGnomeCustomSchema, path.c_str());
    g_settings_set_string(s, "binding", accel.c_str());
    g_settings_sync();
    g_object_unref(s);
    std::lock_guard lk(m_);
    triggers_[k.id] = text;
    problems_.erase(k.id);
    return true;
}

bool Hotkeys::gnomeStart() {
    GSettingsSchemaSource* src = g_settings_schema_source_get_default();
    GSettingsSchema* a = src ? g_settings_schema_source_lookup(src, kGnomeSchema, TRUE) : nullptr;
    GSettingsSchema* b = src ? g_settings_schema_source_lookup(src, kGnomeCustomSchema, TRUE) : nullptr;
    bool ok = a && b;
    if (a) g_settings_schema_unref(a);
    if (b) g_settings_schema_unref(b);
    if (!ok) return false;

    GSettings* mk = g_settings_new(kGnomeSchema);
    gchar** list = g_settings_get_strv(mk, "custom-keybindings");
    std::vector<std::string> paths;
    for (gchar** p = list; p && *p; ++p) paths.push_back(*p);
    g_strfreev(list);
    bool added = false;
    for (const auto& k : keys_) {
        std::string path = std::string(kGnomeBase) + "lightstop-" + k.id + "/";
        if (std::find(paths.begin(), paths.end(), path) == paths.end()) {
            paths.push_back(path);
            added = true;
        }
        GSettings* s = g_settings_new_with_path(kGnomeCustomSchema, path.c_str());
        g_settings_set_string(s, "name", ("Lightstop: " + k.description).c_str());
        g_settings_set_string(s, "command", ("lightstop " + k.command).c_str());
        g_object_unref(s);
        std::string e;
        gnomeBind(k, k.trigger, e);
    }
    if (added) {
        std::vector<const gchar*> v;
        for (const auto& p : paths) v.push_back(p.c_str());
        v.push_back(nullptr);
        g_settings_set_strv(mk, "custom-keybindings", v.data());
    }
    g_settings_sync();
    g_object_unref(mk);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// XDG GlobalShortcuts portal (desktops without a native path above).
// ---------------------------------------------------------------------------------------------------------------

std::string Hotkeys::requestPath(const std::string& token) const {
    std::string sender = g_dbus_connection_get_unique_name(bus_);
    if (!sender.empty() && sender[0] == ':') sender.erase(0, 1);
    for (char& c : sender)
        if (c == '.') c = '_';
    return std::string(kPortalPath) + "/request/" + sender + "/" + token;
}

bool Hotkeys::callWithResponse(const char* method, void* paramsV, const std::string& token, void** resultsOut) {
    auto* params = static_cast<GVariant*>(paramsV);
    ResponseWait w;
    std::string path = requestPath(token);
    guint sub = g_dbus_connection_signal_subscribe(bus_, kPortalBus, "org.freedesktop.portal.Request", "Response", path.c_str(), nullptr,
                                                   G_DBUS_SIGNAL_FLAGS_NO_MATCH_RULE, onResponse, &w, nullptr);
    GError* err = nullptr;
    GVariant* r = g_dbus_connection_call_sync(bus_, kPortalBus, kPortalPath, kShortcutsIface, method, params, G_VARIANT_TYPE("(o)"),
                                              G_DBUS_CALL_FLAGS_NONE, 30000, nullptr, &err);
    if (!r) {
        setStatus(std::string(method) + " failed: " + (err ? err->message : "?"));
        g_clear_error(&err);
        g_dbus_connection_signal_unsubscribe(bus_, sub);
        return false;
    }
    g_variant_unref(r);
    gint64 deadline = g_get_monotonic_time() + 5 * 60 * G_USEC_PER_SEC;
    while (!w.done && !stopping_ && g_get_monotonic_time() < deadline) {
        GSource* t = g_timeout_source_new(200);  // wake regularly so stop() is honoured
        g_source_set_callback(t, [](gpointer) -> gboolean { return G_SOURCE_REMOVE; }, nullptr, nullptr);
        g_source_attach(t, ctx_);
        g_main_context_iteration(ctx_, TRUE);
        g_source_destroy(t);
        g_source_unref(t);
    }
    g_dbus_connection_signal_unsubscribe(bus_, sub);
    if (!w.done) {
        setStatus(std::string(method) + ": no answer from the desktop");
        return false;
    }
    if (w.code != 0) {
        setStatus(std::string(method) + (w.code == 1 ? ": cancelled" : ": refused by the desktop"));
        if (w.results) g_variant_unref(w.results);
        return false;
    }
    if (resultsOut) *resultsOut = w.results;
    else if (w.results) g_variant_unref(w.results);
    return true;
}

void Hotkeys::portalUpdate(void* v) {
    auto* shortcuts = static_cast<GVariant*>(v);
    std::map<std::string, std::string> t;
    GVariantIter it;
    g_variant_iter_init(&it, shortcuts);
    const char* id;
    GVariant* p;
    while (g_variant_iter_next(&it, "(&s@a{sv})", &id, &p)) {
        const char* trig = nullptr;
        g_variant_lookup(p, "trigger_description", "&s", &trig);
        t[id] = trig ? trig : "";
        g_variant_unref(p);
    }
    std::lock_guard lk(m_);
    triggers_ = std::move(t);
}

bool Hotkeys::portalSetup() {
    GVariant* reg = g_dbus_connection_call_sync(bus_, kPortalBus, kPortalPath, "org.freedesktop.host.portal.Registry", "Register",
                                                g_variant_new("(sa{sv})", kAppId, nullptr), nullptr, G_DBUS_CALL_FLAGS_NONE, 5000,
                                                nullptr, nullptr);
    if (reg) g_variant_unref(reg);
    GError* err = nullptr;
    GVariant* ver = g_dbus_connection_call_sync(bus_, kPortalBus, kPortalPath, "org.freedesktop.DBus.Properties", "Get",
                                                g_variant_new("(ss)", kShortcutsIface, "version"), G_VARIANT_TYPE("(v)"),
                                                G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (!ver) {
        setStatus("this desktop offers no global shortcuts; bind `lightstop save` / `lightstop record` to keys in its settings");
        g_clear_error(&err);
        return false;
    }
    {
        GVariant* v = nullptr;
        g_variant_get(ver, "(v)", &v);
        if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32)) portalVersion_ = g_variant_get_uint32(v);
        if (v) g_variant_unref(v);
    }
    g_variant_unref(ver);

    std::string tok = newToken(), sessTok = newToken();
    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(tok.c_str()));
    g_variant_builder_add(&opts, "{sv}", "session_handle_token", g_variant_new_string(sessTok.c_str()));
    GVariant* results = nullptr;
    if (!callWithResponse("CreateSession", g_variant_new("(a{sv})", &opts), tok, reinterpret_cast<void**>(&results))) return false;
    const char* handle = nullptr;
    std::string session;
    if (results && g_variant_lookup(results, "session_handle", "&s", &handle) && handle) session = handle;
    if (results) g_variant_unref(results);
    if (session.empty()) {
        setStatus("the shortcuts portal returned no session");
        return false;
    }
    {
        std::lock_guard lk(m_);
        sessionHandle_ = session;
    }
    subs_.push_back(g_dbus_connection_signal_subscribe(
        bus_, kPortalBus, kShortcutsIface, "Activated", kPortalPath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer data) {
            auto* self = static_cast<Hotkeys*>(data);
            const char* s = nullptr;
            const char* id = nullptr;
            g_variant_get(params, "(&o&sta{sv})", &s, &id, nullptr, nullptr);
            {
                std::lock_guard lk(self->m_);
                if (!s || self->sessionHandle_ != s || !id) return;
            }
            for (const auto& k : self->keys_)
                if (k.id == id && k.action) {
                    LS_INFO("hotkey: %s", k.description.c_str());
                    k.action();
                }
        },
        this, nullptr));
    subs_.push_back(g_dbus_connection_signal_subscribe(
        bus_, kPortalBus, kShortcutsIface, "ShortcutsChanged", kPortalPath, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer data) {
            auto* self = static_cast<Hotkeys*>(data);
            const char* s = nullptr;
            GVariant* list = nullptr;
            g_variant_get(params, "(&o@a(sa{sv}))", &s, &list);
            bool ours;
            {
                std::lock_guard lk(self->m_);
                ours = s && self->sessionHandle_ == s;
            }
            if (ours) self->portalUpdate(list);
            if (list) g_variant_unref(list);
        },
        this, nullptr));

    GVariantBuilder list;
    g_variant_builder_init(&list, G_VARIANT_TYPE("a(sa{sv})"));
    for (const auto& k : keys_) {
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", "description", g_variant_new_string(k.description.c_str()));
        std::string pref = portalTriggerFromText(k.trigger);
        if (!pref.empty()) g_variant_builder_add(&props, "{sv}", "preferred_trigger", g_variant_new_string(pref.c_str()));
        g_variant_builder_add(&list, "(sa{sv})", k.id.c_str(), &props);
    }
    std::string btok = newToken();
    GVariantBuilder bopts;
    g_variant_builder_init(&bopts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&bopts, "{sv}", "handle_token", g_variant_new_string(btok.c_str()));
    results = nullptr;
    if (!callWithResponse("BindShortcuts", g_variant_new("(oa(sa{sv})sa{sv})", session.c_str(), &list, "", &bopts), btok,
                          reinterpret_cast<void**>(&results)))
        return false;
    GVariant* shortcuts = results ? g_variant_lookup_value(results, "shortcuts", G_VARIANT_TYPE("a(sa{sv})")) : nullptr;
    if (shortcuts) {
        portalUpdate(shortcuts);
        g_variant_unref(shortcuts);
    }
    if (results) g_variant_unref(results);
    std::string bound;
    for (const auto& [id, t] : triggers()) bound += std::string(bound.empty() ? "" : ", ") + id + " = " + (t.empty() ? "none" : t);
    setStatus("active (" + bound + ")");
    LS_INFO("hotkeys (portal): %s", status().c_str());
    return true;
}

bool Hotkeys::configure(std::string& error) {
    std::string session;
    {
        std::lock_guard lk(m_);
        session = sessionHandle_;
    }
    if (backend_ != Backend::Portal || session.empty()) {
        error = editable() ? "set the keys in Lightstop's settings" : "this desktop offers no global shortcuts";
        return false;
    }
    if (portalVersion_ < 2) {
        error = "change Lightstop's keys in the system's shortcut settings";
        return false;
    }
    GError* err = nullptr;
    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    GVariant* r = g_dbus_connection_call_sync(bus_, kPortalBus, kPortalPath, kShortcutsIface, "ConfigureShortcuts",
                                              g_variant_new("(osa{sv})", session.c_str(), "", &opts), nullptr,
                                              G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, &err);
    if (!r) {
        error = err ? err->message : "the desktop refused";
        g_clear_error(&err);
        return false;
    }
    g_variant_unref(r);
    return true;
}

}  // namespace ls
