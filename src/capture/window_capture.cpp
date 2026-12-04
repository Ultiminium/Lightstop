// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "window_capture.hpp"

#include "../common/util.hpp"
#include "zkde-screencast-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <spa/utils/result.h>
#include <wayland-client.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <cstring>

namespace ls {

void pwGlobalInit();  // pw_capture.cpp

namespace {

struct FormatPair { spa_video_format spa; uint32_t drm; };
constexpr FormatPair kFormats[] = {
    {SPA_VIDEO_FORMAT_BGRx, DRM_FORMAT_XRGB8888},
    {SPA_VIDEO_FORMAT_BGRA, DRM_FORMAT_ARGB8888},
    {SPA_VIDEO_FORMAT_RGBx, DRM_FORMAT_XBGR8888},
    {SPA_VIDEO_FORMAT_RGBA, DRM_FORMAT_ABGR8888},
};

uint32_t drmFromSpa(uint32_t spa) {
    for (const auto& f : kFormats)
        if (f.spa == spa) return f.drm;
    return 0;
}

}  // namespace

struct WindowCapture::Stream {
    WindowCapture* owner = nullptr;
    std::string uuid;
    zkde_screencast_stream_unstable_v1* wl = nullptr;
    pw_stream* pw = nullptr;
    spa_hook hook{};
    bool connected = false;
    // Negotiated format.
    uint32_t fourcc = 0;
    uint64_t modifier = DRM_FORMAT_MOD_INVALID;
    uint32_t width = 0, height = 0;
    // Buffers we hold: the newest unread one, and the one handed out last.
    pw_buffer* pending = nullptr;
    pw_buffer* current = nullptr;
    uint64_t sequence = 0;
};

namespace {

const zkde_screencast_stream_unstable_v1_listener kStreamListener = {
    // closed
    [](void* data, zkde_screencast_stream_unstable_v1*) {
        auto* s = static_cast<WindowCapture::Stream*>(data);
        LS_INFO("windows: KWin closed the stream of %s", s->uuid.c_str());
    },
    // created (deprecated since v6: the serial event follows instead)
    [](void* data, zkde_screencast_stream_unstable_v1*, uint32_t node) {
        auto* s = static_cast<WindowCapture::Stream*>(data);
        if (s->owner->screencastVersionForStreams() < 6) s->owner->connectFromWayland(*s, 0, node);
    },
    // failed
    [](void* data, zkde_screencast_stream_unstable_v1*, const char* error) {
        auto* s = static_cast<WindowCapture::Stream*>(data);
        LS_WARN("windows: KWin cannot stream %s: %s", s->uuid.c_str(), error ? error : "?");
    },
    // serial
    [](void* data, zkde_screencast_stream_unstable_v1*, uint32_t hi, uint32_t lo) {
        auto* s = static_cast<WindowCapture::Stream*>(data);
        s->owner->connectFromWayland(*s, (static_cast<uint64_t>(hi) << 32) | lo, 0);
    },
};

void onParamChanged(void* data, uint32_t id, const spa_pod* param) {
    auto* s = static_cast<WindowCapture::Stream*>(data);
    if (id != SPA_PARAM_Format || !param) return;
    spa_video_info_raw info{};
    if (spa_format_video_raw_parse(param, &info) < 0) return;
    s->fourcc = drmFromSpa(info.format);
    s->modifier = (info.flags & SPA_VIDEO_FLAG_MODIFIER) ? info.modifier : DRM_FORMAT_MOD_INVALID;
    s->width = info.size.width;
    s->height = info.size.height;

    uint8_t buf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    const spa_pod* params[2];
    // Two buffers can be ours at a time (newest unread + the one being converted); KWin needs the rest.
    params[0] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(5, 4, 16),
        SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf)));
    params[1] = static_cast<const spa_pod*>(spa_pod_builder_add_object(
        &b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop), SPA_PARAM_META_size,
        SPA_POD_Int(sizeof(spa_meta_region))));
    pw_stream_update_params(s->pw, params, 2);
    LS_INFO("windows: %s streams %ux%u (fourcc %.4s, modifier 0x%llx)", s->uuid.c_str(), s->width, s->height,
            reinterpret_cast<const char*>(&s->fourcc), static_cast<unsigned long long>(s->modifier));
}

void onProcess(void* data) {
    auto* s = static_cast<WindowCapture::Stream*>(data);
    pw_buffer* newest = nullptr;
    while (pw_buffer* b = pw_stream_dequeue_buffer(s->pw)) {
        const spa_buffer* sb = b->buffer;
        bool ok = sb->n_datas > 0 && sb->datas[0].type == SPA_DATA_DmaBuf && sb->datas[0].fd >= 0 &&
                  !(sb->datas[0].chunk && (sb->datas[0].chunk->flags & SPA_CHUNK_FLAG_CORRUPTED));
        if (!ok) {
            pw_stream_queue_buffer(s->pw, b);
            continue;
        }
        if (newest) pw_stream_queue_buffer(s->pw, newest);
        newest = b;
    }
    if (!newest) return;
    if (s->pending) pw_stream_queue_buffer(s->pw, s->pending);
    s->pending = newest;
    ++s->sequence;
}

void onRemoveBuffer(void* data, pw_buffer* b) {
    auto* s = static_cast<WindowCapture::Stream*>(data);
    if (s->pending == b) s->pending = nullptr;
    if (s->current == b) s->current = nullptr;
}

void onStateChanged(void* data, pw_stream_state, pw_stream_state state, const char* error) {
    auto* s = static_cast<WindowCapture::Stream*>(data);
    if (state == PW_STREAM_STATE_ERROR) LS_WARN("windows: stream of %s failed: %s", s->uuid.c_str(), error ? error : "?");
}

const pw_stream_events kPwEvents = [] {
    pw_stream_events e{};
    e.version = PW_VERSION_STREAM_EVENTS;
    e.state_changed = onStateChanged;
    e.param_changed = onParamChanged;
    e.process = onProcess;
    e.remove_buffer = onRemoveBuffer;
    return e;
}();

}  // namespace

WindowCapture::WindowCapture() = default;
WindowCapture::~WindowCapture() { stop(); }

uint32_t WindowCapture::screencastVersionForStreams() const { return screencastVersion_; }

bool WindowCapture::start(const std::map<uint32_t, std::vector<uint64_t>>& modifiers, std::string& error) {
    if (running()) return true;
    modifiers_ = modifiers;
    display_ = wl_display_connect(nullptr);
    if (!display_) {
        error = "no Wayland display";
        return false;
    }
    registry_ = wl_display_get_registry(display_);
    static const wl_registry_listener regListener = {
        [](void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
            auto* self = static_cast<WindowCapture*>(data);
            if (std::strcmp(iface, zkde_screencast_unstable_v1_interface.name) == 0) {
                self->screencastVersion_ = std::min<uint32_t>(version, 6);
                self->screencast_ = static_cast<zkde_screencast_unstable_v1*>(
                    wl_registry_bind(reg, name, &zkde_screencast_unstable_v1_interface, self->screencastVersion_));
            }
        },
        [](void*, wl_registry*, uint32_t) {},
    };
    wl_registry_add_listener(registry_, &regListener, this);
    wl_display_roundtrip(display_);
    if (!screencast_) {
        error = "the compositor does not offer window capture to Lightstop (zkde_screencast_unstable_v1)";
        stop();
        return false;
    }
    pwGlobalInit();
    pwLoop_ = pw_thread_loop_new("ls-windows-pw", nullptr);
    pwCtx_ = pwLoop_ ? pw_context_new(pw_thread_loop_get_loop(pwLoop_), nullptr, 0) : nullptr;
    if (!pwCtx_ || pw_thread_loop_start(pwLoop_) < 0) {
        error = "cannot start PipeWire";
        stop();
        return false;
    }
    pw_thread_loop_lock(pwLoop_);
    pwCore_ = pw_context_connect(pwCtx_, nullptr, 0);
    pw_thread_loop_unlock(pwLoop_);
    if (!pwCore_) {
        error = "cannot connect to PipeWire";
        stop();
        return false;
    }
    wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    run_ = true;
    th_ = std::thread([this] { threadMain(); });
    return true;
}

void WindowCapture::stop() {
    if (th_.joinable()) {
        runOnThread([this] {
            std::lock_guard lk(streamsMutex_);
            for (auto& [id, s] : streams_) closeStream(*s);
            streams_.clear();
            wl_display_flush(display_);
            run_ = false;
        });
        th_.join();
    }
    if (pwLoop_) pw_thread_loop_stop(pwLoop_);
    if (pwCore_) pw_core_disconnect(pwCore_);
    if (pwCtx_) pw_context_destroy(pwCtx_);
    if (pwLoop_) pw_thread_loop_destroy(pwLoop_);
    pwCore_ = nullptr;
    pwCtx_ = nullptr;
    pwLoop_ = nullptr;
    if (screencast_) zkde_screencast_unstable_v1_destroy(screencast_);
    if (registry_) wl_registry_destroy(registry_);
    if (display_) wl_display_disconnect(display_);
    screencast_ = nullptr;
    registry_ = nullptr;
    display_ = nullptr;
    if (wakeFd_ >= 0) close(wakeFd_);
    wakeFd_ = -1;
}

void WindowCapture::runOnThread(std::function<void()> fn) {
    {
        std::lock_guard lk(cmdMutex_);
        cmds_.push_back(std::move(fn));
    }
    uint64_t one = 1;
    if (write(wakeFd_, &one, sizeof one) < 0) {
    }
}

void WindowCapture::threadMain() {
    pthread_setname_np(pthread_self(), "ls-windows-wl");
    const int wlFd = wl_display_get_fd(display_);
    while (run_) {
        while (wl_display_prepare_read(display_) != 0) wl_display_dispatch_pending(display_);
        wl_display_flush(display_);
        pollfd pfd[2] = {{wlFd, POLLIN, 0}, {wakeFd_, POLLIN, 0}};
        int n = poll(pfd, 2, 1000);
        if (n > 0 && (pfd[0].revents & POLLIN)) wl_display_read_events(display_);
        else wl_display_cancel_read(display_);
        if (n > 0 && (pfd[0].revents & (POLLERR | POLLHUP))) {
            LS_WARN("windows: lost the Wayland connection");
            break;
        }
        wl_display_dispatch_pending(display_);
        if (n > 0 && (pfd[1].revents & POLLIN)) {
            uint64_t v;
            if (read(wakeFd_, &v, sizeof v) < 0) {
            }
            std::vector<std::function<void()>> cmds;
            {
                std::lock_guard lk(cmdMutex_);
                cmds.swap(cmds_);
            }
            for (auto& c : cmds) c();
        }
    }
}

void WindowCapture::setWindows(const std::vector<std::string>& uuids, bool cursor) {
    if (!running()) return;
    runOnThread([this, uuids, cursor] {
        std::lock_guard lk(streamsMutex_);
        if (cursor != cursor_) {  // the pointer mode is chosen when a stream opens
            for (auto& [id, s] : streams_) closeStream(*s);
            streams_.clear();
            cursor_ = cursor;
        }
        for (auto it = streams_.begin(); it != streams_.end();) {
            bool keep = false;
            for (const auto& u : uuids) keep |= u == it->first;
            if (keep) {
                ++it;
                continue;
            }
            closeStream(*it->second);
            it = streams_.erase(it);
        }
        for (const auto& u : uuids)
            if (!streams_.count(u)) openStream(u);
    });
}

void WindowCapture::openStream(const std::string& uuid) {
    auto s = std::make_unique<Stream>();
    s->owner = this;
    s->uuid = uuid;
    s->wl = zkde_screencast_unstable_v1_stream_window(screencast_, uuid.c_str(),
                                                      cursor_ ? ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_EMBEDDED
                                                              : ZKDE_SCREENCAST_UNSTABLE_V1_POINTER_HIDDEN);
    zkde_screencast_stream_unstable_v1_add_listener(s->wl, &kStreamListener, s.get());
    streams_[uuid] = std::move(s);
}

// Wayland thread, from a stream event.
void WindowCapture::connectFromWayland(Stream& s, uint64_t serial, uint32_t nodeId) {
    if (s.connected) return;
    s.connected = true;
    pw_thread_loop_lock(pwLoop_);
    pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE,
                                             "Screen", PW_KEY_NODE_NAME, "lightstop-window", nullptr);
    if (serial) pw_properties_setf(props, PW_KEY_TARGET_OBJECT, "%llu", static_cast<unsigned long long>(serial));
    s.pw = pw_stream_new(pwCore_, "lightstop-window", props);
    if (!s.pw) {
        pw_thread_loop_unlock(pwLoop_);
        LS_WARN("windows: cannot create a PipeWire stream");
        return;
    }
    pw_stream_add_listener(s.pw, &s.hook, &kPwEvents, &s);

    uint8_t buf[8192];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof buf);
    std::vector<const spa_pod*> params;
    for (const auto& f : kFormats) {
        auto it = modifiers_.find(f.drm);
        if (it == modifiers_.end() || it->second.empty()) continue;
        spa_pod_frame fr, ch;
        spa_pod_builder_push_object(&b, &fr, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
                            SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format, SPA_POD_Id(f.spa), 0);
        spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
        spa_pod_builder_push_choice(&b, &ch, SPA_CHOICE_Enum, 0);
        spa_pod_builder_long(&b, static_cast<int64_t>(it->second[0]));
        for (uint64_t m : it->second) spa_pod_builder_long(&b, static_cast<int64_t>(m));
        spa_pod_builder_pop(&b, &ch);
        spa_rectangle def{1920, 1080}, mn{1, 1}, mx{16384, 16384};
        spa_fraction fdef{0, 1}, fmn{0, 1}, fmx{1000, 1};
        spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&def, &mn, &mx), SPA_FORMAT_VIDEO_framerate,
                            SPA_POD_CHOICE_RANGE_Fraction(&fdef, &fmn, &fmx), 0);
        params.push_back(static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &fr)));
    }
    int rc = pw_stream_connect(s.pw, PW_DIRECTION_INPUT, serial ? PW_ID_ANY : nodeId,
                               static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT), params.data(),
                               static_cast<uint32_t>(params.size()));
    pw_thread_loop_unlock(pwLoop_);
    if (rc < 0) LS_WARN("windows: PipeWire connect failed: %s", spa_strerror(rc));
}

void WindowCapture::closeStream(Stream& s) {
    if (s.pw) {
        pw_thread_loop_lock(pwLoop_);
        spa_hook_remove(&s.hook);
        pw_stream_destroy(s.pw);  // returns every buffer, ours included
        s.pw = nullptr;
        s.pending = s.current = nullptr;
        pw_thread_loop_unlock(pwLoop_);
    }
    if (s.wl) zkde_screencast_stream_unstable_v1_close(s.wl);
    s.wl = nullptr;
}

bool WindowCapture::acquire(const std::string& uuid, WindowFrame& out) {
    std::lock_guard lk(streamsMutex_);
    auto it = streams_.find(uuid);
    if (it == streams_.end() || !it->second->pw) return false;
    Stream& s = *it->second;
    pw_thread_loop_lock(pwLoop_);
    if (s.pending) {
        if (s.current) pw_stream_queue_buffer(s.pw, s.current);
        s.current = s.pending;
        s.pending = nullptr;
    }
    bool ok = false;
    if (s.current && s.fourcc) {
        const spa_buffer* sb = s.current->buffer;
        out = WindowFrame{};
        out.planes = std::min<uint32_t>(sb->n_datas, 4);
        for (uint32_t i = 0; i < out.planes; ++i) {
            out.fds[i] = fcntl(static_cast<int>(sb->datas[i].fd), F_DUPFD_CLOEXEC, 0);
            out.offsets[i] = sb->datas[i].chunk ? sb->datas[i].chunk->offset : 0;
            out.pitches[i] = sb->datas[i].chunk ? static_cast<uint32_t>(sb->datas[i].chunk->stride) : 0;
        }
        out.fourcc = s.fourcc;
        out.modifier = s.modifier;
        out.width = s.width;
        out.height = s.height;
        out.cropX = out.cropY = 0;
        out.cropW = s.width;
        out.cropH = s.height;
        if (auto* crop = static_cast<spa_meta_region*>(spa_buffer_find_meta_data(sb, SPA_META_VideoCrop, sizeof(spa_meta_region)))) {
            if (spa_meta_region_is_valid(crop) && crop->region.size.width && crop->region.size.height &&
                crop->region.position.x >= 0 && crop->region.position.y >= 0 &&
                crop->region.position.x + crop->region.size.width <= s.width &&
                crop->region.position.y + crop->region.size.height <= s.height) {
                out.cropX = static_cast<uint32_t>(crop->region.position.x);
                out.cropY = static_cast<uint32_t>(crop->region.position.y);
                out.cropW = crop->region.size.width;
                out.cropH = crop->region.size.height;
            }
        }
        out.sequence = s.sequence;
        ok = out.planes > 0 && out.fds[0] >= 0;
    }
    pw_thread_loop_unlock(pwLoop_);
    return ok;
}

}  // namespace ls
