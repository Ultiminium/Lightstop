// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// kind: "primary" (accent), "danger" (red), "normal", "ghost"
AbstractButton {
    id: b
    property string kind: "normal"
    property string iconName: ""
    property string hint: ""   // e.g. the hotkey, shown dimmer after the label
    property bool big: false
    implicitHeight: big ? 46 : 36
    implicitWidth: row.implicitWidth + (big ? 36 : 26)
    hoverEnabled: true
    focusPolicy: Qt.TabFocus

    readonly property color fg: kind === "primary" ? Theme.accentText : kind === "danger" ? "#ffffff" : Theme.text
    background: Rectangle {
        radius: Theme.radiusSmall + (b.big ? 2 : 0)
        color: !b.enabled ? Theme.surface3
             : b.kind === "primary" ? (b.down ? Qt.darker(Theme.accent, 1.08) : b.hovered ? Theme.accentHover : Theme.accent)
             : b.kind === "danger" ? (b.down ? Qt.darker(Theme.red, 1.08) : b.hovered ? Theme.redHover : Theme.red)
             : b.kind === "ghost" ? (b.hovered ? Theme.surface3 : "transparent")
             : (b.down ? Theme.surface2 : b.hovered ? Theme.hover : Theme.surface3)
        border.color: b.kind === "normal" ? Theme.borderStrong : "transparent"
        border.width: b.kind === "normal" ? 1 : 0
        opacity: b.enabled ? 1 : 0.6
        Behavior on color { ColorAnimation { duration: 90 } }
    }
    contentItem: Item {
        RowLayout {
            id: row
            anchors.centerIn: parent
            spacing: 8
            Icon {
                visible: b.iconName !== ""
                name: b.iconName
                size: b.big ? 20 : 17
                color: b.enabled ? b.fg : Theme.textFaint
            }
            Text {
                text: b.text
                visible: b.text !== ""
                color: b.enabled ? b.fg : Theme.textFaint
                font.pixelSize: b.big ? 15 : 13
                font.weight: Font.DemiBold
            }
            Text {
                visible: b.hint !== ""
                text: b.hint
                color: b.fg
                opacity: 0.6
                font.pixelSize: b.big ? 13 : 12
            }
        }
    }
}
