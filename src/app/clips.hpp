// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop app — the clips in the clips folder, newest first, with their length and a thumbnail.
#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QQuickImageProvider>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

class ClipModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY folderChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)  // all | replay | recording
    Q_PROPERTY(int limit READ limit WRITE setLimit NOTIFY limitChanged)          // 0 = no limit
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(QString totalSize READ totalSize NOTIFY countChanged)

public:
    enum Role { PathRole = Qt::UserRole + 1, NameRole, KindRole, DateRole, SizeRole, DurationRole, ThumbRole };
    explicit ClipModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& = {}) const override { return static_cast<int>(rows_.size()); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString folder() const { return folder_; }
    void setFolder(const QString& f);
    QString filter() const { return filter_; }
    void setFilter(const QString& f);
    int limit() const { return limit_; }
    void setLimit(int l);
    int count() const { return rowCount(); }
    QString totalSize() const;

    Q_INVOKABLE void refresh();
    Q_INVOKABLE QString pathAt(int row) const { return row >= 0 && row < static_cast<int>(rows_.size()) ? rows_[row].path : QString(); }
    Q_INVOKABLE QString nameAt(int row) const { return row >= 0 && row < static_cast<int>(rows_.size()) ? rows_[row].name : QString(); }

signals:
    void folderChanged();
    void filterChanged();
    void limitChanged();
    void countChanged();

private:
    struct Clip {
        QString path, name, kind;
        QDateTime modified;
        qint64 size = 0;
        double durationS = -1;  // -1 = not probed yet
    };
    void probe(const QString& path, qint64 stamp);

    QString folder_, filter_ = "all";
    int limit_ = 0;
    std::vector<Clip> rows_;
    qint64 totalBytes_ = 0;
    QFileSystemWatcher watcher_;
    QTimer rescan_;
};

// image://thumb/<file path>  — decodes a frame from the clip (HDR clips are tone mapped for an SDR screen).
class ThumbProvider : public QQuickImageProvider {
public:
    ThumbProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;
};

// Length of a clip in seconds (-1 if unreadable). Also used by the thumbnailer.
double probeClipDuration(const QString& path);
