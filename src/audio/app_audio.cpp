// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "app_audio.hpp"

#include "../common/util.hpp"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

#include <cstring>

namespace ls {

namespace {

const char* get(const spa_dict* props, const char* key) {
    const char* v = props ? spa_dict_lookup(props, key) : nullptr;
    return v ? v : "";
}

}  // namespace

AppAudioCapture::AppAudioCapture() = default;
AppAudioCapture::~AppAudioCapture() { stop(); }

void AppAudioCapture::onGlobal(uint32_t id, const char* type, const spa_dict* props) {
    if (std::strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
        Node& n = nodes_[id];
        n.playback = std::strcmp(get(props, PW_KEY_MEDIA_CLASS), "Stream/Output/Audio") == 0;
        if (!n.playback) return;
        // The registry only carries a few properties; the process and sandbox come with the node's own info.
        auto* proxy = static_cast<pw_proxy*>(pw_registry_bind(registry_, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
        if (!proxy) return;
        n.proxy = proxy;
        n.hook = std::make_shared<spa_hook>();
        n.owner = this;
        n.id = id;
        static const pw_node_events nodeEvents = [] {
            pw_node_events e{};
            e.version = PW_VERSION_NODE_EVENTS;
            e.info = [](void* d, const pw_node_info* info) {
                auto* node = static_cast<Node*>(d);
                if (!info || !(info->change_mask & PW_NODE_CHANGE_MASK_PROPS) || !info->props) return;
                node->pid = std::atoi(get(info->props, PW_KEY_APP_PROCESS_ID));
                node->binary = get(info->props, PW_KEY_APP_PROCESS_BINARY);
                node->appName = get(info->props, PW_KEY_APP_NAME);
                node->sandbox = get(info->props, "pipewire.access.portal.instance_id");
                node->ready = true;
                static_cast<AppAudioCapture*>(node->owner)->reconcile();
            };
            return e;
        }();
        pw_proxy_add_object_listener(proxy, n.hook.get(), &nodeEvents, &n);
        return;
    } else if (std::strcmp(type, PW_TYPE_INTERFACE_Port) == 0) {
        Port p;
        p.node = static_cast<uint32_t>(std::atoi(get(props, PW_KEY_NODE_ID)));
        p.output = std::strcmp(get(props, PW_KEY_PORT_DIRECTION), "out") == 0;
        p.channel = get(props, PW_KEY_AUDIO_CHANNEL);
        if (std::strcmp(get(props, PW_KEY_PORT_MONITOR), "true") == 0) return;  // never the monitor ports
        ports_[id] = p;
    } else {
        return;
    }
    reconcile();
}

void AppAudioCapture::onGlobalRemove(uint32_t id) {
    if (auto it = nodes_.find(id); it != nodes_.end()) {
        if (it->second.proxy) {
            spa_hook_remove(it->second.hook.get());
            pw_proxy_destroy(it->second.proxy);
        }
        nodes_.erase(it);
    }
    ports_.erase(id);
    for (auto it = links_.begin(); it != links_.end();) {
        if (it->first.first == id || it->first.second == id) {
            if (it->second) pw_proxy_destroy(it->second);
            it = links_.erase(it);
        } else {
            ++it;
        }
    }
}

// Loop thread (or with the loop locked): links exactly the ports of matching playback streams to ours.
void AppAudioCapture::reconcile() {
    if (!stream_ || !core_) return;
    const uint32_t self = pw_stream_get_node_id(stream_);
    if (self == SPA_ID_INVALID) return;
    std::map<std::string, uint32_t> ours;  // channel -> our input port
    for (const auto& [id, p] : ports_)
        if (p.node == self && !p.output) ours[p.channel] = id;
    if (ours.empty()) return;

    std::set<std::pair<uint32_t, uint32_t>> want;
    for (const auto& [nid, n] : nodes_) {
        if (!n.playback || !n.ready || nid == self) continue;
        AudioStreamInfo info{nid, n.pid, n.binary, n.appName, n.sandbox};
        if (!matcher_ || !matcher_(info)) continue;
        for (const auto& [pid, p] : ports_) {
            if (p.node != nid || !p.output) continue;
            auto exact = ours.find(p.channel);
            if (exact != ours.end()) want.insert({pid, exact->second});
            else for (const auto& [ch, in] : ours) want.insert({pid, in});  // mono or unusual layouts: into every channel
        }
    }
    for (auto it = links_.begin(); it != links_.end();) {
        if (want.count(it->first)) {
            ++it;
            continue;
        }
        if (it->second) pw_proxy_destroy(it->second);
        it = links_.erase(it);
    }
    for (const auto& key : want) {
        if (links_.count(key)) continue;
        const Port& out = ports_[key.first];
        pw_properties* props = pw_properties_new(nullptr, nullptr);
        pw_properties_setf(props, PW_KEY_LINK_OUTPUT_NODE, "%u", out.node);
        pw_properties_setf(props, PW_KEY_LINK_OUTPUT_PORT, "%u", key.first);
        pw_properties_setf(props, PW_KEY_LINK_INPUT_NODE, "%u", self);
        pw_properties_setf(props, PW_KEY_LINK_INPUT_PORT, "%u", key.second);
        auto* link = static_cast<pw_proxy*>(
            pw_core_create_object(core_, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &props->dict, 0));
        pw_properties_free(props);
        links_[key] = link;
    }
}

void AppAudioCapture::setMatcher(Matcher matcher) {
    if (!loop_) return;
    pw_thread_loop_lock(loop_);
    matcher_ = std::move(matcher);
    reconcile();
    pw_thread_loop_unlock(loop_);
}

bool AppAudioCapture::start(Matcher matcher, PwCapture::Callback cb, std::string& error) {
    stop();
    pwGlobalInit();
    matcher_ = std::move(matcher);
    cb_ = std::move(cb);
    loop_ = pw_thread_loop_new("ls-audio-apps", nullptr);
    ctx_ = loop_ ? pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0) : nullptr;
    if (!ctx_ || pw_thread_loop_start(loop_) < 0) {
        error = "cannot start PipeWire";
        stop();
        return false;
    }
    pw_thread_loop_lock(loop_);
    core_ = pw_context_connect(ctx_, nullptr, 0);
    if (!core_) {
        pw_thread_loop_unlock(loop_);
        error = "cannot connect to PipeWire";
        stop();
        return false;
    }
    pw_properties* props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Game", PW_KEY_APP_NAME, "Lightstop",
        PW_KEY_NODE_NAME, "lightstop-apps", PW_KEY_NODE_DESCRIPTION, "Lightstop app audio", PW_KEY_NODE_LATENCY, "480/48000",
        PW_KEY_NODE_ALWAYS_PROCESS, "true", PW_KEY_NODE_DONT_RECONNECT, "true", nullptr);
    stream_ = pw_stream_new(core_, "lightstop-apps", props);
    static const pw_stream_events streamEvents = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.process = [](void* d) {
            auto* self = static_cast<AppAudioCapture*>(d);
            pwDeliverAudio(self->stream(), self->callback());
        };
        e.state_changed = [](void* d, pw_stream_state, pw_stream_state s, const char* err) {
            auto* self = static_cast<AppAudioCapture*>(d);
            if (s == PW_STREAM_STATE_ERROR) LS_WARN("audio: app audio stream error: %s", err ? err : "?");
            if (s == PW_STREAM_STATE_PAUSED || s == PW_STREAM_STATE_STREAMING) self->reconcile();  // our ports exist now
        };
        return e;
    }();
    streamHook_ = new spa_hook{};
    pw_stream_add_listener(stream_, static_cast<spa_hook*>(streamHook_), &streamEvents, this);

    uint8_t podBuf[1024];
    spa_pod_builder bld = SPA_POD_BUILDER_INIT(podBuf, sizeof podBuf);
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = kAudioRate;
    info.channels = kAudioChannels;
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    const spa_pod* params[1] = {spa_format_audio_raw_build(&bld, SPA_PARAM_EnumFormat, &info)};
    int rc = pw_stream_connect(stream_, PW_DIRECTION_INPUT, PW_ID_ANY,
                               static_cast<pw_stream_flags>(PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS), params, 1);
    if (rc < 0) {
        pw_thread_loop_unlock(loop_);
        error = std::string("PipeWire connect failed: ") + spa_strerror(rc);
        stop();
        return false;
    }

    registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
    static const pw_registry_events regEvents = [] {
        pw_registry_events e{};
        e.version = PW_VERSION_REGISTRY_EVENTS;
        e.global = [](void* d, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props) {
            static_cast<AppAudioCapture*>(d)->onGlobal(id, type, props);
        };
        e.global_remove = [](void* d, uint32_t id) { static_cast<AppAudioCapture*>(d)->onGlobalRemove(id); };
        return e;
    }();
    registryHook_ = new spa_hook{};
    pw_registry_add_listener(registry_, static_cast<spa_hook*>(registryHook_), &regEvents, this);
    pw_thread_loop_unlock(loop_);
    LS_INFO("audio: app audio capturing");
    return true;
}

void AppAudioCapture::stop() {
    if (loop_) {
        pw_thread_loop_lock(loop_);
        for (auto& [k, l] : links_)
            if (l) pw_proxy_destroy(l);
        links_.clear();
        for (auto& [id, n] : nodes_)
            if (n.proxy) {
                spa_hook_remove(n.hook.get());
                pw_proxy_destroy(n.proxy);
            }
        nodes_.clear();
        if (registryHook_) spa_hook_remove(static_cast<spa_hook*>(registryHook_));
        if (streamHook_) spa_hook_remove(static_cast<spa_hook*>(streamHook_));
        if (registry_) pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
        if (stream_) pw_stream_destroy(stream_);
        registry_ = nullptr;
        stream_ = nullptr;
        if (core_) pw_core_disconnect(core_);
        core_ = nullptr;
        pw_thread_loop_unlock(loop_);
        pw_thread_loop_stop(loop_);
    }
    if (ctx_) pw_context_destroy(ctx_);
    if (loop_) pw_thread_loop_destroy(loop_);
    ctx_ = nullptr;
    loop_ = nullptr;
    delete static_cast<spa_hook*>(registryHook_);
    delete static_cast<spa_hook*>(streamHook_);
    registryHook_ = streamHook_ = nullptr;
    ports_.clear();
}

}  // namespace ls
