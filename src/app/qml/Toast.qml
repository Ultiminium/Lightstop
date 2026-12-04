// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick

// A short message at the bottom of the window.
Rectangle {
    id: t
    property bool error: false
    function show(text, isError) {
        label.text = text
        error = isError
        opacity = 1
        hideTimer.restart()
    }
    anchors.horizontalCenter: parent.horizontalCenter
    anchors.bottom: parent.bottom
    anchors.bottomMargin: 24
    width: Math.min(row.implicitWidth + 32, parent.width - 80)
    height: Math.max(42, row.implicitHeight + 20)
    radius: 21
    color: Theme.surface3
    border.color: error ? Theme.red : Theme.borderStrong
    opacity: 0
    visible: opacity > 0
    z: 100
    Behavior on opacity { NumberAnimation { duration: 180 } }
    Row {
        id: row
        anchors.centerIn: parent
        spacing: 9
        Icon { name: t.error ? "warning" : "check"; size: 17; color: t.error ? Theme.red : Theme.green; anchors.verticalCenter: parent.verticalCenter }
        Text {
            id: label
            color: Theme.text
            font.pixelSize: 13
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            width: Math.min(implicitWidth, t.parent.width - 140)
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    Timer { id: hideTimer; interval: 3200; onTriggered: t.opacity = 0 }
}
