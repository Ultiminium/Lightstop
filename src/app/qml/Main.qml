// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Lightstop

ApplicationWindow {
    id: win
    width: 1080
    height: 720
    minimumWidth: 880
    minimumHeight: 600
    title: "Lightstop"
    color: Theme.bg
    property int page: 0
    // Closing the window (it hides to the tray) stops the player, sound included.
    onVisibleChanged: if (!visible && viewer.path !== "") viewer.close()
    function renderClip(path, start, end) {
        Renderer.clip = path
        renderPage.start = start || 0
        renderPage.end = end || 0
        page = 2
    }
    function openViewer(path) { viewer.open(path) }
    function openFile() { openDlg.open() }

    function fmtTime(s) {
        s = Math.max(0, Math.round(s))
        const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60, sec = s % 60
        return (h > 0 ? h + ":" + String(m).padStart(2, "0") : m) + ":" + String(sec).padStart(2, "0")
    }
    function fmtLength(s) {
        if (s < 60) return qsTr("%1 seconds").arg(s)
        const m = s / 60
        return m === 1 ? qsTr("1 minute") : Number.isInteger(m) ? qsTr("%1 minutes").arg(m) : qsTr("%1 minutes").arg(m.toFixed(1))
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillHeight: true
            Layout.preferredWidth: 220
            color: Theme.sidebar

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 14
                anchors.topMargin: 20
                spacing: 4

                RowLayout {
                    spacing: 11
                    Layout.leftMargin: 6
                    Layout.bottomMargin: 22
                    Image {
                        source: "icons/io.github.ultiminium.Lightstop.svg"
                        sourceSize.width: 34
                        sourceSize.height: 34
                    }
                    Text { text: "Lightstop"; color: Theme.text; font.pixelSize: 19; font.weight: Font.Bold }
                }
                NavButton { text: qsTr("Home"); iconName: "home"; active: win.page === 0; onClicked: win.page = 0 }
                NavButton { text: qsTr("Clips"); iconName: "clips"; active: win.page === 1; onClicked: win.page = 1 }
                NavButton { text: qsTr("Render"); iconName: "render"; active: win.page === 2; onClicked: win.page = 2 }
                NavButton { text: qsTr("Settings"); iconName: "settings"; active: win.page === 3; onClicked: win.page = 3 }
                Item { Layout.fillHeight: true }

                // What Lightstop is doing, always visible.
                Rectangle {
                    id: pill
                    Layout.fillWidth: true
                    implicitHeight: Math.max(54, pillCol.implicitHeight + 24)
                    radius: Theme.radius
                    color: Theme.surface
                    border.color: Theme.border
                    readonly property var st: Backend.status
                    readonly property bool rec: Backend.connected && st.recording === true
                    readonly property bool on: Backend.connected && st.instantReplay === true && st.capturing === true
                    readonly property bool err: Backend.connected && st.state === "error"
                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10
                        Rectangle {
                            width: 10
                            height: 10
                            radius: 5
                            color: pill.rec ? Theme.red : pill.err ? Theme.red : pill.on ? Theme.green : Theme.textFaint
                            SequentialAnimation on opacity {
                                running: pill.rec
                                loops: Animation.Infinite
                                NumberAnimation { to: 0.3; duration: 700 }
                                NumberAnimation { to: 1; duration: 700 }
                                onRunningChanged: if (!running) parent.opacity = 1
                            }
                        }
                        ColumnLayout {
                            id: pillCol
                            spacing: 1
                            Layout.fillWidth: true
                            Text {
                                color: Theme.text
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                                text: !Backend.connected ? (Backend.starting ? qsTr("Starting…") : qsTr("Not running"))
                                    : pill.rec ? qsTr("Recording")
                                    : pill.err ? qsTr("Can't capture")
                                    : pill.on ? qsTr("Instant replay on")
                                    : qsTr("Instant replay off")
                            }
                            Text {
                                color: Theme.textFaint
                                font.pixelSize: 11
                                wrapMode: Text.Wrap
                                Layout.fillWidth: true
                                text: !Backend.connected ? "" : pill.rec ? win.fmtTime(Backend.status.recordingS)
                                    : pill.on ? qsTr("%1 / %2").arg(win.fmtTime(Backend.status.replayHeldS || 0)).arg(win.fmtTime(Backend.status.replaySeconds || 0))
                                    : ""
                                visible: text !== ""
                            }
                        }
                    }
                }
            }
        }
        Rectangle { Layout.fillHeight: true; width: 1; color: Theme.border }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: win.page
            HomePage { onShowClips: win.page = 1; onShowSettings: win.page = 3 }
            ClipsPage {}
            RenderPage { id: renderPage }
            SettingsPage {}
        }
    }

    ViewerPage { id: viewer; anchors.fill: parent; visible: path !== "" }

    FileDialog {
        id: openDlg
        title: qsTr("Open a video")
        nameFilters: [qsTr("Videos and pictures") + " (*.mp4 *.mkv *.webm *.mov *.avi *.m4v *.ts *.flv *.wmv *.mpg *.mpeg *.ogv *.png *.jpg *.jpeg *.webp *.gif *.avif)", qsTr("All files") + " (*)"]
        onAccepted: viewer.open(Backend.localPath(selectedFile))
    }

    Toast { id: toast }
    Connections {
        target: Backend
        function onMessage(text, error) { toast.show(text, error) }
        function onOpenFileRequested(path) { viewer.open(path) }
        function onClipSaved(path) { toast.show(qsTr("Saved %1").arg(path.split("/").pop()), false) }
    }
}
