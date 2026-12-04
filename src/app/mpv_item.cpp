// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "mpv_item.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointF>
#include <QStandardPaths>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <QQuickOpenGLUtils>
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
    explicit MpvRenderer(const MpvItem* item) : item_(item), core_(item->core()) {
        mpv_opengl_init_params gl{procAddress, nullptr};
        int advanced = 1;
        mpv_render_param params[] = {{MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
                                     {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl},
                                     {MPV_RENDER_PARAM_ADVANCED_CONTROL, &advanced},
                                     {MPV_RENDER_PARAM_INVALID, nullptr}};
        if (mpv_render_context_create(&ctx_, item->handle(), params) < 0) ctx_ = nullptr;
        if (ctx_) {
            // The item can be destroyed before the renderer: only ever touch it through a guarded pointer.
            target_ = new QPointer<QQuickItem>(const_cast<MpvItem*>(item));
            mpv_render_context_set_update_callback(ctx_, [](void* p) {
                QPointer<QQuickItem> item = *static_cast<QPointer<QQuickItem>*>(p);
                QMetaObject::invokeMethod(qApp, [item] { if (item) item->update(); }, Qt::QueuedConnection);
            }, target_);
            // Files can only be loaded once a render context exists (mpv's video output fails without one).
            QPointer<QQuickItem> self = target_->data();
            QMetaObject::invokeMethod(qApp, [self] { if (self) static_cast<MpvItem*>(self.data())->renderReady(); },
                                      Qt::QueuedConnection);
        }
    }
    ~MpvRenderer() override {
        if (ctx_) mpv_render_context_free(ctx_);  // before core_ is released (it may destroy mpv)
        if (vao_ && QOpenGLContext::currentContext()) QOpenGLContext::currentContext()->extraFunctions()->glDeleteVertexArrays(1, &vao_);
        delete target_;
    }
    QOpenGLFramebufferObject* createFramebufferObject(const QSize& size) override {
        QOpenGLFramebufferObjectFormat f;
        f.setAttachment(QOpenGLFramebufferObject::NoAttachment);
        return new QOpenGLFramebufferObject(size, f);
    }
    void render() override {
        if (!ctx_) return;
        QOpenGLFramebufferObject* out = framebufferObject();
        if (!core_->hdrDesktop || !ensurePass(out->size())) {
            draw(static_cast<int>(out->handle()), out->size(), 0);
            return;
        }
        // mpv renders the clip as it is (PQ, BT.2020) at 16 bits, then the window's own colour pass.
        draw(static_cast<int>(pq_->handle()), pq_->size(), GL_RGBA16);
        QOpenGLExtraFunctions* gl = QOpenGLContext::currentContext()->extraFunctions();
        out->bind();
        gl->glViewport(0, 0, out->width(), out->height());
        gl->glDisable(GL_BLEND);
        gl->glDisable(GL_DEPTH_TEST);
        gl->glDisable(GL_SCISSOR_TEST);
        gl->glActiveTexture(GL_TEXTURE0);
        gl->glBindTexture(GL_TEXTURE_2D, pq_->texture());
        program_->bind();
        program_->setUniformValue("tex", 0);
        program_->setUniformValue("white", core_->white.load());
        const auto& m = core_->toWindow;
        program_->setUniformValue("toWindow", QMatrix3x3(m.data()));
        if (!vao_) gl->glGenVertexArrays(1, &vao_);
        gl->glBindVertexArray(vao_);
        gl->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        gl->glBindVertexArray(0);
        program_->release();
        QQuickOpenGLUtils::resetOpenGLState();
    }

private:
    void draw(int fbo, QSize size, int format) {
        mpv_opengl_fbo target{fbo, size.width(), size.height(), format};
        int flip = 0;
        mpv_render_param params[] = {{MPV_RENDER_PARAM_OPENGL_FBO, &target},
                                     {MPV_RENDER_PARAM_FLIP_Y, &flip},
                                     {MPV_RENDER_PARAM_INVALID, nullptr}};
        mpv_render_context_render(ctx_, params);
    }
    // The exact inverse of how the compositor draws SDR content on an HDR screen: PQ to nits, the SDR brightness
    // to white, BT.2020 to the SDR primaries, gamma 2.2; dithered to 8 bits.
    bool ensurePass(QSize size) {
        if (!program_) {
            program_ = std::make_unique<QOpenGLShaderProgram>();
            program_->addShaderFromSourceCode(QOpenGLShader::Vertex, R"(#version 130
                out vec2 uv;
                void main() {
                    vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
                    uv = p;
                    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
                })");
            program_->addShaderFromSourceCode(QOpenGLShader::Fragment, R"(#version 130
                in vec2 uv;
                uniform sampler2D tex;
                uniform float white;
                uniform mat3 toWindow;
                vec3 pqToNits(vec3 e) {
                    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
                    vec3 p = pow(clamp(e, 0.0, 1.0), vec3(1.0 / m2));
                    return pow(max(p - c1, 0.0) / (c2 - c3 * p), vec3(1.0 / m1)) * 10000.0;
                }
                void main() {
                    vec3 linear = toWindow * (pqToNits(texture(tex, uv).rgb) / white);
                    vec3 c = pow(clamp(linear, 0.0, 1.0), vec3(1.0 / 2.2));
                    float n = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
                    gl_FragColor = vec4(c + (n - 0.5) / 255.0, 1.0);
                })");
            if (!program_->link()) {
                qWarning("Lightstop: the player's colour pass failed: %s", qPrintable(program_->log()));
                core_->hdrDesktop = false;
                return false;
            }
        }
        if (!pq_ || pq_->size() != size) {
            QOpenGLFramebufferObjectFormat f;
            f.setAttachment(QOpenGLFramebufferObject::NoAttachment);
            f.setInternalTextureFormat(GL_RGBA16);
            pq_ = std::make_unique<QOpenGLFramebufferObject>(size, f);
        }
        return pq_->isValid();
    }

    const MpvItem* item_;
    std::shared_ptr<MpvCore> core_;
    mpv_render_context* ctx_ = nullptr;
    QPointer<QQuickItem>* target_ = nullptr;
    std::unique_ptr<QOpenGLFramebufferObject> pq_;
    std::unique_ptr<QOpenGLShaderProgram> program_;
    GLuint vao_ = 0;
};

// How the compositor shows SDR windows on an HDR screen: their white level (nits) and the colour space SDR pixels
// are taken to be in. KWin draws SDR content (games, the desktop, this window) at its "SDR brightness", in primaries
// between sRGB and the screen's own (its "SDR colour intensity"), with gamma 2.2. A clip of that screen holds
// exactly that light, so the player undoes the same mapping and the clip looks like the game did.
struct DisplayColour {
    int sdrWhite = 0;  // 0: not an HDR screen (or unknown)
    QPointF red{0.64, 0.33}, green{0.30, 0.60}, blue{0.15, 0.06}, white{0.3127, 0.3290};
};

// Chromaticity of the screen from its EDID (base block bytes 25-34), or false.
bool edidPrimaries(const QByteArray& e, DisplayColour& c) {
    if (e.size() < 128) return false;
    const auto b = [&](int i) { return static_cast<unsigned char>(e[i]); };
    const auto xy = [&](int hi, int lo, int shift) { return ((b(hi) << 2) | ((b(lo) >> shift) & 3)) / 1024.0; };
    DisplayColour n;
    n.red = {xy(27, 25, 6), xy(28, 25, 4)};
    n.green = {xy(29, 25, 2), xy(30, 25, 0)};
    n.blue = {xy(31, 26, 6), xy(32, 26, 4)};
    n.white = {xy(33, 26, 2), xy(34, 26, 0)};
    for (const QPointF& p : {n.red, n.green, n.blue, n.white})
        if (p.x() <= 0 || p.y() <= 0) return false;
    c.red = n.red, c.green = n.green, c.blue = n.blue, c.white = n.white;
    return true;
}

DisplayColour displayColour() {
    DisplayColour c;
    // Development: LIGHTSTOP_DISPLAY_COLOUR="sdrWhite wideness rx ry gx gy bx by wx wy".
    if (const QStringList v = qEnvironmentVariable("LIGHTSTOP_DISPLAY_COLOUR").split(' ', Qt::SkipEmptyParts); v.size() == 10) {
        c.sdrWhite = v[0].toInt();
        DisplayColour n;
        n.red = {v[2].toDouble(), v[3].toDouble()}, n.green = {v[4].toDouble(), v[5].toDouble()};
        n.blue = {v[6].toDouble(), v[7].toDouble()}, n.white = {v[8].toDouble(), v[9].toDouble()};
        const double f = v[1].toDouble();
        const auto mix = [f](QPointF a, QPointF b) { return a * (1 - f) + b * f; };
        c.red = mix(c.red, n.red), c.green = mix(c.green, n.green), c.blue = mix(c.blue, n.blue), c.white = mix(c.white, n.white);
        return c;
    }
    QFile f(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/kwinoutputconfig.json");
    if (!f.open(QIODevice::ReadOnly)) return c;
    for (const QJsonValue& section : QJsonDocument::fromJson(f.readAll()).array()) {
        if (section["name"].toString() != "outputs") continue;
        for (const QJsonValue& v : section["data"].toArray()) {
            const QJsonObject o = v.toObject();
            if (!o["highDynamicRange"].toBool()) continue;
            // Only a screen that is plugged in now.
            const QString connector = o["connectorName"].toString();
            QByteArray edid;
            bool connected = false;
            for (const QFileInfo& d : QDir("/sys/class/drm").entryInfoList({"card*-" + connector}, QDir::Dirs | QDir::System)) {
                QFile status(d.filePath() + "/status"), e(d.filePath() + "/edid");
                if (status.open(QIODevice::ReadOnly) && status.readAll().trimmed() == "connected") {
                    connected = true;
                    if (e.open(QIODevice::ReadOnly)) edid = e.readAll();
                }
            }
            if (!connected) continue;
            c.sdrWhite = o["sdrBrightness"].toInt(200);
            const double wide = std::clamp(o["sdrGamutWideness"].toDouble(0), 0.0, 1.0);
            DisplayColour n;
            if (wide > 0 && edidPrimaries(edid, n)) {
                const auto mix = [wide](QPointF a, QPointF b) { return a * (1 - wide) + b * wide; };
                c.red = mix(c.red, n.red), c.green = mix(c.green, n.green), c.blue = mix(c.blue, n.blue);
                c.white = mix(c.white, n.white);
            }
            return c;
        }
    }
    return c;
}

// Row-major matrix from linear BT.2020 to linear RGB in the given primaries (both absolute, through XYZ).
std::array<float, 9> bt2020To(const DisplayColour& d) {
    using M = std::array<double, 9>;
    const auto mul = [](const M& a, const M& b) {
        M r{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                for (int k = 0; k < 3; ++k) r[i * 3 + j] += a[i * 3 + k] * b[k * 3 + j];
        return r;
    };
    const auto inverse = [](const M& m) {
        const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
        return M{(m[4] * m[8] - m[5] * m[7]) / det, (m[2] * m[7] - m[1] * m[8]) / det, (m[1] * m[5] - m[2] * m[4]) / det,
                 (m[5] * m[6] - m[3] * m[8]) / det, (m[0] * m[8] - m[2] * m[6]) / det, (m[2] * m[3] - m[0] * m[5]) / det,
                 (m[3] * m[7] - m[4] * m[6]) / det, (m[1] * m[6] - m[0] * m[7]) / det, (m[0] * m[4] - m[1] * m[3]) / det};
    };
    const auto toXyz = [&](QPointF r, QPointF g, QPointF b, QPointF w) {  // RGB -> XYZ for these primaries
        const auto col = [](QPointF p) { return std::array<double, 3>{p.x() / p.y(), 1.0, (1 - p.x() - p.y()) / p.y()}; };
        const auto R = col(r), G = col(g), B = col(b), W = col(w);
        const M P{R[0], G[0], B[0], R[1], G[1], B[1], R[2], G[2], B[2]};
        const M Pi = inverse(P);
        double S[3];
        for (int i = 0; i < 3; ++i) S[i] = Pi[i * 3] * W[0] + Pi[i * 3 + 1] * W[1] + Pi[i * 3 + 2] * W[2];
        M out{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) out[i * 3 + j] = P[i * 3 + j] * S[j];
        return out;
    };
    const M src = toXyz({0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}, {0.3127, 0.3290});
    const M m = mul(inverse(toXyz(d.red, d.green, d.blue, d.white)), src);
    std::array<float, 9> f;
    for (int i = 0; i < 9; ++i) f[i] = static_cast<float>(m[i]);
    return f;
}

}  // namespace

MpvItem::MpvItem(QQuickItem* parent) : QQuickFramebufferObject(parent) {
    std::setlocale(LC_NUMERIC, "C");  // libmpv requires it
    mpv_ = core_->mpv = mpv_create();
    if (!mpv_) return;
    auto opt = [this](const char* k, const char* v) { mpv_set_option_string(mpv_, k, v); };
    opt("vo", "libmpv");
    opt("hwdec", "auto-safe");
    opt("profile", "high-quality");          // ewa_lanczossharp upscaling, good downscaling, dithering
    opt("correct-downscaling", "yes");
    opt("linear-downscaling", "yes");
    // Colour. On an HDR screen, clips hold the screen's light. mpv renders them unchanged (PQ, BT.2020) and the
    // renderer's own pass maps the compositor's SDR white to this window's white, in the colour space the
    // compositor gives SDR windows, so a clip looks like the game did. Brighter (real HDR) highlights clip.
    // On an SDR screen, HDR clips are tone-mapped as in any player.
    if (const DisplayColour dc = displayColour(); dc.sdrWhite > 0) {
        core_->hdrDesktop = true;
        core_->sdrWhite = dc.sdrWhite;
        core_->white = dc.sdrWhite;
        core_->toWindow = bt2020To(dc);
        opt("target-trc", "pq");
        opt("target-prim", "bt.2020");
        opt("target-peak", "10000");
        opt("tone-mapping", "clip");
        opt("hdr-compute-peak", "no");
        opt("gamut-mapping-mode", "clip");
        opt("dither-depth", "no");  // the colour pass dithers
    } else {
        opt("target-trc", "gamma2.2");
        opt("target-prim", "bt.709");
        opt("tone-mapping", "auto");
    }
    opt("keep-open", "yes");
    opt("idle", "yes");
    opt("hr-seek", "yes");
    opt("osc", "no");
    opt("input-default-bindings", "no");
    opt("input-vo-keyboard", "no");
    opt("terminal", "no");
    opt("audio-client-name", "Lightstop");
    if (const QByteArray log = qgetenv("LIGHTSTOP_MPV_LOG"); !log.isEmpty()) opt("log-file", log.constData());  // development
    // Development: LIGHTSTOP_MPV_OPTS="key=value,key=value" overrides the options above.
    for (const QString& kv : qEnvironmentVariable("LIGHTSTOP_MPV_OPTS").split(',', Qt::SkipEmptyParts))
        if (const qsizetype eq = kv.indexOf('='); eq > 0) opt(kv.left(eq).toUtf8().constData(), kv.mid(eq + 1).toUtf8().constData());
    if (mpv_initialize(mpv_) < 0) {
        mpv_terminate_destroy(mpv_);
        mpv_ = core_->mpv = nullptr;
        return;
    }
    mpv_observe_property(mpv_, 1, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 2, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 3, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 4, "container-fps", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 5, "video-params/gamma", MPV_FORMAT_STRING);
    mpv_set_wakeup_callback(mpv_, [](void* p) {
        QMetaObject::invokeMethod(static_cast<MpvItem*>(p), "onMpvEvents", Qt::QueuedConnection);
    }, this);
}

MpvCore::~MpvCore() {
    if (mpv) mpv_terminate_destroy(mpv);
}

MpvItem::~MpvItem() {
    if (!mpv_) return;
    mpv_set_wakeup_callback(mpv_, nullptr, nullptr);
    // Silence right away; mpv itself goes when the renderer is done with it.
    const char* stop[] = {"stop", nullptr};
    mpv_command(mpv_, stop);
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
    if (ready_) load();
    emit sourceChanged();
}

void MpvItem::load() {
    const QByteArray p = source_.toUtf8();
    if (source_.isEmpty()) command({"stop"});
    else command({"loadfile", p.constData()});
}

void MpvItem::renderReady() {
    if (ready_) return;
    ready_ = true;
    if (!source_.isEmpty()) load();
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
            if (e->reply_userdata == 5) {
                // PQ clips (screen recordings) put SDR white at the compositor's level; anything else (SDR, HLG)
                // reaches mpv's output with white at its 203 nits.
                const bool pq = prop->format == MPV_FORMAT_STRING && QByteArray(*static_cast<char**>(prop->data)) == "pq";
                core_->white = pq ? core_->sdrWhite : 203;
                update();
                continue;
            }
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
