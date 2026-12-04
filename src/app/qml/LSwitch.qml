// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls

Switch {
    id: s
    implicitWidth: 46
    implicitHeight: 26
    padding: 0
    indicator: Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: s.checked ? Theme.accent : Theme.surface3
        border.color: s.checked ? Theme.accent : Theme.borderStrong
        opacity: s.enabled ? 1 : 0.5
        Behavior on color { ColorAnimation { duration: 120 } }
        Rectangle {
            width: 20
            height: 20
            radius: 10
            y: 3
            x: s.checked ? parent.width - width - 3 : 3
            color: s.checked ? Theme.accentText : Theme.textDim
            Behavior on x { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
        }
    }
    contentItem: Item {}
}
