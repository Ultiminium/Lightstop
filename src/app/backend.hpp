// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop app — the bridge between the QML interface and the Lightstop daemon.
//
// The daemon does the capturing; the app shows what it does and changes its settings. They talk over the daemon's
// control socket (status as JSON, commands as lines). Settings are written to the shared config file, then the
// daemon is told to reload. Closing the app never stops the instant replay.
#pragma once

#include <QObject>
#include <QUrl>
#include <QSet>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <functional>

class QQmlEngine;
class QJSEngine;

class Backend : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)
    Q_PROPERTY(bool starting READ starting NOTIFY connectedChanged)
    Q_PROPERTY(QVariantMap status READ status NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap settings READ settings NOTIFY settingsChanged)
    Q_PROPERTY(QVariantMap devices READ devices NOTIFY devicesChanged)
    Q_PROPERTY(QVariantMap windows READ windows NOTIFY windowsChanged)
    Q_PROPERTY(bool autostart READ autostart WRITE setAutostart NOTIFY autostartChanged)
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(QString startError READ startError NOTIFY connectedChanged)

public:
    explicit Backend(QObject* parent);  // no default: QML must use create() and share the app's instance
    static Backend* instance();
    static Backend* create(QQmlEngine*, QJSEngine*);

    bool connected() const { return connected_; }
    bool starting() const { return starting_; }
    QVariantMap status() const { return status_; }
    QVariantMap settings() const { return settings_; }
    QVariantMap devices() const { return devices_; }
    QVariantMap windows() const { return windows_; }
    bool autostart() const;
    void setAutostart(bool on);
    QString version() const;
    QString startError() const { return startError_; }

    void setPollFast(bool fast);

    Q_INVOKABLE void saveReplay();
    Q_INVOKABLE void toggleRecording();
    Q_INVOKABLE void setInstantReplay(bool on);
    Q_INVOKABLE void setSetting(const QString& key, const QVariant& value);
    Q_INVOKABLE void bindHotkey(const QString& id, const QString& keys);
    Q_INVOKABLE void configureHotkeys();
    Q_INVOKABLE void setShortcutsBlocked(bool blocked);
    Q_INVOKABLE void refreshDevices();
    Q_INVOKABLE void refreshWindows();
    // An app's display name and icon (image://appicon/...) from its desktop file; the id itself when there is none.
    Q_INVOKABLE QVariantMap appInfo(const QString& id) const;
    Q_INVOKABLE void startDaemon();
    Q_INVOKABLE void quitLightstop();
    Q_INVOKABLE void runChecks();

    Q_INVOKABLE void openPath(const QString& path);
    // A file to show in Lightstop's own player (from the command line, "Open with", or a second launch).
    void requestOpen(const QString& path) { emit openFileRequested(path); }
    Q_INVOKABLE QString localPath(const QUrl& url) const { return url.isLocalFile() ? url.toLocalFile() : url.toString(); }
    Q_INVOKABLE void showInFolder(const QString& path);
    Q_INVOKABLE void copyClip(const QString& path);
    Q_INVOKABLE bool trashClip(const QString& path);
    Q_INVOKABLE QString renameClip(const QString& path, const QString& newBaseName);
    // Qt key event -> Lightstop key text ("Alt+F10"); "" for lone modifiers and keys Lightstop can't bind.
    Q_INVOKABLE QString keyText(int key, int modifiers, int nativeScanCode) const;

signals:
    void connectedChanged();
    void statusChanged();
    void settingsChanged();
    void devicesChanged();
    void windowsChanged();
    void autostartChanged();
    void hotkeyResult(const QString& id, bool ok, const QString& message);
    void message(const QString& text, bool error);
    void checksDone(const QString& output);
    void clipSaved(const QString& path);
    void openFileRequested(const QString& path);

private:
    void request(const QString& line, std::function<void(bool ok, const QString& body)> done, int timeoutMs = 8000);
    void poll();
    void loadSettings();
    void writeSettings();

    bool connected_ = false;
    bool starting_ = false;
    bool polling_ = false;
    int failures_ = 0;
    QString startError_;
    QVariantMap status_, settings_, devices_, windows_;
    QVariantMap pending_;  // settings changed in the app, not written yet
    QTimer pollTimer_, writeTimer_;
    QString lastClip_;
    qint64 startedAt_ = 0;
};
