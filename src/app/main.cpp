// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop app: the window (home, clips, settings) and the tray icon. The capturing happens in the Lightstop
// daemon, which the app starts if it isn't running; closing the app leaves the instant replay running.
//
//   lightstop-app               open the window
//   lightstop-app --background  start with the desktop: make sure the daemon runs, sit in the tray
#include "backend.hpp"
#include "clips.hpp"
#include "render.hpp"

#include "../common/util.hpp"

#include <QAction>
#include <QApplication>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QPainter>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickImageProvider>
#include <QQuickStyle>
#include <QFileInfo>
#include <QUrl>
#include <QQuickWindow>
#include <QSystemTrayIcon>
#include <QTimer>

#include <memory>

namespace {

QIcon appIcon() {
    QIcon icon = QIcon::fromTheme("io.github.ultiminium.Lightstop");
    if (icon.isNull()) icon = QIcon(":/qt/qml/Lightstop/icons/io.github.ultiminium.Lightstop.svg");
    return icon;
}

// The tray icon with a red dot while recording, grey while the instant replay is off.
QIcon trayIcon(bool recording, bool replayOn) {
    QIcon base = appIcon();
    QIcon out;
    for (int sz : {16, 22, 24, 32, 48, 64}) {
        QPixmap pm = base.pixmap(sz, sz, replayOn || recording ? QIcon::Normal : QIcon::Disabled);
        if (recording) {
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            qreal r = sz * 0.22;
            QPointF c(sz - r - 0.5, sz - r - 0.5);
            p.setPen(QPen(QColor(16, 17, 20), sz * 0.06));
            p.setBrush(QColor(255, 77, 79));
            p.drawEllipse(c, r, r);
        }
        out.addPixmap(pm);
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    QApplication::setApplicationName("Lightstop");
    QApplication::setOrganizationName("Lightstop");
    QApplication::setDesktopFileName("io.github.ultiminium.Lightstop");  // Wayland app id: window icon and grouping
    QApplication app(argc, argv);
    app.setWindowIcon(appIcon());
    app.setQuitOnLastWindowClosed(false);
    const bool background = app.arguments().contains("--background");
    // Files to open in the player: lightstop-app FILE... (as the desktop file's %F passes them).
    QStringList files;
    for (const QString& a : app.arguments().mid(1)) {
        if (a.startsWith("-")) continue;
        const QUrl u(a);
        const QString p = u.isLocalFile() ? u.toLocalFile() : QFileInfo(a).absoluteFilePath();
        if (QFileInfo(p).isFile()) files << p;
    }

    // One app at a time: a second launch brings the first one's window up.
    const QString sock = QString::fromStdString(ls::runtimeDir()) + "/lightstop-app.sock";
    {
        QLocalSocket probe;
        probe.connectToServer(sock);
        if (probe.waitForConnected(500)) {
            if (!files.isEmpty()) {
                for (const QString& f : files) probe.write("open " + f.toUtf8() + "\n");
                probe.waitForBytesWritten(500);
            } else if (!background) {
                probe.write("show\n");
                probe.waitForBytesWritten(500);
            }
            return 0;
        }
    }
    QLocalServer::removeServer(sock);
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    server.listen(sock);

    Backend backend(nullptr);
    QQuickStyle::setStyle("Basic");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);  // the player renders with libmpv's OpenGL API
    QQmlApplicationEngine engine;
    engine.addImageProvider("thumb", new ThumbProvider);
    // App icons from the icon theme (or a file path), as named in desktop files.
    class AppIconProvider : public QQuickImageProvider {
    public:
        AppIconProvider() : QQuickImageProvider(QQuickImageProvider::Pixmap) {}
        QPixmap requestPixmap(const QString& id, QSize* size, const QSize& want) override {
            const QString name = QUrl::fromPercentEncoding(id.toUtf8());
            const int px = want.width() > 0 ? want.width() : 48;
            QIcon icon = name.startsWith('/') ? QIcon(name) : QIcon::fromTheme(name);
            QPixmap pm = icon.pixmap(px, px);
            if (size) *size = pm.size();
            return pm;
        }
    };
    engine.addImageProvider("appicon", new AppIconProvider);
    QQuickWindow* window = nullptr;

    auto showWindow = [&] {
        if (!window) {
            engine.loadFromModule("Lightstop", "Main");
            if (engine.rootObjects().isEmpty()) return;
            window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst());
            QObject::connect(window, &QQuickWindow::visibleChanged, &backend,
                             [&backend](bool v) { backend.setPollFast(v); });
        }
        window->show();
        window->raise();
        window->requestActivate();
    };
    QObject::connect(&server, &QLocalServer::newConnection, &app, [&] {
        while (QLocalSocket* c = server.nextPendingConnection()) {
            QObject::connect(c, &QLocalSocket::readyRead, c, [c, &showWindow, &backend] {
                for (const QByteArray& line : c->readAll().split('\n')) {
                    if (line.startsWith("show")) showWindow();
                    else if (line.startsWith("open ")) {
                        showWindow();
                        backend.requestOpen(QString::fromUtf8(line.mid(5)));
                    }
                }
                c->deleteLater();
            });
        }
    });

    // Tray icon.
    QSystemTrayIcon tray;
    QMenu menu;
    QAction* saveAct = menu.addAction(QObject::tr("Save replay"));
    QAction* recAct = menu.addAction(QObject::tr("Start recording"));
    QAction* replayAct = menu.addAction(QObject::tr("Instant replay"));
    replayAct->setCheckable(true);
    menu.addSeparator();
    QAction* openAct = menu.addAction(QObject::tr("Open Lightstop"));
    QAction* folderAct = menu.addAction(QObject::tr("Open clips folder"));
    menu.addSeparator();
    QAction* quitAct = menu.addAction(QObject::tr("Quit"));
    QObject::connect(saveAct, &QAction::triggered, &backend, &Backend::saveReplay);
    QObject::connect(recAct, &QAction::triggered, &backend, &Backend::toggleRecording);
    QObject::connect(replayAct, &QAction::triggered, &backend, [&](bool on) { backend.setInstantReplay(on); });
    QObject::connect(openAct, &QAction::triggered, &app, showWindow);
    QObject::connect(folderAct, &QAction::triggered, &backend,
                     [&] { backend.openPath(backend.status().value("clipsDir").toString()); });
    QObject::connect(quitAct, &QAction::triggered, &backend, &Backend::quitLightstop);
    tray.setContextMenu(&menu);
    tray.setToolTip("Lightstop");
    QObject::connect(&tray, &QSystemTrayIcon::activated, &app, [&](QSystemTrayIcon::ActivationReason r) {
        if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick) {
            if (window && window->isVisible() && window->isActive()) window->hide();
            else showWindow();
        }
    });
    bool lastRec = false, lastReplay = true, iconSet = false;
    auto updateTray = [&] {
        const QVariantMap st = backend.status();
        const bool connected = backend.connected();
        const bool rec = st.value("recording").toBool();
        const bool replay = st.value("instantReplay", true).toBool();
        saveAct->setEnabled(connected && st.value("capturing").toBool() && replay);
        recAct->setEnabled(connected);
        recAct->setText(rec ? QObject::tr("Stop recording") : QObject::tr("Start recording"));
        replayAct->setEnabled(connected);
        replayAct->setChecked(replay);
        if (!iconSet || rec != lastRec || replay != lastReplay) {
            tray.setIcon(trayIcon(rec, replay));
            lastRec = rec;
            lastReplay = replay;
            iconSet = true;
        }
        QString tip = !connected ? QObject::tr("Lightstop is not running")
                      : rec      ? QObject::tr("Recording")
                      : replay   ? QObject::tr("Instant replay on")
                                 : QObject::tr("Instant replay off");
        tray.setToolTip("Lightstop — " + tip);
        const bool wantTray = backend.settings().value("tray", true).toBool();
        if (wantTray != tray.isVisible()) tray.setVisible(wantTray);
    };
    QObject::connect(&backend, &Backend::statusChanged, &app, updateTray);
    QObject::connect(&backend, &Backend::connectedChanged, &app, updateTray);
    QObject::connect(&backend, &Backend::settingsChanged, &app, updateTray);
    updateTray();

    // Closing the window: stay in the tray, or quit the app (never the instant replay) without one.
    QObject::connect(&app, &QGuiApplication::lastWindowClosed, &app, [&] {
        if (!tray.isVisible() || !QSystemTrayIcon::isSystemTrayAvailable()) app.quit();
    });

    // Development aid: LIGHTSTOP_SCREENSHOT=/path/prefix renders each page to prefix-N.png, then quits.
    if (const QString shot = qEnvironmentVariable("LIGHTSTOP_SCREENSHOT"); !shot.isEmpty()) {
        auto step = std::make_shared<int>(0);
        auto* t = new QTimer(&app);
        QObject::connect(t, &QTimer::timeout, &app, [&, step, shot, t] {
            if (!window) return;
            int n = (*step)++;
            if (n % 2 == 0) {
                window->setProperty("page", n / 2);
                return;
            }
            window->grabWindow().save(QString("%1-%2.png").arg(shot).arg(n / 2));
            if (n / 2 == 3) {
                t->stop();
                app.quit();
            }
        });
        // LIGHTSTOP_SCREENSHOT_CLIP=/path: the clip shown on the Render page.
        if (const QString c = qEnvironmentVariable("LIGHTSTOP_SCREENSHOT_CLIP"); !c.isEmpty())
            if (auto* r = engine.singletonInstance<Renderer*>("Lightstop", "Renderer")) r->setClip(c);
        QTimer::singleShot(2500, t, [t] { t->start(1500); });
    }

    // Screenshot runs (development) only look: they never start a daemon of their own.
    if (qEnvironmentVariable("LIGHTSTOP_SCREENSHOT").isEmpty()) backend.startDaemon();  // no-op once it answers
    if (!background || !files.isEmpty()) {
        showWindow();
        for (const QString& f : files) backend.requestOpen(f);
    } else if (!backend.settings().value("tray", true).toBool() || !QSystemTrayIcon::isSystemTrayAvailable()) {
        // Started with the desktop but nothing to show: make sure the daemon comes up, then leave.
        QTimer::singleShot(4000, &app, &QCoreApplication::quit);
    }
    return app.exec();
}
