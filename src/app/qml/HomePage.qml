// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Lightstop

Flickable {
    id: page
    signal showClips()
    signal showSettings()
    contentHeight: col.implicitHeight + 64
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}

    readonly property var st: Backend.status
    readonly property var keys: st.hotkeys || ({})
    readonly property bool connected: Backend.connected
    readonly property bool capturing: connected && st.capturing === true
    readonly property bool recording: connected && st.recording === true
    readonly property bool replayOn: Backend.settings.instant_replay === true

    ColumnLayout {
        id: col
        x: 32
        y: 28
        width: page.width - 64
        spacing: 22

        Text { text: qsTr("Home"); color: Theme.text; font.pixelSize: 26; font.weight: Font.Bold }

        // Not running / can't capture.
        Card {
            visible: !page.connected || page.st.state === "error"
            Layout.fillWidth: true
            implicitHeight: problemCol.implicitHeight + 36
            border.color: Theme.red
            ColumnLayout {
                id: problemCol
                anchors.fill: parent
                anchors.margins: 18
                spacing: 10
                RowLayout {
                    spacing: 10
                    Icon { name: "warning"; color: Theme.red; size: 20 }
                    Text {
                        text: !page.connected ? (Backend.starting ? qsTr("Starting…") : qsTr("Lightstop isn't running"))
                                              : qsTr("Can't capture the screen")
                        color: Theme.text
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                    }
                }
                Text {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Theme.textDim
                    font.pixelSize: 13
                    visible: text !== ""
                    text: !page.connected ? Backend.startError : (page.st.error || "")
                }
                RowLayout {
                    spacing: 8
                    LButton { visible: !page.connected; kind: "primary"; text: qsTr("Start"); iconName: "power"; enabled: !Backend.starting; onClicked: Backend.startDaemon() }
                    LButton { text: qsTr("Check setup"); onClicked: checks.run() }
                }
            }
        }

        // Instant replay + recording.
        Card {
            Layout.fillWidth: true
            implicitHeight: hero.implicitHeight + 48
            Rectangle {  // warm glow when on
                anchors.fill: parent
                radius: Theme.radius
                opacity: page.replayOn && page.capturing ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 300 } }
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: Qt.rgba(1, 0.71, 0.28, 0.09) }
                    GradientStop { position: 0.6; color: "transparent" }
                }
            }
            ColumnLayout {
                id: hero
                anchors.fill: parent
                anchors.margins: 24
                spacing: 18

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 16
                    ColumnLayout {
                        spacing: 4
                        Layout.fillWidth: true
                        Text { text: qsTr("Instant replay"); color: Theme.text; font.pixelSize: 20; font.weight: Font.Bold }
                        Text {
                            color: Theme.textDim
                            font.pixelSize: 13
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            text: !page.replayOn ? qsTr("Off") : qsTr("Last %1").arg(win.fmtLength(Backend.settings.replay_seconds || 120))
                        }
                    }
                    LSwitch {
                        checked: page.replayOn
                        enabled: page.connected
                        onToggled: Backend.setInstantReplay(checked)
                    }
                }

                // How much of the replay is filled.
                ColumnLayout {
                    visible: page.replayOn && page.capturing
                    Layout.fillWidth: true
                    spacing: 6
                    Rectangle {
                        Layout.fillWidth: true
                        height: 6
                        radius: 3
                        color: Theme.surface3
                        Rectangle {
                            height: parent.height
                            radius: 3
                            color: Theme.accent
                            width: parent.width * Math.min(1, (page.st.replayHeldS || 0) / Math.max(1, page.st.replaySeconds || 1))
                            Behavior on width { NumberAnimation { duration: 350 } }
                        }
                    }
                    Text {
                        color: Theme.textFaint
                        font.pixelSize: 12
                        text: win.fmtTime(Math.min(page.st.replayHeldS || 0, page.st.replaySeconds || 0)) + " / " + win.fmtTime(page.st.replaySeconds || 0)
                    }
                }

                RowLayout {
                    spacing: 10
                    LButton {
                        big: true
                        kind: "primary"
                        iconName: "save"
                        text: qsTr("Save replay")
                        hint: page.keys["save-replay"] || ""
                        enabled: page.capturing && page.replayOn
                        onClicked: Backend.saveReplay()
                    }
                    LButton {
                        big: true
                        kind: page.recording ? "danger" : "normal"
                        iconName: page.recording ? "stop" : "record"
                        text: page.recording ? qsTr("Stop  %1").arg(win.fmtTime(page.st.recordingS || 0)) : qsTr("Record")
                        hint: page.keys["toggle-recording"] || ""
                        enabled: page.connected
                        onClicked: Backend.toggleRecording()
                    }
                    Item { Layout.fillWidth: true }
                }
            }
        }

        // Latest clips.
        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            Text { text: qsTr("Recent clips"); color: Theme.text; font.pixelSize: 16; font.weight: Font.DemiBold; Layout.fillWidth: true }
            LButton { kind: "ghost"; text: qsTr("All clips"); iconName: "chevron"; onClicked: page.showClips() }
        }
        ClipModel { id: recent; folder: page.st.clipsDir || ""; limit: 4 }
        GridLayout {
            Layout.fillWidth: true
            columns: 4
            columnSpacing: 14
            visible: recent.count > 0
            Repeater {
                model: recent
                ClipCard {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    Layout.alignment: Qt.AlignTop
                    compact: true
                    path: model.path; name: model.name; date: model.date; size: model.size; duration: model.duration; thumb: model.thumb
                }
            }
            Repeater { model: Math.max(0, 4 - recent.count); Item { Layout.fillWidth: true; Layout.preferredWidth: 1 } }
        }
        Card {
            visible: recent.count === 0
            Layout.fillWidth: true
            implicitHeight: 110
            ColumnLayout {
                anchors.centerIn: parent
                spacing: 8
                Icon { name: "clips"; size: 28; color: Theme.textFaint; Layout.alignment: Qt.AlignHCenter }
                Text {
                    Layout.alignment: Qt.AlignHCenter
                    color: Theme.textDim
                    font.pixelSize: 13
                    text: page.keys["save-replay"] ? qsTr("No clips yet. Press %1 to save one.").arg(page.keys["save-replay"])
                                                   : qsTr("No clips yet.")
                }
            }
        }
    }

    ChecksDialog { id: checks }
}
