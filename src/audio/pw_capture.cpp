// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "pw_capture.hpp"

#include "../common/util.hpp"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

#include <cstring>
#include <mutex>

namespace ls {

void pwGlobalInit() {
    static std::once_flag once;
    std::call_once(once, [] { pw_init(nullptr, nullptr); });
}

namespace {
struct DeviceScan {
    pw_main_loop* loop = nullptr;
    pw_core* core = nullptr;
    int syncSeq = 0;
    std::vector<AudioDevice> out;
};
}  // namespace

std::vector<AudioDevice> listAudioDevices(int timeoutMs) {
    pwGlobalInit();
    DeviceScan scan;
    scan.loop = pw_main_loop_new(nullptr);
    if (!scan.loop) return {};
    pw_context* ctx = pw_context_new(pw_main_loop_get_loop(scan.loop), nullptr, 0);
    scan.core = ctx ? pw_context_connect(ctx, nullptr, 0) : nullptr;
    if (!scan.core) {
        if (ctx) pw_context_destroy(ctx);
        pw_main_loop_destroy(scan.loop);
        return {};
    }
    pw_registry* reg = pw_core_get_registry(scan.core, PW_VERSION_REGISTRY, 0);

    static const pw_registry_events regEvents = [] {
        pw_registry_events e{};
        e.version = PW_VERSION_REGISTRY_EVENTS;
        e.global = [](void* data, uint32_t, uint32_t, const char* type, uint32_t, const spa_dict* props) {
            auto* sc = static_cast<DeviceScan*>(data);
            if (!props || std::strcmp(type, PW_TYPE_INTERFACE_Node) != 0) return;
            const char* cls = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
            const char* name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
            if (!cls || !name) return;
            bool sink = std::strcmp(cls, "Audio/Sink") == 0;
            bool source = std::strcmp(cls, "Audio/Source") == 0;
            if (!sink && !source) return;
            const char* desc = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
            if (!desc) desc = spa_dict_lookup(props, PW_KEY_NODE_NICK);
            sc->out.push_back({name, desc ? desc : name, sink});
        };
        return e;
    }();
    static const pw_core_events coreEvents = [] {
        pw_core_events e{};
        e.version = PW_VERSION_CORE_EVENTS;
        e.done = [](void* data, uint32_t id, int seq) {
            auto* sc = static_cast<DeviceScan*>(data);
            if (id == PW_ID_CORE && seq == sc->syncSeq) pw_main_loop_quit(sc->loop);
        };
        e.error = [](void* data, uint32_t, int, int, const char*) { pw_main_loop_quit(static_cast<DeviceScan*>(data)->loop); };
        return e;
    }();
    spa_hook regHook{}, coreHook{};
    pw_registry_add_listener(reg, &regHook, &regEvents, &scan);
    pw_core_add_listener(scan.core, &coreHook, &coreEvents, &scan);
    scan.syncSeq = pw_core_sync(scan.core, PW_ID_CORE, 0);  // "done" arrives after every existing global

    spa_source* timer = pw_loop_add_timer(pw_main_loop_get_loop(scan.loop),
                                          [](void* data, uint64_t) { pw_main_loop_quit(static_cast<DeviceScan*>(data)->loop); }, &scan);
    timespec ts{timeoutMs / 1000, (timeoutMs % 1000) * 1000000L};
    pw_loop_update_timer(pw_main_loop_get_loop(scan.loop), timer, &ts, nullptr, false);
    pw_main_loop_run(scan.loop);

    pw_loop_destroy_source(pw_main_loop_get_loop(scan.loop), timer);
    spa_hook_remove(&regHook);
    spa_hook_remove(&coreHook);
    pw_proxy_destroy(reinterpret_cast<pw_proxy*>(reg));
    pw_core_disconnect(scan.core);
    pw_context_destroy(ctx);
    pw_main_loop_destroy(scan.loop);
    return scan.out;
}

PwCapture::PwCapture() = default;

PwCapture::~PwCapture() { stop(); }

void PwCapture::onStateChanged(void* data, int /*old*/, int state, const char* error) {
    auto* self = static_cast<PwCapture*>(data);
    const char* what = self->src_ == Source::Desktop ? "desktop audio" : "microphone";
    if (state == PW_STREAM_STATE_ERROR) LS_WARN("audio: %s stream error: %s", what, error ? error : "?");
    else if (state == PW_STREAM_STATE_STREAMING) LS_INFO("audio: %s capturing", what);
}

void pwDeliverAudio(pw_stream* stream, const PwCapture::Callback& cb) {
    pw_buffer* b = pw_stream_dequeue_buffer(stream);
    if (!b) return;
    spa_buffer* buf = b->buffer;
    if (buf->n_datas >= 1 && buf->datas[0].data && buf->datas[0].chunk) {
        const spa_chunk* ch = buf->datas[0].chunk;
        uint32_t offset = std::min(ch->offset, buf->datas[0].maxsize);
        uint32_t size = std::min(ch->size, buf->datas[0].maxsize - offset);
        int frames = static_cast<int>(size / (sizeof(float) * kAudioChannels));
        if (frames > 0 && cb) {
            // Time of the first sample: "now" minus what is still queued between the device and us.
            int64_t captureUs = monotonicUs();
            pw_time t{};
            if (pw_stream_get_time_n(stream, &t, sizeof t) == 0 && t.rate.denom > 0 && t.now > 0) {
                int64_t nowUs = t.now / 1000;
                int64_t delayUs = t.delay * 1000000ll * t.rate.num / t.rate.denom;
                captureUs = nowUs - delayUs - static_cast<int64_t>(frames) * 1000000ll / kAudioRate;
            } else {
                captureUs -= static_cast<int64_t>(frames) * 1000000ll / kAudioRate;
            }
            const auto* samples = reinterpret_cast<const float*>(static_cast<const uint8_t*>(buf->datas[0].data) + offset);
            cb(samples, frames, captureUs);
        }
    }
    pw_stream_queue_buffer(stream, b);
}

void PwCapture::onProcess(void* data) {
    auto* self = static_cast<PwCapture*>(data);
    pwDeliverAudio(self->stream_, self->cb_);
}

bool PwCapture::start(Source src, const std::string& target, Callback cb, std::string& error) {
    stop();
    pwGlobalInit();
    src_ = src;
    cb_ = std::move(cb);
    loop_ = pw_thread_loop_new(src == Source::Desktop ? "ls-audio-desktop" : "ls-audio-mic", nullptr);
    if (!loop_) {
        error = "cannot create PipeWire loop";
        return false;
    }
    pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                                             PW_KEY_MEDIA_ROLE, src == Source::Desktop ? "Game" : "Communication",
                                             PW_KEY_APP_NAME, "Lightstop", PW_KEY_NODE_NAME,
                                             src == Source::Desktop ? "lightstop-desktop" : "lightstop-mic",
                                             PW_KEY_NODE_DESCRIPTION,
                                             src == Source::Desktop ? "Lightstop desktop audio" : "Lightstop microphone",
                                             nullptr);
    if (src == Source::Desktop) pw_properties_set(props, PW_KEY_STREAM_CAPTURE_SINK, "true");
    if (!target.empty()) pw_properties_set(props, PW_KEY_TARGET_OBJECT, target.c_str());
    // ~10 ms quantum: small enough for tight sync, large enough to cost nothing.
    pw_properties_set(props, PW_KEY_NODE_LATENCY, "480/48000");

    static const pw_stream_events events = [] {
        pw_stream_events e{};
        e.version = PW_VERSION_STREAM_EVENTS;
        e.process = &PwCapture::onProcess;
        e.state_changed = [](void* d, pw_stream_state o, pw_stream_state s, const char* err) {
            PwCapture::onStateChanged(d, o, s, err);
        };
        return e;
    }();
    pw_thread_loop_lock(loop_);
    // new_simple registers `events` with its own internal listener for the lifetime of the stream.
    stream_ = pw_stream_new_simple(pw_thread_loop_get_loop(loop_), "lightstop-capture", props, &events, this);
    if (!stream_) {
        pw_thread_loop_unlock(loop_);
        error = "cannot create PipeWire stream (is PipeWire running?)";
        stop();
        return false;
    }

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
                               static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
                                                            PW_STREAM_FLAG_RT_PROCESS),
                               params, 1);
    if (rc < 0) {
        pw_thread_loop_unlock(loop_);
        error = std::string("PipeWire connect failed: ") + spa_strerror(rc);
        stop();
        return false;
    }
    pw_thread_loop_unlock(loop_);
    if (pw_thread_loop_start(loop_) < 0) {
        error = "cannot start PipeWire loop";
        stop();
        return false;
    }
    return true;
}

void PwCapture::stop() {
    if (loop_) pw_thread_loop_stop(loop_);
    if (stream_) {
        pw_stream_destroy(stream_);
        stream_ = nullptr;
    }
    if (loop_) {
        pw_thread_loop_destroy(loop_);
        loop_ = nullptr;
    }
}

}  // namespace ls
