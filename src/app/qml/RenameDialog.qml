// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Lightstop

Popup {
    id: d
    property string path
    function ask(p, name) {
        path = p
        field.text = name
        open()
        field.forceActiveFocus()
        field.selectAll()
    }
    function accept() {
        if (Backend.renameClip(d.path, field.text) !== "") close()
    }
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: 440
    modal: true
    padding: 22
    background: Rectangle { color: Theme.surface; radius: Theme.radius + 2; border.color: Theme.borderStrong }
    Overlay.modal: Rectangle { color: Qt.rgba(0, 0, 0, 0.55) }
    ColumnLayout {
        anchors.fill: parent
        spacing: 16
        Text { text: qsTr("Rename clip"); color: Theme.text; font.pixelSize: 17; font.weight: Font.Bold }
        TextField {
            id: field
            Layout.fillWidth: true
            color: Theme.text
            font.pixelSize: 14
            selectByMouse: true
            selectionColor: Theme.accent
            selectedTextColor: Theme.accentText
            onAccepted: d.accept()
            background: Rectangle { implicitHeight: 38; radius: Theme.radiusSmall; color: Theme.surface3; border.color: field.activeFocus ? Theme.accent : Theme.borderStrong }
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            spacing: 8
            LButton { text: qsTr("Cancel"); onClicked: d.close() }
            LButton { kind: "primary"; text: qsTr("Rename"); onClicked: d.accept() }
        }
    }
}
