// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "backend.hpp"

#include "../common/keys.hpp"
#include "../common/util.hpp"
#include "../daemon/config.hpp"

#include <QClipboard>
#include <QJSEngine>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLocalSocket>
#include <QMimeData>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>

#include <memory>

#ifndef LIGHTSTOP_VERSION
#define LIGHTSTOP_VERSION "0.1.0"
#endif
#ifndef LIGHTSTOP_BINDIR
#define LIGHTSTOP_BINDIR "/usr/bin"
#endif

namespace {

Backend* gInstance = nullptr;

constexpr const char* kAppId = "io.github.ultiminium.Lightstop";

QString lightstopBinary() {
    QString env = qEnvironmentVariable("LIGHTSTOP_BIN");
    if (!env.isEmpty()) return env;
    QString beside = QCoreApplication::applicationDirPath() + "/lightstop";  // running from a build folder
    if (QFileInfo(beside).isExecutable()) return beside;
    return QStringLiteral(LIGHTSTOP_BINDIR "/lightstop");
}

QVariantMap configToMap(const ls::Config& c) {
    QVariantMap m;
    m["clips_dir"] = QString::fromStdString(c.clipsDir);
    m["monitor"] = QString::fromStdString(c.monitor);
    m["capture"] = QString::fromStdString(c.capture);
    QVariantList apps;
    for (const auto& a : c.apps) apps.append(QVariantMap{{"id", QString::fromStdString(a.id)}, {"audio", a.audio}});
    m["apps"] = apps;
    m["preset"] = QString::fromStdString(c.preset);
    m["resolution"] = c.width && c.height ? QString("%1x%2").arg(c.width).arg(c.height) : QString("native");
    m["fps"] = c.fps > 0 ? QVariant(c.fps) : QVariant(QString("native"));
    m["codec"] = QString::fromStdString(c.codec);
    m["hdr"] = QString::fromStdString(c.hdr);
    m["bitrate_mbps"] = c.bitrateMbps;  // 0 = automatic
    m["instant_replay"] = c.instantReplay;
    m["replay_seconds"] = c.replaySeconds;
    m["replay_max_mb"] = c.replayMaxMb;
    m["container"] = QString::fromStdString(c.container);
    m["cursor"] = c.cursor;
    m["desktop_audio"] = c.desktopAudio;
    m["desktop_audio_device"] = QString::fromStdString(c.desktopAudioDevice);
    m["microphone"] = c.microphone;
    m["microphone_device"] = QString::fromStdString(c.microphoneDevice);
    m["audio_bitrate_kbps"] = c.audioBitrateKbps;
    m["notifications"] = c.notifications;
    m["tray"] = c.tray;
    m["hotkey_save_replay"] = QString::fromStdString(c.hotkeySave);
    m["hotkey_toggle_recording"] = QString::fromStdString(c.hotkeyRecord);
    m["hotkey_toggle_replay"] = QString::fromStdString(c.hotkeyReplay);
    return m;
}

void applyToConfig(ls::Config& c, const QString& key, const QVariant& v) {
    auto str = [&] { return v.toString().toStdString(); };
    if (key == "clips_dir") c.clipsDir = str();
    else if (key == "monitor") c.monitor = v.toString().isEmpty() ? "auto" : str();
    else if (key == "preset") c.preset = str();
    else if (key == "capture") c.capture = str();
    else if (key == "apps") {
        c.apps.clear();
        for (const QVariant& item : v.toList()) {
            QVariantMap a = item.toMap();
            if (!a.value("id").toString().isEmpty())
                c.apps.push_back({a.value("id").toString().toStdString(), a.value("audio").toBool()});
        }
    }
    else if (key == "resolution") {
        unsigned w = 0, h = 0;
        if (std::sscanf(str().c_str(), "%ux%u", &w, &h) == 2) c.width = w & ~1u, c.height = h & ~1u;
        else c.width = c.height = 0;
    } else if (key == "fps") c.fps = v.toString() == "native" ? 0 : v.toDouble();
    else if (key == "codec") c.codec = str();
    else if (key == "hdr") c.hdr = str();
    else if (key == "bitrate_mbps") c.bitrateMbps = v.toDouble();
    else if (key == "replay_seconds") c.replaySeconds = v.toInt();
    else if (key == "replay_max_mb") c.replayMaxMb = v.toInt();
    else if (key == "container") c.container = str();
    else if (key == "cursor") c.cursor = v.toBool();
    else if (key == "desktop_audio") c.desktopAudio = v.toBool();
    else if (key == "desktop_audio_device") c.desktopAudioDevice = str();
    else if (key == "microphone") c.microphone = v.toBool();
    else if (key == "microphone_device") c.microphoneDevice = str();
    else if (key == "audio_bitrate_kbps") c.audioBitrateKbps = v.toInt();
    else if (key == "notifications") c.notifications = v.toBool();
    else if (key == "tray") c.tray = v.toBool();
}

QString userAutostartFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/autostart/" + kAppId + ".desktop";
}

QString systemAutostartFile() {
    QString dirs = qEnvironmentVariable("XDG_CONFIG_DIRS", "/etc/xdg");
    for (const QString& d : dirs.split(':', Qt::SkipEmptyParts)) {
        QString f = d + "/autostart/" + kAppId + ".desktop";
        if (QFileInfo::exists(f)) return f;
    }
    return {};
}

}  // namespace

Backend::Backend(QObject* parent) : QObject(parent) {
    gInstance = this;
    loadSettings();
    pollTimer_.setInterval(1000);
    connect(&pollTimer_, &QTimer::timeout, this, &Backend::poll);
    pollTimer_.start();
    writeTimer_.setSingleShot(true);
    writeTimer_.setInterval(350);
    connect(&writeTimer_, &QTimer::timeout, this, &Backend::writeSettings);
    poll();
}

Backend* Backend::instance() { return gInstance; }

Backend* Backend::create(QQmlEngine*, QJSEngine* js) {
    js->setObjectOwnership(gInstance, QJSEngine::CppOwnership);
    return gInstance;
}

QString Backend::version() const { return QStringLiteral(LIGHTSTOP_VERSION); }

void Backend::setPollFast(bool fast) { pollTimer_.setInterval(fast ? 400 : 1000); }

// ---------------------------------------------------------------------------------------------------------------
// Daemon connection
// ---------------------------------------------------------------------------------------------------------------

void Backend::request(const QString& line, std::function<void(bool, const QString&)> done, int timeoutMs) {
    auto* s = new QLocalSocket(this);
    auto buf = std::make_shared<QByteArray>();
    auto finished = std::make_shared<bool>(false);
    auto finish = [s, buf, finished, done](bool connectedOk) {
        if (*finished) return;
        *finished = true;
        if (s->isOpen()) buf->append(s->readAll());
        s->deleteLater();
        if (!connectedOk) {
            if (done) done(false, QString());
            return;
        }
        int nl = buf->indexOf('\n');
        QString head = QString::fromUtf8(buf->left(nl));
        QString body = nl < 0 ? QString() : QString::fromUtf8(buf->mid(nl + 1)).trimmed();
        if (done) done(head == "ok", body);
    };
    auto gotData = std::make_shared<bool>(false);
    connect(s, &QLocalSocket::connected, s, [s, line, gotData] {
        *gotData = true;
        s->write((line + "\n").toUtf8());
    });
    connect(s, &QLocalSocket::readyRead, s, [s, buf] { buf->append(s->readAll()); });
    connect(s, &QLocalSocket::disconnected, s, [finish, gotData] { finish(*gotData); });
    connect(s, &QLocalSocket::errorOccurred, s, [finish, gotData](QLocalSocket::LocalSocketError e) {
        if (e == QLocalSocket::PeerClosedError) finish(*gotData);
        else finish(false);
    });
    QTimer::singleShot(timeoutMs, s, [finish] { finish(false); });
    s->connectToServer(QString::fromStdString(ls::controlSocketPath()));
}

void Backend::poll() {
    if (polling_) return;
    polling_ = true;
    request("status-json", [this](bool ok, const QString& body) {
        polling_ = false;
        QJsonParseError pe{};
        QJsonDocument doc = ok ? QJsonDocument::fromJson(body.toUtf8(), &pe) : QJsonDocument();
        if (!ok || !doc.isObject()) {
            if (++failures_ >= 2 && connected_) {
                connected_ = false;
                emit connectedChanged();
            }
            if (starting_ && QDateTime::currentMSecsSinceEpoch() - startedAt_ > 15000) {
                starting_ = false;
                startError_ = tr("Didn't start. Run Check setup to see why.");
                emit connectedChanged();
            }
            return;
        }
        failures_ = 0;
        QVariantMap st = doc.object().toVariantMap();
        QString last = st.value("lastClip").toString();
        if (!last.isEmpty() && last != lastClip_ && !lastClip_.isNull()) emit clipSaved(last);
        lastClip_ = last.isNull() ? QString("") : last;
        bool changedConn = !connected_ || starting_;
        connected_ = true;
        starting_ = false;
        startError_.clear();
        if (changedConn) {
            emit connectedChanged();
            refreshDevices();
        }
        // The daemon may have changed settings itself (hotkey set in System Settings, replay toggled by hotkey).
        if (st.value("instantReplay") != status_.value("instantReplay") || st.value("hotkeys") != status_.value("hotkeys"))
            loadSettings();
        status_ = st;
        emit statusChanged();
    }, 3000);
}

void Backend::startDaemon() {
    if (connected_ || starting_) return;
    if (!qEnvironmentVariable("LIGHTSTOP_SCREENSHOT").isEmpty()) return;  // test/screenshot runs never start one
    {
        QLocalSocket probe;  // already running (e.g. the first poll just hasn't answered yet)?
        probe.connectToServer(QString::fromStdString(ls::controlSocketPath()));
        if (probe.waitForConnected(300)) {
            probe.abort();
            poll();
            return;
        }
    }
    starting_ = true;
    startError_.clear();
    startedAt_ = QDateTime::currentMSecsSinceEpoch();
    emit connectedChanged();
    // Prefer the user service (restarts on failure, logs to the journal); a desktop without systemd runs it
    // directly.
    auto* p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus st) {
        p->deleteLater();
        bool viaSystemd = st == QProcess::NormalExit && code == 0 && lightstopBinary() == QStringLiteral(LIGHTSTOP_BINDIR "/lightstop");
        if (!viaSystemd) QProcess::startDetached(lightstopBinary(), {"daemon"});
        QTimer::singleShot(300, this, &Backend::poll);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        QProcess::startDetached(lightstopBinary(), {"daemon"});
    });
    p->start("systemctl", {"--user", "start", QString("app-%1.service").arg(kAppId)});
}

void Backend::quitLightstop() {
    request("quit", [](bool, const QString&) { QCoreApplication::quit(); }, 3000);
}

void Backend::runChecks() {
    auto* p = new QProcess(this);
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [this, p] {
        emit checksDone(QString::fromUtf8(p->readAll()));
        p->deleteLater();
    });
    p->start(lightstopBinary(), {"doctor"});
}

// ---------------------------------------------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------------------------------------------

void Backend::saveReplay() {
    request("save", [this](bool ok, const QString& body) {
        if (!ok) emit message(body.isEmpty() ? tr("Lightstop is not running") : body, true);
        poll();
    });
}

void Backend::toggleRecording() {
    request("record toggle", [this](bool ok, const QString& body) {
        if (!ok) emit message(body.isEmpty() ? tr("Lightstop is not running") : body, true);
        poll();
    });
}

void Backend::setInstantReplay(bool on) {
    settings_["instant_replay"] = on;
    emit settingsChanged();
    request(on ? "replay on" : "replay off", [this](bool ok, const QString& body) {
        if (!ok) emit message(body, true);
        poll();
    });
}

void Backend::bindHotkey(const QString& id, const QString& keys) {
    request("bind " + id + " " + (keys.isEmpty() ? QString("none") : keys), [this, id](bool ok, const QString& body) {
        if (!ok && body.isEmpty()) emit hotkeyResult(id, false, tr("Lightstop is not running"));
        else emit hotkeyResult(id, ok, ok ? QString() : body);
        loadSettings();
        poll();
    });
}

void Backend::setShortcutsBlocked(bool blocked) {
    // While a hotkey is being recorded, the desktop must not act on the keys (pressing the current "save" key would
    // save a replay instead of reaching the recorder). KDE's own shortcut editor does the same.
    QDBusMessage m = QDBusMessage::createMethodCall("org.kde.kglobalaccel", "/kglobalaccel", "org.kde.KGlobalAccel",
                                                    "blockGlobalShortcuts");
    m << blocked;
    QDBusConnection::sessionBus().call(m, QDBus::NoBlock);
}

void Backend::configureHotkeys() {
    request("hotkeys", [this](bool ok, const QString& body) {
        if (!ok) emit message(body, true);
    });
}

void Backend::refreshWindows() {
    request("windows-json", [this](bool ok, const QString& body) {
        if (!ok) return;
        QJsonDocument doc = QJsonDocument::fromJson(body.toUtf8());
        if (!doc.isObject()) return;
        QVariantMap m = doc.object().toVariantMap();
        if (m != windows_) {
            windows_ = m;
            emit windowsChanged();
        }
    });
}

QVariantMap Backend::appInfo(const QString& id) const {
    static QHash<QString, QVariantMap> cache;
    if (auto it = cache.constFind(id); it != cache.constEnd()) return *it;
    QVariantMap m{{"name", id}, {"icon", QString()}};
    QString file = QStandardPaths::locate(QStandardPaths::ApplicationsLocation, id + ".desktop");
    if (file.isEmpty()) {  // window classes are often the desktop file name in another case
        for (const QString& dir : QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation)) {
            const auto entries = QDir(dir).entryList({"*.desktop"}, QDir::Files);
            for (const QString& e : entries)
                if (e.chopped(8).compare(id, Qt::CaseInsensitive) == 0) file = dir + "/" + e;
            if (!file.isEmpty()) break;
        }
    }
    if (!file.isEmpty()) {
        QFile f(file);
        if (f.open(QIODevice::ReadOnly)) {
            bool inEntry = false;
            QString lang = QLocale().name().section('_', 0, 0), name, localName, icon;
            while (!f.atEnd()) {
                QString line = QString::fromUtf8(f.readLine()).trimmed();
                if (line.startsWith('[')) {
                    inEntry = line == "[Desktop Entry]";
                    continue;
                }
                if (!inEntry) continue;
                if (line.startsWith("Name=")) name = line.mid(5);
                else if (line.startsWith("Name[" + lang + "]=")) localName = line.mid(lang.size() + 7);
                else if (line.startsWith("Icon=")) icon = line.mid(5);
            }
            if (!localName.isEmpty()) name = localName;
            if (!name.isEmpty()) m["name"] = name;
            if (!icon.isEmpty()) m["icon"] = "image://appicon/" + QString::fromUtf8(QUrl::toPercentEncoding(icon));
        }
    }
    cache.insert(id, m);
    return m;
}

void Backend::refreshDevices() {
    request("devices-json", [this](bool ok, const QString& body) {
        if (!ok) return;
        QJsonDocument doc = QJsonDocument::fromJson(body.toUtf8());
        if (!doc.isObject()) return;
        devices_ = doc.object().toVariantMap();
        emit devicesChanged();
    });
}

// ---------------------------------------------------------------------------------------------------------------
// Settings: the config file is shared with the daemon (it writes the replay switch and hotkeys itself), so the
// app writes only what was changed here, on top of the file as it is now.
// ---------------------------------------------------------------------------------------------------------------

void Backend::loadSettings() {
    std::string w;
    ls::Config c = ls::Config::load(ls::Config::defaultPath(), w);
    QVariantMap m = configToMap(c);
    for (auto it = pending_.begin(); it != pending_.end(); ++it) m[it.key()] = it.value();
    if (m != settings_) {
        settings_ = m;
        emit settingsChanged();
    }
}

void Backend::setSetting(const QString& key, const QVariant& value) {
    if (settings_.value(key) == value) return;
    settings_[key] = value;
    pending_[key] = value;
    emit settingsChanged();
    writeTimer_.start();
}

void Backend::writeSettings() {
    if (pending_.isEmpty()) return;
    std::string w, err;
    std::string path = ls::Config::defaultPath();
    ls::Config c = ls::Config::load(path, w);
    for (auto it = pending_.begin(); it != pending_.end(); ++it) applyToConfig(c, it.key(), it.value());
    pending_.clear();
    if (!c.save(path, err)) {
        emit message(QString::fromStdString(err), true);
        return;
    }
    request("reload", [this](bool ok, const QString& body) {
        if (ok && body.contains("when the recording ends")) emit message(body.section('\n', 0, 0), false);
        poll();
    });
}

// ---------------------------------------------------------------------------------------------------------------
// Start with the desktop: the package installs a system autostart entry; turning it off writes the standard
// per-user override (Hidden=true), which every desktop's Autostart settings understand too.
// ---------------------------------------------------------------------------------------------------------------

bool Backend::autostart() const {
    QFile f(userAutostartFile());
    if (f.open(QIODevice::ReadOnly)) {
        QString text = QString::fromUtf8(f.readAll());
        return !text.contains(QRegularExpression("^Hidden\\s*=\\s*true", QRegularExpression::MultilineOption)) &&
               !text.contains(QRegularExpression("^X-GNOME-Autostart-enabled\\s*=\\s*false", QRegularExpression::MultilineOption));
    }
    return !systemAutostartFile().isEmpty();
}

void Backend::setAutostart(bool on) {
    QString user = userAutostartFile();
    if (on && !systemAutostartFile().isEmpty()) {
        QFile::remove(user);
    } else {
        QDir().mkpath(QFileInfo(user).path());
        QFile f(user);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write("[Desktop Entry]\nType=Application\nName=Lightstop\nExec=lightstop-app --background\n"
                    "Icon=io.github.ultiminium.Lightstop\nTerminal=false\n");
            f.write(on ? "X-GNOME-Autostart-enabled=true\n" : "Hidden=true\nX-GNOME-Autostart-enabled=false\n");
        }
    }
    emit autostartChanged();
}

// ---------------------------------------------------------------------------------------------------------------
// Clips
// ---------------------------------------------------------------------------------------------------------------

void Backend::openPath(const QString& path) { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); }

void Backend::showInFolder(const QString& path) {
    // The file manager selects the file (Dolphin, Nautilus, Nemo... implement org.freedesktop.FileManager1).
    QDBusMessage m = QDBusMessage::createMethodCall("org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                                    "org.freedesktop.FileManager1", "ShowItems");
    m << QStringList{QUrl::fromLocalFile(path).toString()} << QString();
    QDBusMessage r = QDBusConnection::sessionBus().call(m, QDBus::Block, 3000);
    if (r.type() == QDBusMessage::ErrorMessage) openPath(QFileInfo(path).path());
}

void Backend::copyClip(const QString& path) {
    // As a file: paste into Discord, a chat, or a folder.
    auto* data = new QMimeData;
    QUrl url = QUrl::fromLocalFile(path);
    data->setUrls({url});
    data->setData("x-special/gnome-copied-files", ("copy\n" + url.toString()).toUtf8());
    data->setText(path);
    QGuiApplication::clipboard()->setMimeData(data);
    emit message(tr("Copied %1").arg(QFileInfo(path).fileName()), false);
}

bool Backend::trashClip(const QString& path) {
    QString name = QFileInfo(path).fileName();
    if (!QFile::moveToTrash(path)) {
        emit message(tr("Could not move %1 to the trash").arg(name), true);
        return false;
    }
    emit message(tr("Moved %1 to the trash").arg(name), false);
    return true;
}

QString Backend::renameClip(const QString& path, const QString& newBaseName) {
    QFileInfo fi(path);
    QString clean = newBaseName.trimmed();
    clean.replace('/', '-');
    if (clean.isEmpty() || clean.startsWith('.')) return {};
    QString target = fi.path() + "/" + clean + "." + fi.suffix();
    if (target == path) return path;
    if (QFileInfo::exists(target)) {
        emit message(tr("A clip named \"%1\" already exists").arg(clean), true);
        return {};
    }
    if (!QFile::rename(path, target)) {
        emit message(tr("Could not rename %1").arg(fi.fileName()), true);
        return {};
    }
    return target;
}

QString Backend::keyText(int key, int modifiers, int) const {
    switch (key) {
        case Qt::Key_Shift: case Qt::Key_Control: case Qt::Key_Alt: case Qt::Key_Meta: case Qt::Key_AltGr:
        case Qt::Key_Super_L: case Qt::Key_Super_R: case Qt::Key_unknown: return {};
        default: break;
    }
    // Shift changes the symbol of punctuation keys ("Shift+1" arrives as "!"): store the unshifted key, which is
    // what the desktop grabs.
    int mods = modifiers & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    if (key == Qt::Key_Backtab) key = Qt::Key_Tab;
    QString text = QKeySequence(QKeyCombination::fromCombined(mods | key)).toString(QKeySequence::PortableText);
    bool ok = true;
    std::string norm = ls::normalizeKeyText(text.toStdString(), ok);
    return ok ? QString::fromStdString(norm) : QString();
}
