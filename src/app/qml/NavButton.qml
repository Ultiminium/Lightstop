// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

AbstractButton {
    id: n
    property string iconName
    property bool active: false
    Layout.fillWidth: true
    implicitHeight: 40
    hoverEnabled: true
    background: Rectangle {
        radius: Theme.radiusSmall
        color: n.active ? Theme.surface3 : n.hovered ? Theme.surface2 : "transparent"
        Rectangle {
            visible: n.active
            width: 3
            height: 18
            radius: 2
            color: Theme.accent
            anchors.verticalCenter: parent.verticalCenter
            x: 0
        }
    }
    contentItem: RowLayout {
        spacing: 12
        Item { width: 4 }
        Icon { name: n.iconName; size: 19; color: n.active ? Theme.accent : Theme.textDim }
        Text {
            text: n.text
            color: n.active ? Theme.text : Theme.textDim
            font.pixelSize: 14
            font.weight: n.active ? Font.DemiBold : Font.Normal
            Layout.fillWidth: true
        }
    }
}
