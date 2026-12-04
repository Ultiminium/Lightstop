// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "mpv_item.hpp"

#include <QMetaObject>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QQuickWindow>

#include <mpv/client.h>
#include <mpv/render_gl.h>

#include <algorithm>
#include <clocale>
#include <cmath>
#include <vector>

namespace {

void* procAddress(void*, const char* name) {
    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    return ctx ? reinterpret_cast<void*>(ctx->getProcAddress(QByteArray(name))) : nullptr;
}

class MpvRenderer : public QQuickFramebufferObject::Renderer {
public:
    explicit MpvRenderer(const MpvItem* item) : item_(item) {
        mpv_opengl_init_params gl{procAddress, nullptr};
        int advanced = 1;
        mpv_render_param params[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
                                     {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl},
                                     {MPV_RENDER_PARAM_ADVANCED_CONTROL, &advanced},
                                     {MPV_RENDER_PARAM_INVALID, nullptr}};
        if (mpv_render_context_create(&ctx_, item->handle(), params) < 0) ctx_ = nullptr;
        if (ctx_)
            mpv_render_context_set_update_callback(ctx_, [](void* p) {
                QMetaObject::invokeMethod(static_cast<QQuickItem*>(p), "update", Qt::QueuedConnection);
            }, const_cast<MpvItem*>(item));
    }
    ~MpvRenderer() override {
        if (ctx_) mpv_render_context_free(ctx_);
    }
    QOpenGLFramebufferObject* createFramebufferObject(const QSize& size) override {
        QOpenGLFramebufferObjectFormat f;
        f.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        return new QOpenGLFramebufferObject(size, f);
    }
    void render() override {
        if (!ctx_) return;
        QOpenGLFramebufferObject* fbo = framebufferObject();
        mpv_opengl_fbo target{static_cast<int>(fbo->handle()), fbo->width(), fbo->height(), 0};
        int flip = 0;
        mpv_render_param params[] = {{MPV_RENDER_PARAM_OPENGL_FBO, &target},
                                     {MPV_RENDER_PARAM_FLIP_Y, &flip},
                                     {MPV_RENDER_PARAM_INVALID, nullptr}};
        mpv_render_context_render(ctx_, params);
    }

private:
    const MpvItem* item_;
    mpv_render_context* ctx_ = nullptr;
};

}  // namespace

MpvItem::MpvItem(QQuickItem* parent) : QQuickFramebufferObject(parent) {
    std::setlocale(LC_NUMERIC, "C");  // libmpv requires it
    mpv_ = mpv_create();
    if (!mpv_) return;
    auto opt = [this](const char* k, const char* v) { mpv_set_option_string(mpv_, k, v); };
    opt("vo", "libmpv");
    opt("hwdec", "auto-safe");
    opt("profile", "high-quality");          // ewa_lanczossharp upscaling, good downscaling, dithering
    opt("correct-downscaling", "yes");
    opt("linear-downscaling", "yes");
    opt("tone-mapping", "auto");             // HDR clips are mapped to the (SDR) window like any other video
    opt("hdr-compute-peak", "yes");
    opt("keep-open", "yes");
    opt("idle", "yes");
    opt("hr-seek", "yes");
    opt("osc", "no");
    opt("input-default-bindings", "no");
    opt("input-vo-keyboard", "no");
    opt("terminal", "no");
    opt("audio-client-name", "Lightstop");
    if (mpv_initialize(mpv_) < 0) {
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
        return;
    }
    mpv_observe_property(mpv_, 1, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 2, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 3, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 4, "container-fps", MPV_FORMAT_DOUBLE);
    mpv_set_wakeup_callback(mpv_, [](void* p) {
        QMetaObject::invokeMethod(static_cast<MpvItem*>(p), "onMpvEvents", Qt::QueuedConnection);
    }, this);
}

MpvItem::~MpvItem() {
    if (mpv_) mpv_terminate_destroy(mpv_);
}

QQuickFramebufferObject::Renderer* MpvItem::createRenderer() const { return new MpvRenderer(this); }

void MpvItem::command(std::initializer_list<const char*> args) {
    if (!mpv_) return;
    std::vector<const char*> a(args);
    a.push_back(nullptr);
    mpv_command_async(mpv_, 0, a.data());
}

void MpvItem::setSource(const QString& path) {
    if (path == source_) return;
    source_ = path;
    error_.clear();
    emit errorChanged();
    position_ = duration_ = 0;
    emit positionChanged();
    emit durationChanged();
    const QByteArray p = path.toUtf8();
    if (path.isEmpty()) command({"stop"});
    else command({"loadfile", p.constData()});
    emit sourceChanged();
}

void MpvItem::setPaused(bool p) {
    if (!mpv_) return;
    int flag = p;
    mpv_set_property_async(mpv_, 0, "pause", MPV_FORMAT_FLAG, &flag);
}

void MpvItem::setSpeed(double s) {
    if (!mpv_ || s == speed_) return;
    speed_ = s;
    mpv_set_property_async(mpv_, 0, "speed", MPV_FORMAT_DOUBLE, &s);
    emit speedChanged();
}

void MpvItem::setVolume(double v) {
    if (!mpv_ || v == volume_) return;
    volume_ = v;
    double pct = v * 100;
    mpv_set_property_async(mpv_, 0, "volume", MPV_FORMAT_DOUBLE, &pct);
    emit volumeChanged();
}

void MpvItem::setMuted(bool m) {
    if (!mpv_ || m == muted_) return;
    muted_ = m;
    int flag = m;
    mpv_set_property_async(mpv_, 0, "mute", MPV_FORMAT_FLAG, &flag);
    emit mutedChanged();
}

void MpvItem::seek(double seconds) {
    const QByteArray s = QByteArray::number(std::max(0.0, seconds), 'f', 3);
    command({"seek", s.constData(), "absolute+exact"});
}

void MpvItem::frameStep(int frames) {
    command({frames < 0 ? "frame-back-step" : "frame-step"});
}

void MpvItem::stop() { setSource(QString()); }

void MpvItem::onMpvEvents() {
    while (mpv_) {
        mpv_event* e = mpv_wait_event(mpv_, 0);
        if (e->event_id == MPV_EVENT_NONE) break;
        if (e->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            auto* prop = static_cast<mpv_event_property*>(e->data);
            if (e->reply_userdata == 3 && prop->format == MPV_FORMAT_FLAG) {
                paused_ = *static_cast<int*>(prop->data);
                emit pausedChanged();
                continue;
            }
            const double v = prop->format == MPV_FORMAT_DOUBLE ? *static_cast<double*>(prop->data) : 0;
            if (e->reply_userdata == 1) { position_ = v; emit positionChanged(); }
            else if (e->reply_userdata == 2) { duration_ = v; emit durationChanged(); }
            else if (e->reply_userdata == 4) { fps_ = v; emit durationChanged(); }
        } else if (e->event_id == MPV_EVENT_FILE_LOADED) {
            // Lightstop clips keep desktop audio and the microphone on separate tracks: play them together.
            int64_t count = 0, audio = 0;
            mpv_get_property(mpv_, "track-list/count", MPV_FORMAT_INT64, &count);
            QString graph;
            for (int64_t i = 0; i < count; ++i) {
                char* type = mpv_get_property_string(mpv_, QByteArray("track-list/" + QByteArray::number(i) + "/type").constData());
                if (type && QByteArray(type) == "audio") graph += QString("[aid%1]").arg(++audio);
                mpv_free(type);
            }
            graph = audio > 1 ? graph + QString("amix=inputs=%1:normalize=0[ao]").arg(audio) : QString();
            mpv_set_property_string(mpv_, "lavfi-complex", graph.toUtf8().constData());
        } else if (e->event_id == MPV_EVENT_END_FILE) {
            auto* end = static_cast<mpv_event_end_file*>(e->data);
            if (end->reason == MPV_END_FILE_REASON_ERROR) {
                error_ = QString::fromUtf8(mpv_error_string(end->error));
                emit errorChanged();
            }
        }
    }
}
