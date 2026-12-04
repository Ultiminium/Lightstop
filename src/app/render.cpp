// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "render.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <cmath>

namespace {

QString num(double v) { return QString::number(v, 'g', 10); }

QString interpFilter(const QString& method, double fps) {
    if (method == "duplicate") return "fps=" + num(fps);
    if (method == "blend") return "framerate=fps=" + num(fps);
    // Motion-compensated: estimates how things move and draws the frames in between.
    return "minterpolate=fps=" + num(fps) + ":mi_mode=mci:mc_mode=aobmc:me_mode=bidir:vsbmc=1";
}

QString unusedPath(const QString& wanted) {
    QFileInfo fi(wanted);
    QString path = wanted;
    for (int i = 2; QFileInfo::exists(path) && i < 1000; ++i)
        path = fi.path() + "/" + fi.completeBaseName() + " (" + QString::number(i) + ")." + fi.suffix();
    return path;
}

}  // namespace

bool isHdrTransfer(const QString& t) { return t == "smpte2084" || t == "arib-std-b67"; }

QString renderFilter(const RenderOptions& o) {
    QStringList f;
    const double S = o.srcFps > 0 ? o.srcFps : 60;
    const double O = o.outFps > 0 ? o.outFps : S;
    if (o.blur > 0) {
        // Motion blur = several moments blended into each frame. With enough real frames (source at least twice
        // the output rate) they are used as they are; otherwise the in-between frames are made first.
        double rate;
        int n;
        if (o.blurSamples <= 0 && S >= O * 2 - 0.01) {
            rate = S;
            n = std::max(1, static_cast<int>(std::lround(o.blur * S / O)));
        } else {
            const int m = o.blurSamples > 0 ? o.blurSamples : 8;
            rate = O * m;
            n = std::max(1, static_cast<int>(std::lround(o.blur * m)));
            if (std::fabs(rate - S) > 0.01) f << interpFilter(o.interp, rate);
        }
        if (n > 1) f << "tmix=frames=" + QString::number(n);
        if (std::fabs(rate - O) > 0.01) f << "fps=" + num(O);
    } else if (O > S + 0.01) {
        f << interpFilter(o.interp, O);
    } else if (O < S - 0.01) {
        f << "fps=" + num(O);
    }
    const bool hdr = isHdrTransfer(o.transfer);
    const bool resize = o.outW > 0 && o.outH > 0 && (o.outW != o.srcW || o.outH != o.srcH);
    const QString W = QString::number(o.outW & ~1), H = QString::number(o.outH & ~1);
    const QString swFmt = hdr ? "yuv420p10le" : "yuv420p", hwFmt = hdr ? "p010" : "nv12";
    // Tag the frames themselves: GPU encoders take colour information from the frames, not from output options.
    const QString tags = hdr ? "setparams=color_primaries=bt2020:color_trc=" + o.transfer + ":colorspace=bt2020nc"
                             : "setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709";
    if (resize && o.scaler == "gpu" && o.gpu) {
        // GPU scaling straight into the GPU encoder: the video engine's high-quality scaler.
        f << tags << "format=" + hwFmt << "hwupload"
          << "scale_vaapi=w=" + W + ":h=" + H + ":mode=hq:force_original_aspect_ratio=decrease:force_divisible_by=2";
        return f.join(',');
    }
    if (resize && o.scaler == "gpu") {
        f << "hwupload" << "libplacebo=w=" + W + ":h=" + H + ":force_original_aspect_ratio=decrease:normalize_sar=1"
             ":upscaler=ewa_lanczossharp:downscaler=ewa_lanczos:format=" + swFmt
          << "hwdownload" << "format=" + swFmt;
    } else if (resize) {
        const QString flags = o.scaler == "nearest" ? "neighbor" : o.scaler == "bicubic" ? "bicubic"
                            : o.scaler == "bilinear" ? "bilinear" : o.scaler == "spline" ? "spline" : "lanczos";
        f << "scale=" + W + ":" + H + ":flags=" + flags + "+accurate_rnd+full_chroma_int:force_original_aspect_ratio=decrease"
          << "pad=" + W + ":" + H + ":(ow-iw)/2:(oh-ih)/2";
    }
    if (o.gpu) f << tags << "format=" + hwFmt << "hwupload";
    else f << tags << "format=" + swFmt;
    return f.join(',');
}

QStringList trimCopyArgs(const QString& input, double start, double end, const QString& output) {
    QStringList a{"-hide_banner", "-nostdin", "-nostats", "-progress", "pipe:1", "-loglevel", "error", "-y"};
    if (start > 0) a << "-ss" << num(start);
    if (end > start) a << "-to" << num(end);
    a << "-i" << input << "-map" << "0" << "-c" << "copy" << "-avoid_negative_ts" << "make_zero";
    const QString ext = QFileInfo(output).suffix().toLower();
    if (ext == "mp4" || ext == "mov" || ext == "m4v") a << "-movflags" << "+faststart";
    a << output;
    return a;
}

QStringList renderArgs(const RenderOptions& o) {
    const bool hdr = isHdrTransfer(o.transfer);
    QString codec = o.codec;
    if (hdr && codec == "h264") codec = "hevc";  // 10-bit H.264 barely plays anywhere
    QStringList a{"-hide_banner", "-nostdin", "-nostats", "-progress", "pipe:1", "-loglevel", "error"};
    if (o.gpu) a << "-vaapi_device" << o.renderNode;
    else if (o.scaler == "gpu" && o.outW > 0) a << "-init_hw_device" << "vulkan=vk" << "-filter_hw_device" << "vk";
    if (o.start > 0) a << "-ss" << num(o.start);
    a << "-i" << o.input;
    if (o.end > o.start) a << "-t" << num(o.end - o.start);
    a << "-map" << "0:v:0" << "-map" << "0:a?" << "-c:a" << "copy";
    a << "-vf" << renderFilter(o);
    const QString q = QString::number(o.quality);
    if (o.gpu) {
        a << "-c:v" << (codec + "_vaapi") << "-rc_mode" << "CQP" << "-global_quality" << q;
        if (codec == "h264") a << "-profile:v" << "high";
    } else if (codec == "h264") {
        a << "-c:v" << "libx264" << "-preset" << "slow" << "-crf" << q;
    } else if (codec == "hevc") {
        a << "-c:v" << "libx265" << "-preset" << "medium" << "-crf" << q;
        if (hdr) a << "-x265-params" << "hdr10=1:repeat-headers=1:colorprim=bt2020:transfer=" + o.transfer + ":colormatrix=bt2020nc";
    } else {
        a << "-c:v" << "libsvtav1" << "-preset" << "6" << "-crf" << q;
    }
    if (codec == "hevc") a << "-tag:v" << "hvc1";
    if (hdr) a << "-color_primaries" << "bt2020" << "-color_trc" << o.transfer << "-colorspace" << "bt2020nc";
    else a << "-color_primaries" << "bt709" << "-color_trc" << "bt709" << "-colorspace" << "bt709";
    a << "-movflags" << "+faststart" << "-n" << o.output;
    return a;
}

// ---------------------------------------------------------------------------------------------------------------

Renderer::Renderer(QObject* parent) : QObject(parent) {
    // What this machine can do beyond plain FFmpeg.
    caps_["gpuScaling"] = false;
    QProcess p;
    p.start("ffmpeg", {"-hide_banner", "-filters"});
    if (p.waitForFinished(3000)) caps_["gpuScaling"] = QString::fromUtf8(p.readAllStandardOutput()).contains(" libplacebo ");
    caps_["ffmpeg"] = p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

Renderer::~Renderer() {
    if (running()) {
        proc_->kill();
        proc_->waitForFinished(2000);
        QFile::remove(partial_);
    }
}

void Renderer::setClip(const QString& c) {
    if (c == clip_) return;
    clip_ = c;
    emit clipChanged();
}

QVariantMap Renderer::probe(const QString& path) const {
    QVariantMap m;
    if (path.isEmpty() || !QFileInfo::exists(path)) return m;
    QProcess p;
    p.start("ffprobe", {"-v", "error", "-select_streams", "v:0", "-show_entries",
                        "stream=width,height,r_frame_rate,avg_frame_rate,color_transfer:format=duration", "-of", "json", path});
    if (!p.waitForFinished(5000) || p.exitCode() != 0) return m;
    QJsonObject root = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
    QJsonArray streams = root["streams"].toArray();
    if (streams.isEmpty()) return m;
    QJsonObject s = streams[0].toObject();
    auto rate = [](const QString& r) {
        auto parts = r.split('/');
        double n = parts.value(0).toDouble(), d = parts.size() > 1 ? parts[1].toDouble() : 1;
        return d > 0 ? n / d : 0.0;
    };
    double fps = rate(s["r_frame_rate"].toString());
    double avg = rate(s["avg_frame_rate"].toString());
    if (fps <= 0 || fps > 1000) fps = avg;
    m["width"] = s["width"].toInt();
    m["height"] = s["height"].toInt();
    m["fps"] = std::round(fps * 1000) / 1000;
    m["duration"] = root["format"].toObject()["duration"].toString().toDouble();
    m["transfer"] = s["color_transfer"].toString();
    m["hdr"] = isHdrTransfer(s["color_transfer"].toString());
    return m;
}

QVariantList Renderer::qualitySteps(const QString& codec, bool gpu) const {
    // Matching steps across encoders: CRF scales differ (x265 ~ x264 + 2, SVT-AV1 its own 0-63 range).
    int hi, mid, lo;
    if (gpu) hi = 18, mid = 23, lo = 28;
    else if (codec == "h264") hi = 16, mid = 20, lo = 25;
    else if (codec == "hevc") hi = 18, mid = 22, lo = 27;
    else hi = 24, mid = 30, lo = 38;
    return {QVariantMap{{"text", tr("High")}, {"value", hi}}, QVariantMap{{"text", tr("Medium")}, {"value", mid}},
            QVariantMap{{"text", tr("Small")}, {"value", lo}}};
}

void Renderer::start(const QVariantMap& v) {
    if (running()) return;
    RenderOptions o;
    o.input = v.value("input").toString();
    if (o.input.isEmpty() || !QFileInfo::exists(o.input)) {
        error_ = tr("That clip doesn't exist anymore.");
        emit stateChanged();
        return;
    }
    o.start = v.value("start").toDouble();
    o.end = v.value("end").toDouble();
    o.srcFps = v.value("srcFps").toDouble();
    o.outFps = v.value("outFps").toDouble();
    o.srcW = v.value("srcW").toInt();
    o.srcH = v.value("srcH").toInt();
    o.outW = v.value("outW").toInt();
    o.outH = v.value("outH").toInt();
    o.interp = v.value("interp", "motion").toString();
    o.blur = v.value("blur").toDouble();
    o.blurSamples = v.value("blurSamples").toInt();
    o.scaler = v.value("scaler", "lanczos").toString();
    o.codec = v.value("codec", "hevc").toString();
    o.gpu = v.value("gpu", true).toBool();
    o.quality = v.value("quality", 20).toInt();
    o.transfer = v.value("transfer").toString();
    for (const QString& n : QDir("/dev/dri").entryList({"renderD*"}, QDir::System, QDir::Name)) {
        o.renderNode = "/dev/dri/" + n;
        break;
    }
    const bool copy = v.value("copy").toBool();
    copying_ = copy;
    QFileInfo in(o.input);
    const QString ext = copy && !in.suffix().isEmpty() ? in.suffix() : QString("mp4");
    output_ = unusedPath(in.path() + "/" + in.completeBaseName() + (copy ? " (trimmed)." : " (rendered).") + ext);
    partial_ = in.path() + "/." + QFileInfo(output_).completeBaseName() + ".partial." + ext;
    QFile::remove(partial_);
    o.output = partial_;

    double total = (o.end > o.start ? o.end : v.value("duration").toDouble()) - o.start;
    durationS_ = std::max(0.1, total);
    progress_ = 0;
    secondsLeft_ = 0;
    error_.clear();
    errLog_.clear();
    cancelled_ = false;
    startedMs_ = QDateTime::currentMSecsSinceEpoch();

    proc_ = new QProcess(this);
    connect(proc_, &QProcess::readyReadStandardOutput, this, &Renderer::onOutput);
    connect(proc_, &QProcess::readyReadStandardError, this, [this] { errLog_ += QString::fromUtf8(proc_->readAllStandardError()); });
    connect(proc_, &QProcess::finished, this, [this, copy](int code, QProcess::ExitStatus st) {
        bool ok = !cancelled_ && st == QProcess::NormalExit && code == 0 && QFile::rename(partial_, output_);
        if (!ok) {
            QFile::remove(partial_);
            if (!cancelled_) {
                QString last = errLog_.trimmed().section('\n', -1);
                error_ = last.isEmpty() ? (copy ? tr("Couldn't save the trim.") : tr("Rendering failed."))
                                       : (copy ? tr("Couldn't save the trim: %1") : tr("Rendering failed: %1")).arg(last);
            }
            output_.clear();
        } else {
            progress_ = 1;
            emit progressChanged();
        }
        proc_->deleteLater();
        proc_ = nullptr;
        emit stateChanged();
        emit finished(ok ? output_ : QString(), ok);
    });
    proc_->start("ffmpeg", copy ? trimCopyArgs(o.input, o.start, o.end, o.output) : renderArgs(o));
    emit stateChanged();
    emit progressChanged();
}

void Renderer::onOutput() {
    while (proc_ && proc_->canReadLine()) {
        QString line = QString::fromUtf8(proc_->readLine()).trimmed();
        if (!line.startsWith("out_time_us=")) continue;
        double t = line.mid(12).toDouble() / 1e6;
        if (t < 0) continue;
        progress_ = std::clamp(t / durationS_, 0.0, 0.999);
        double elapsed = (QDateTime::currentMSecsSinceEpoch() - startedMs_) / 1000.0;
        secondsLeft_ = progress_ > 0.01 ? elapsed / progress_ * (1 - progress_) : 0;
        emit progressChanged();
    }
}

void Renderer::cancel() {
    if (!running()) return;
    cancelled_ = true;
    proc_->terminate();
}
