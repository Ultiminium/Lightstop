// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — after-the-fact rendering of a clip: trim, frame rate (interpolation), motion blur, rescaling, re-encode.
// Runs FFmpeg as a child process and follows its progress.
#pragma once

#include <QObject>
#include <QProcess>
#include <QQmlEngine>
#include <QStringList>
#include <QVariantMap>

struct RenderOptions {
    QString input, output;
    double start = 0, end = 0;       // seconds; end 0 = to the end
    double srcFps = 0, outFps = 0;   // outFps 0 = same as the source
    int srcW = 0, srcH = 0, outW = 0, outH = 0;  // out 0 = same as the source
    QString interp = "motion";       // motion | blend | duplicate: how frames are made when more are needed
    double blur = 0;                 // motion blur: fraction of each frame's time the "shutter" is open, 0..1
    int blurSamples = 0;             // frames blended per output frame when they must be made first; 0 = auto
    QString scaler = "lanczos";      // lanczos | bicubic | bilinear | spline | nearest | gpu
    QString codec = "hevc";          // h264 | hevc | av1
    bool gpu = true;                 // VAAPI encode (fast) vs. x264/x265/SVT-AV1 (smaller at the same quality)
    int quality = 20;                // CRF (CPU) or QP (GPU)
    QString transfer;                // source colour transfer: "" / bt709 (SDR), smpte2084 (PQ), arib-std-b67 (HLG)
    QString renderNode = "/dev/dri/renderD128";
};

// The filter chain and the full FFmpeg argument list (pure; exposed for tests).
QString renderFilter(const RenderOptions& o);
QStringList renderArgs(const RenderOptions& o);
// A lossless cut (stream copy) from start to end (end 0 = to the end). Starts at the keyframe at or before start.
QStringList trimCopyArgs(const QString& input, double start, double end, const QString& output);
bool isHdrTransfer(const QString& t);

class Renderer : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool running READ running NOTIFY stateChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(double secondsLeft READ secondsLeft NOTIFY progressChanged)
    Q_PROPERTY(QString output READ output NOTIFY stateChanged)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged)
    Q_PROPERTY(QString clip READ clip WRITE setClip NOTIFY clipChanged)
    Q_PROPERTY(QVariantMap caps READ caps CONSTANT)
    Q_PROPERTY(bool copying READ copying NOTIFY stateChanged)  // the current/last job is a lossless trim

public:
    explicit Renderer(QObject* parent = nullptr);
    ~Renderer() override;

    bool running() const { return proc_ && proc_->state() != QProcess::NotRunning; }
    double progress() const { return progress_; }
    double secondsLeft() const { return secondsLeft_; }
    QString output() const { return output_; }
    QString error() const { return error_; }
    QString clip() const { return clip_; }
    void setClip(const QString& c);
    QVariantMap caps() const { return caps_; }
    bool copying() const { return copying_; }

    // width, height, fps, duration, hdr, transfer of a video file (empty map if it cannot be read).
    Q_INVOKABLE QVariantMap probe(const QString& path) const;
    // Quality steps for a codec/encoder: [{text, value}].
    Q_INVOKABLE QVariantList qualitySteps(const QString& codec, bool gpu) const;
    // options.copy = true: lossless trim of input from start to end, saved as "<name> (trimmed).<ext>".
    Q_INVOKABLE void start(const QVariantMap& options);
    Q_INVOKABLE void cancel();

signals:
    void stateChanged();
    void progressChanged();
    void clipChanged();
    void finished(const QString& path, bool ok);

private:
    void onOutput();
    QProcess* proc_ = nullptr;
    double progress_ = 0, secondsLeft_ = 0, durationS_ = 0;
    qint64 startedMs_ = 0;
    QString output_, error_, clip_, partial_, errLog_;
    QVariantMap caps_;
    bool cancelled_ = false;
    bool copying_ = false;
};
