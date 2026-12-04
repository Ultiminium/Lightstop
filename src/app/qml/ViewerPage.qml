// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Lightstop

// Lightstop's own player for clips and any other video (or picture) on the computer: play, trim, send to Render.
Rectangle {
    id: viewer
    color: "black"
    focus: visible
    property string path
    readonly property bool isImage: /\.(png|jpe?g|webp|gif|bmp|avif|tiff?)$/i.test(path)
    readonly property real fps: video.fps > 0 ? video.fps : 60
    readonly property bool playing: !video.paused
    property real trimStart: 0   // seconds
    property real trimEnd: 0     // 0 = end of the video
    signal closed()

    function open(p) {
        path = p
        trimStart = 0
        trimEnd = 0
        video.source = isImage ? "" : p
        if (!isImage) video.paused = false
        forceActiveFocus()
    }
    function close() {
        video.stop()
        path = ""
        if (win.visibility === Window.FullScreen) win.showNormal()
        closed()
    }
    function clock(t) {
        const s = Math.max(0, t), m = Math.floor(s / 60), sec = s - m * 60
        return m + ":" + (sec < 10 ? "0" : "") + sec.toFixed(1)
    }
    function step(frames) { video.frameStep(frames) }
    function toggle() { video.paused = !video.paused }

    Keys.onPressed: (e) => {
        if (e.key === Qt.Key_Space || e.key === Qt.Key_K) viewer.toggle()
        else if (e.key === Qt.Key_Left) video.seek(video.position - 5)
        else if (e.key === Qt.Key_Right) video.seek(Math.min(video.duration, video.position + 5))
        else if (e.key === Qt.Key_Comma) step(-1)
        else if (e.key === Qt.Key_Period) step(1)
        else if (e.key === Qt.Key_I) trimStart = video.position
        else if (e.key === Qt.Key_O) trimEnd = video.position
        else if (e.key === Qt.Key_M) video.muted = !video.muted
        else if (e.key === Qt.Key_F) win.visibility === Window.FullScreen ? win.showNormal() : win.showFullScreen()
        else if (e.key === Qt.Key_Escape) win.visibility === Window.FullScreen ? win.showNormal() : viewer.close()
        else return
        e.accepted = true
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Top bar: back, name, actions.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 56
            color: Theme.sidebar
            visible: win.visibility !== Window.FullScreen
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8
                LButton { iconName: "back"; text: qsTr("Back"); kind: "ghost"; onClicked: viewer.close() }
                Text {
                    text: viewer.path.split("/").pop()
                    color: Theme.text
                    font.pixelSize: 14
                    font.weight: Font.DemiBold
                    wrapMode: Text.WrapAnywhere
                    Layout.fillWidth: true
                }
                LButton { iconName: "copy"; text: qsTr("Copy"); onClicked: Backend.copyClip(viewer.path) }
                LButton { iconName: "reveal"; text: qsTr("Show in folder"); onClicked: Backend.showInFolder(viewer.path) }
                LButton {
                    visible: !viewer.isImage
                    iconName: "render"
                    text: qsTr("Render")
                    onClicked: { const p = viewer.path, a = viewer.trimStart, b = viewer.trimEnd; viewer.close(); win.renderClip(p, a, b) }
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true
            MpvItem { id: video; anchors.fill: parent; visible: !viewer.isImage }
            Image {
                anchors.fill: parent
                visible: viewer.isImage
                source: viewer.isImage ? "file://" + viewer.path : ""
                fillMode: Image.PreserveAspectFit
                asynchronous: true
                autoTransform: true
            }
            Text {
                anchors.centerIn: parent
                visible: video.error !== ""
                text: qsTr("Can't play this file: %1").arg(video.error)
                color: Theme.text
                font.pixelSize: 15
            }
            MouseArea {
                anchors.fill: parent
                enabled: !viewer.isImage
                onClicked: { viewer.forceActiveFocus(); viewer.toggle() }
                onDoubleClicked: win.visibility === Window.FullScreen ? win.showNormal() : win.showFullScreen()
            }
        }

        // Controls.
        Rectangle {
            visible: !viewer.isImage
            Layout.fillWidth: true
            implicitHeight: controls.implicitHeight + 24
            color: Theme.sidebar
            ColumnLayout {
                id: controls
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 10

                // Seek bar with the trim range.
                Item {
                    id: bar
                    Layout.fillWidth: true
                    implicitHeight: 22
                    readonly property real dur: Math.max(0.001, video.duration)
                    function x2s(x) { return Math.max(0, Math.min(1, x / width)) * dur }
                    Rectangle { anchors.verticalCenter: parent.verticalCenter; width: parent.width; height: 6; radius: 3; color: Theme.surface3 }
                    Rectangle {  // kept part
                        anchors.verticalCenter: parent.verticalCenter
                        x: viewer.trimStart / bar.dur * bar.width
                        width: ((viewer.trimEnd > 0 ? viewer.trimEnd : bar.dur) - viewer.trimStart) / bar.dur * bar.width
                        height: 6
                        color: Qt.rgba(1, 0.7, 0.25, 0.35)
                    }
                    Rectangle { anchors.verticalCenter: parent.verticalCenter; width: video.position / bar.dur * bar.width; height: 6; radius: 3; color: Theme.accent }
                    Rectangle { x: video.position / bar.dur * bar.width - 7; anchors.verticalCenter: parent.verticalCenter; width: 14; height: 14; radius: 7; color: "white" }
                    Repeater {  // trim markers
                        model: [viewer.trimStart > 0 ? viewer.trimStart : -1, viewer.trimEnd > 0 ? viewer.trimEnd : -1]
                        Rectangle { visible: modelData >= 0; x: modelData / bar.dur * bar.width - 1.5; width: 3; height: 22; radius: 1; color: Theme.accent }
                    }
                    MouseArea {
                        anchors.fill: parent
                        cursorShape: Qt.PointingHandCursor
                        onPressed: (m) => video.seek(bar.x2s(m.x))
                        onPositionChanged: (m) => { if (pressed) video.seek(bar.x2s(m.x)) }
                        onReleased: viewer.forceActiveFocus()
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    LButton {
                        iconName: viewer.playing ? "pause" : "play"
                        kind: "primary"
                        onClicked: viewer.toggle()
                    }
                    LButton { text: "‹"; onClicked: viewer.step(-1); ToolTipText { text: qsTr("Previous frame") } }
                    LButton { text: "›"; onClicked: viewer.step(1); ToolTipText { text: qsTr("Next frame") } }
                    Text {
                        text: viewer.clock(video.position) + " / " + viewer.clock(video.duration)
                        color: Theme.textDim
                        font.pixelSize: 13
                        font.family: "monospace"
                        Layout.leftMargin: 6
                    }
                    Item { Layout.fillWidth: true }
                    LButton { text: qsTr("Set start"); onClicked: viewer.trimStart = video.position }
                    LButton { text: qsTr("Set end"); onClicked: viewer.trimEnd = video.position }
                    LButton {
                        visible: viewer.trimStart > 0 || viewer.trimEnd > 0
                        iconName: "close"
                        onClicked: { viewer.trimStart = 0; viewer.trimEnd = 0 }
                        ToolTipText { text: qsTr("Clear trim") }
                    }
                    LButton {
                        visible: viewer.trimStart > 0 || viewer.trimEnd > 0
                        kind: "primary"
                        iconName: "save"
                        enabled: !Renderer.running && (viewer.trimEnd === 0 || viewer.trimEnd > viewer.trimStart)
                        text: Renderer.running && Renderer.copying ? Math.floor(Renderer.progress * 100) + "%" : qsTr("Save trim")
                        onClicked: Renderer.start({ input: viewer.path, copy: true, start: viewer.trimStart, end: viewer.trimEnd,
                                                     duration: video.duration })
                    }
                    Choice {
                        value: video.speed
                        options: [0.25, 0.5, 1, 1.5, 2].map(r => ({ text: r + "×", value: r }))
                        onPicked: (v) => video.speed = v
                    }
                    LButton { iconName: "audio"; kind: video.muted ? "ghost" : "normal"; onClicked: video.muted = !video.muted; ToolTipText { text: video.muted ? qsTr("Unmute") : qsTr("Mute") } }
                    Slider { from: 0; to: 1; value: video.volume; onMoved: video.volume = value; implicitWidth: 90 }
                    LButton {
                        iconName: "fullscreen"
                        onClicked: win.visibility === Window.FullScreen ? win.showNormal() : win.showFullScreen()
                        ToolTipText { text: qsTr("Full screen") }
                    }
                }
            }
        }
    }

    Connections {
        target: Renderer
        function onFinished(path, ok) {
            if (Renderer.copying) toast.show(ok ? qsTr("Saved %1").arg(path.split("/").pop()) : Renderer.error, !ok)
        }
    }
}
