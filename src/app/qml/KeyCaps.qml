// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick

// "Alt+Shift+F10" drawn as key caps.
Row {
    id: kc
    property string keys
    property bool dim: false
    spacing: 4
    function parts(k) {
        let out = [], cur = ""
        for (const ch of k) {
            if (ch === "+" && cur !== "") { out.push(cur); cur = "" } else cur += ch
        }
        if (cur !== "") out.push(cur)
        return out.map(p => p === "Meta" ? "Super" : p === "PgUp" ? "Page Up" : p === "PgDown" ? "Page Down" : p)
    }
    Repeater {
        model: kc.parts(kc.keys)
        Rectangle {
            height: 24
            width: Math.max(26, label.implicitWidth + 14)
            radius: 5
            color: kc.dim ? Theme.surface3 : "#30333b"
            border.color: "#41454f"
            Rectangle {  // key cap bottom edge
                anchors.bottom: parent.bottom
                width: parent.width
                height: 2
                radius: 5
                color: "#1a1c21"
                opacity: 0.6
            }
            Text {
                id: label
                anchors.centerIn: parent
                anchors.verticalCenterOffset: -1
                text: modelData
                color: kc.dim ? Theme.textDim : Theme.text
                font.pixelSize: 12
                font.weight: Font.Medium
            }
        }
    }
}
