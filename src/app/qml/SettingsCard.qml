// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: sc
    property string title
    property string iconName
    property string note: ""
    default property alias rows: body.data
    Layout.fillWidth: true
    spacing: 10

    RowLayout {
        spacing: 9
        Layout.leftMargin: 2
        Icon { name: sc.iconName; size: 17; color: Theme.accent }
        Text { text: sc.title; color: Theme.text; font.pixelSize: 15; font.weight: Font.DemiBold }
    }
    Text {
        visible: sc.note !== ""
        text: sc.note
        color: Theme.textFaint
        font.pixelSize: 12
        wrapMode: Text.Wrap
        Layout.fillWidth: true
        Layout.leftMargin: 2
    }
    Card {
        Layout.fillWidth: true
        implicitHeight: body.implicitHeight + 4
        ColumnLayout {
            id: body
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 18
            anchors.rightMargin: 18
            anchors.top: parent.top
            anchors.topMargin: 2
            spacing: 0
        }
    }
}
