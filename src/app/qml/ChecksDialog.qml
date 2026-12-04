// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Lightstop

// Runs `lightstop doctor` and shows what it found.
Popup {
    id: d
    property string output: ""
    property bool busy: false
    function run() {
        output = ""
        busy = true
        open()
        Backend.runChecks()
    }
    Connections {
        target: Backend
        function onChecksDone(text) { d.output = text; d.busy = false }
    }
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(680, parent.width - 80)
    height: Math.min(480, parent.height - 80)
    modal: true
    padding: 22
    background: Rectangle { color: Theme.surface; radius: Theme.radius + 2; border.color: Theme.borderStrong }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    ColumnLayout {
        anchors.fill: parent
        spacing: 14
        Text { text: qsTr("Setup check"); color: Theme.text; font.pixelSize: 17; font.weight: Font.Bold }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: Theme.bg
            radius: Theme.radiusSmall
            border.color: Theme.border
            ScrollView {
                anchors.fill: parent
                anchors.margins: 12
                TextArea {
                    readOnly: true
                    selectByMouse: true
                    text: d.busy ? qsTr("Checking…") : d.output
                    color: Theme.text
                    font.family: "monospace"
                    font.pixelSize: 12
                    wrapMode: TextArea.Wrap
                    background: null
                }
            }
        }
        LButton { text: qsTr("Close"); Layout.alignment: Qt.AlignRight; onClicked: d.close() }
    }
}
