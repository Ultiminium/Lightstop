// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — the player's video surface: libmpv rendering into the Qt Quick scene (OpenGL). mpv does the
// decoding (hardware), HDR to SDR tone mapping and high-quality scaling.
#pragma once

#include <QQuickFramebufferObject>
#include <QString>

#include <array>
#include <atomic>
#include <memory>

struct mpv_handle;
struct mpv_render_context;

// Owns the mpv handle. Shared by the item and its renderer so mpv is destroyed only after the render context
// is freed, whichever goes first (the other order deadlocks in mpv_terminate_destroy).
// On an HDR desktop it also holds the screen's SDR mapping, for the renderer's final colour pass.
struct MpvCore {
    mpv_handle* mpv = nullptr;
    bool hdrDesktop = false;              // mpv renders PQ BT.2020; the renderer maps it to this window
    std::array<float, 9> toWindow{};      // linear BT.2020 -> the window's (SDR) primaries, row-major
    std::atomic<float> white{203};        // nits that become the window's white, for the current file
    int sdrWhite = 203;                   // the compositor's SDR brightness
    ~MpvCore();
};

class MpvItem : public QQuickFramebufferObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(double position READ position NOTIFY positionChanged)  // seconds
    Q_PROPERTY(double duration READ duration NOTIFY durationChanged)
    Q_PROPERTY(double fps READ fps NOTIFY durationChanged)
    Q_PROPERTY(bool paused READ paused WRITE setPaused NOTIFY pausedChanged)
    Q_PROPERTY(double speed READ speed WRITE setSpeed NOTIFY speedChanged)
    Q_PROPERTY(double volume READ volume WRITE setVolume NOTIFY volumeChanged)  // 0..1
    Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY mutedChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit MpvItem(QQuickItem* parent = nullptr);
    ~MpvItem() override;
    Renderer* createRenderer() const override;

    QString source() const { return source_; }
    void setSource(const QString& path);
    double position() const { return position_; }
    double duration() const { return duration_; }
    double fps() const { return fps_; }
    bool paused() const { return paused_; }
    void setPaused(bool p);
    double speed() const { return speed_; }
    void setSpeed(double s);
    double volume() const { return volume_; }
    void setVolume(double v);
    bool muted() const { return muted_; }
    void setMuted(bool m);
    QString error() const { return error_; }

    Q_INVOKABLE void seek(double seconds);  // exact
    Q_INVOKABLE void frameStep(int frames);  // +1 / -1, pauses
    Q_INVOKABLE void stop();

    mpv_handle* handle() const { return mpv_; }
    std::shared_ptr<MpvCore> core() const { return core_; }
    void renderReady();  // the renderer exists: files can be loaded

signals:
    void sourceChanged();
    void positionChanged();
    void durationChanged();
    void pausedChanged();
    void speedChanged();
    void volumeChanged();
    void mutedChanged();
    void errorChanged();

private:
    Q_INVOKABLE void onMpvEvents();
    void command(std::initializer_list<const char*> args);
    void load();
    bool ready_ = false;
    std::shared_ptr<MpvCore> core_ = std::make_shared<MpvCore>();
    mpv_handle* mpv_ = nullptr;
    QString source_, error_;
    double position_ = 0, duration_ = 0, fps_ = 0, speed_ = 1, volume_ = 1;
    bool paused_ = true, muted_ = false;
};
