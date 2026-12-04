// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "clips.hpp"

#include <QCache>
#include <QDir>
#include <QLocale>
#include <QMutex>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>

namespace {

QHash<QString, double>& durationCache() {
    static QHash<QString, double> c;
    return c;
}
QMutex gCacheMutex;

QString cacheKey(const QString& path, qint64 stamp) { return path + '|' + QString::number(stamp); }

QString formatBytes(qint64 b) { return QLocale().formattedDataSize(b, 1, QLocale::DataSizeTraditionalFormat); }

}  // namespace

double probeClipDuration(const QString& path) {
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.toUtf8().constData(), nullptr, nullptr) < 0) return -1;
    double d = -1;
    if (avformat_find_stream_info(fmt, nullptr) >= 0 && fmt->duration > 0) d = fmt->duration / double(AV_TIME_BASE);
    avformat_close_input(&fmt);
    return d;
}

// ---------------------------------------------------------------------------------------------------------------

ClipModel::ClipModel(QObject* parent) : QAbstractListModel(parent) {
    rescan_.setSingleShot(true);
    rescan_.setInterval(300);  // a save renames .partial -> final; let the burst of events settle
    connect(&rescan_, &QTimer::timeout, this, &ClipModel::refresh);
    connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, [this] { rescan_.start(); });
}

QHash<int, QByteArray> ClipModel::roleNames() const {
    return {{PathRole, "path"}, {NameRole, "name"}, {KindRole, "kind"}, {DateRole, "date"},
            {SizeRole, "size"}, {DurationRole, "duration"}, {ThumbRole, "thumb"}};
}

QVariant ClipModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount()) return {};
    const Clip& c = rows_[static_cast<size_t>(index.row())];
    switch (role) {
        case PathRole: return c.path;
        case NameRole: return c.name;
        case KindRole: return c.kind;
        case DateRole: {
            QDate today = QDate::currentDate();
            QString time = QLocale().toString(c.modified.time(), QLocale::ShortFormat);
            if (c.modified.date() == today) return tr("Today, %1").arg(time);
            if (c.modified.date() == today.addDays(-1)) return tr("Yesterday, %1").arg(time);
            return QLocale().toString(c.modified.date(), QLocale::ShortFormat) + ", " + time;
        }
        case SizeRole: return formatBytes(c.size);
        case DurationRole: {
            if (c.durationS < 0) return QString();
            int t = static_cast<int>(std::lround(c.durationS));
            return t >= 3600 ? QString::asprintf("%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60)
                             : QString::asprintf("%d:%02d", t / 60, t % 60);
        }
        case ThumbRole:
            return "image://thumb/" + QString::fromLatin1(QUrl::toPercentEncoding(c.path)) + "?" +
                   QString::number(c.modified.toMSecsSinceEpoch());
    }
    return {};
}

void ClipModel::setFolder(const QString& f) {
    if (f == folder_) return;
    if (!watcher_.directories().isEmpty()) watcher_.removePaths(watcher_.directories());
    folder_ = f;
    if (!f.isEmpty() && QDir(f).exists()) watcher_.addPath(f);
    emit folderChanged();
    refresh();
}

void ClipModel::setFilter(const QString& f) {
    if (f == filter_) return;
    filter_ = f;
    emit filterChanged();
    refresh();
}

void ClipModel::setLimit(int l) {
    if (l == limit_) return;
    limit_ = l;
    emit limitChanged();
    refresh();
}

QString ClipModel::totalSize() const { return formatBytes(totalBytes_); }

void ClipModel::refresh() {
    std::vector<Clip> next;
    qint64 total = 0;
    if (!folder_.isEmpty()) {
        if (watcher_.directories().isEmpty() && QDir(folder_).exists()) watcher_.addPath(folder_);
        QDir dir(folder_);
        const auto files = dir.entryInfoList({"*.mp4", "*.mkv", "*.MP4", "*.MKV"}, QDir::Files, QDir::Time);
        for (const QFileInfo& fi : files) {
            Clip c;
            c.path = fi.absoluteFilePath();
            c.name = fi.completeBaseName();
            c.kind = c.name.startsWith("Recording") ? "recording" : c.name.startsWith("Replay") ? "replay" : "other";
            if (filter_ != "all" && c.kind != filter_) continue;
            c.modified = fi.lastModified();
            c.size = fi.size();
            total += c.size;
            {
                QMutexLocker lk(&gCacheMutex);
                c.durationS = durationCache().value(cacheKey(c.path, c.modified.toMSecsSinceEpoch()), -1);
            }
            next.push_back(std::move(c));
        }
    }
    if (limit_ > 0 && static_cast<int>(next.size()) > limit_) next.resize(static_cast<size_t>(limit_));
    beginResetModel();
    rows_ = std::move(next);
    totalBytes_ = total;
    endResetModel();
    emit countChanged();
    for (const Clip& c : rows_)
        if (c.durationS < 0) probe(c.path, c.modified.toMSecsSinceEpoch());
}

void ClipModel::probe(const QString& path, qint64 stamp) {
    QPointer<ClipModel> self(this);
    QThreadPool::globalInstance()->start([self, path, stamp] {
        double d = probeClipDuration(path);
        {
            QMutexLocker lk(&gCacheMutex);
            durationCache().insert(cacheKey(path, stamp), d < 0 ? 0 : d);
        }
        QMetaObject::invokeMethod(self, [self, path, d] {
            if (!self) return;
            for (size_t i = 0; i < self->rows_.size(); ++i)
                if (self->rows_[i].path == path) {
                    self->rows_[i].durationS = d < 0 ? 0 : d;
                    QModelIndex ix = self->index(static_cast<int>(i));
                    emit self->dataChanged(ix, ix, {DurationRole});
                }
        });
    });
}

// ---------------------------------------------------------------------------------------------------------------
// Thumbnails
// ---------------------------------------------------------------------------------------------------------------

namespace {

// SMPTE ST 2084 (PQ) -> linear light in cd/m2.
double pqToNits(double e) {
    constexpr double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32,
                     c3 = 2392.0 / 4096 * 32;
    double p = std::pow(std::clamp(e, 0.0, 1.0), 1 / m2);
    return 10000 * std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1 / m1);
}

double srgbEncode(double l) {
    l = std::clamp(l, 0.0, 1.0);
    return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055;
}

QImage decodeThumb(const QString& path, QSize want) {
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.toUtf8().constData(), nullptr, nullptr) < 0) return {};
    QImage out;
    AVCodecContext* dec = nullptr;
    AVFrame* frame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    SwsContext* sws = nullptr;
    do {
        if (avformat_find_stream_info(fmt, nullptr) < 0) break;
        const AVCodec* codec = nullptr;
        int si = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (si < 0 || !codec) break;
        AVStream* st = fmt->streams[si];
        dec = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(dec, st->codecpar);
        dec->thread_count = 2;
        if (avcodec_open2(dec, codec, nullptr) < 0) break;
        // A frame about a third in: the first frame of a replay is often a menu or a loading screen.
        if (fmt->duration > 2 * AV_TIME_BASE) {
            int64_t ts = av_rescale_q(fmt->duration / 3, AV_TIME_BASE_Q, st->time_base);
            if (st->start_time != AV_NOPTS_VALUE) ts += st->start_time;
            av_seek_frame(fmt, si, ts, AVSEEK_FLAG_BACKWARD);
        }
        bool got = false;
        while (!got && av_read_frame(fmt, pkt) >= 0) {
            if (pkt->stream_index == si && avcodec_send_packet(dec, pkt) >= 0)
                got = avcodec_receive_frame(dec, frame) >= 0;
            av_packet_unref(pkt);
        }
        if (!got) {
            avcodec_send_packet(dec, nullptr);
            got = avcodec_receive_frame(dec, frame) >= 0;
        }
        if (!got) break;

        int w = want.width() > 0 ? want.width() : 480;
        int h = std::max(2, static_cast<int>(std::lround(double(w) * frame->height / frame->width)));
        const bool pq = frame->color_trc == AVCOL_TRC_SMPTE2084;
        const bool bt2020 = frame->colorspace == AVCOL_SPC_BT2020_NCL || frame->colorspace == AVCOL_SPC_BT2020_CL;
        const AVPixelFormat dstFmt = pq ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24;
        sws = sws_getContext(frame->width, frame->height, static_cast<AVPixelFormat>(frame->format), w, h, dstFmt,
                             SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws) break;
        const int* coef = sws_getCoefficients(bt2020 ? SWS_CS_BT2020 : SWS_CS_ITU709);
        sws_setColorspaceDetails(sws, coef, frame->color_range == AVCOL_RANGE_JPEG ? 1 : 0, coef, 1, 0, 1 << 16, 1 << 16);
        if (!pq) {
            out = QImage(w, h, QImage::Format_RGB888);
            uint8_t* dst[4] = {out.bits(), nullptr, nullptr, nullptr};
            int stride[4] = {static_cast<int>(out.bytesPerLine()), 0, 0, 0};
            sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, stride);
            break;
        }
        // HDR: PQ BT.2020 -> linear nits -> BT.709 primaries -> tone map (203 cd/m2 reference white = 1.0, highlights
        // roll off towards 1000 cd/m2) -> sRGB.
        std::vector<uint16_t> rgb(static_cast<size_t>(w) * h * 3);
        uint8_t* dst[4] = {reinterpret_cast<uint8_t*>(rgb.data()), nullptr, nullptr, nullptr};
        int stride[4] = {w * 6, 0, 0, 0};
        sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, stride);
        out = QImage(w, h, QImage::Format_RGB888);
        static const std::vector<float> lut = [] {  // thread-safe one-time init
            std::vector<float> l(65536);
            for (int i = 0; i < 65536; ++i) l[static_cast<size_t>(i)] = static_cast<float>(pqToNits(i / 65535.0) / 203.0);
            return l;
        }();
        constexpr double white = 1000.0 / 203.0;
        auto tone = [](double x) { return x * (1 + x / (white * white)) / (1 + x); };
        for (int y = 0; y < h; ++y) {
            const uint16_t* s = rgb.data() + static_cast<size_t>(y) * w * 3;
            uint8_t* d = out.scanLine(y);
            for (int x = 0; x < w; ++x, s += 3, d += 3) {
                double r = lut[s[0]], g = lut[s[1]], b = lut[s[2]];
                double r7 = 1.6605 * r - 0.5876 * g - 0.0728 * b;
                double g7 = -0.1246 * r + 1.1329 * g - 0.0083 * b;
                double b7 = -0.0182 * r - 0.1006 * g + 1.1187 * b;
                d[0] = static_cast<uint8_t>(std::lround(255 * srgbEncode(tone(std::max(r7, 0.0)))));
                d[1] = static_cast<uint8_t>(std::lround(255 * srgbEncode(tone(std::max(g7, 0.0)))));
                d[2] = static_cast<uint8_t>(std::lround(255 * srgbEncode(tone(std::max(b7, 0.0)))));
            }
        }
    } while (false);
    sws_freeContext(sws);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return out;
}

}  // namespace

QImage ThumbProvider::requestImage(const QString& id, QSize* size, const QSize& requestedSize) {
    static QCache<QString, QImage> cache(400 * 1024);  // KB: ~ 400 MB worth of costs at most, usually far less
    static QMutex m;
    QString key = id + "|" + QString::number(requestedSize.width());
    {
        QMutexLocker lk(&m);
        if (QImage* img = cache.object(key)) {
            if (size) *size = img->size();
            return *img;
        }
    }
    QString path = QUrl::fromPercentEncoding(id.section('?', 0, 0).toUtf8());
    QImage img = decodeThumb(path, requestedSize.width() > 0 ? requestedSize : QSize(480, 270));
    if (size) *size = img.size();
    if (!img.isNull()) {
        QMutexLocker lk(&m);
        cache.insert(key, new QImage(img), static_cast<int>(img.sizeInBytes() / 1024 + 1));
    }
    return img;
}
