// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Layouts

// One row in a settings card: label + explanation on the left, the control on the right.
Item {
    id: r
    property string label
    property string note: ""
    property string iconSource: ""
    property bool last: false
    default property alias control: slot.data
    Layout.fillWidth: true
    implicitHeight: Math.max(texts.implicitHeight, slot.childrenRect.height) + 26

    Image {
        id: icon
        visible: r.iconSource !== ""
        source: r.iconSource
        sourceSize.width: 28
        sourceSize.height: 28
        width: visible ? 28 : 0
        height: 28
        anchors.left: parent.left
        anchors.verticalCenter: parent.verticalCenter
    }
    ColumnLayout {
        id: texts
        anchors.left: icon.right
        anchors.leftMargin: icon.visible ? 12 : 0
        anchors.right: slot.left
        anchors.rightMargin: 20
        anchors.verticalCenter: parent.verticalCenter
        spacing: 3
        Text {
            text: r.label
            color: Theme.text
            font.pixelSize: 14
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
        Text {
            visible: r.note !== ""
            text: r.note
            color: Theme.textFaint
            font.pixelSize: 12
            Layout.fillWidth: true
            wrapMode: Text.Wrap
        }
    }
    Item {
        id: slot
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        width: childrenRect.width
        height: childrenRect.height
    }
    Rectangle {
        visible: !r.last
        anchors.bottom: parent.bottom
        width: parent.width
        height: 1
        color: Theme.border
    }
}
