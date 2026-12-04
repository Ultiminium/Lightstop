// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Effects
import QtQuick.Layouts
import Lightstop

// One clip: thumbnail with its length, name, date and size. Click plays it; hover shows quick actions.
Item {
    id: card
    implicitHeight: body.implicitHeight
    property string path
    property string name
    property string date
    property string size
    property string duration
    property string thumb
    property bool compact: false
    signal renameRequested()

    HoverHandler { id: hover }

    ColumnLayout {
        id: body
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        spacing: 8

        Rectangle {
            id: frame
            Layout.fillWidth: true
            Layout.preferredHeight: width * 9 / 16
            radius: Theme.radius
            color: Theme.surface2
            border.color: hover.hovered ? Theme.accent : Theme.border
            clip: true

            Rectangle {  // rounded mask for the thumbnail, so its corners follow the border
                id: thumbMask
                anchors.fill: parent
                anchors.margins: 1
                radius: Theme.radius - 1
                visible: false
                layer.enabled: true
            }
            Image {
                id: img
                anchors.fill: parent
                anchors.margins: 1
                layer.enabled: true
                layer.effect: MultiEffect { maskEnabled: true; maskSource: thumbMask; maskThresholdMin: 0.5; maskSpreadAtMin: 1.0 }
                source: card.thumb
                asynchronous: true
                cache: true
                sourceSize.width: 480
                fillMode: Image.PreserveAspectCrop
                opacity: status === Image.Ready ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 200 } }
            }
            Icon {
                visible: img.status !== Image.Ready
                anchors.centerIn: parent
                name: "clips"
                size: 30
                color: Theme.textFaint
            }
            Rectangle {  // play button on hover
                anchors.centerIn: parent
                width: 52
                height: 52
                radius: 26
                color: Qt.rgba(0, 0, 0, 0.55)
                opacity: hover.hovered ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120 } }
                Icon { anchors.centerIn: parent; name: "play"; size: 24; color: "white" }
            }
            Rectangle {  // length badge
                visible: card.duration !== ""
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: 8
                width: dur.implicitWidth + 12
                height: 20
                radius: 5
                color: Qt.rgba(0, 0, 0, 0.7)
                Text { id: dur; anchors.centerIn: parent; text: card.duration; color: "white"; font.pixelSize: 11; font.weight: Font.DemiBold }
            }
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                cursorShape: Qt.PointingHandCursor
                onClicked: (m) => {
                    if (m.button === Qt.RightButton) menu.popup()
                    else win.openViewer(card.path)
                }
            }
            Row {  // quick actions
                visible: !card.compact
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.margins: 8
                spacing: 6
                opacity: hover.hovered ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120 } }
                Repeater {
                    model: [
                        { icon: "copy", tip: qsTr("Copy"), act: () => Backend.copyClip(card.path) },
                        { icon: "reveal", tip: qsTr("Show in folder"), act: () => Backend.showInFolder(card.path) },
                        { icon: "trash", tip: qsTr("Move to trash"), act: () => Backend.trashClip(card.path) }
                    ]
                    AbstractButton {
                        width: 30
                        height: 30
                        hoverEnabled: true
                        background: Rectangle { radius: 7; color: parent.hovered ? Qt.rgba(0, 0, 0, 0.85) : Qt.rgba(0, 0, 0, 0.6) }
                        contentItem: Item { Icon { anchors.centerIn: parent; name: modelData.icon; size: 16; color: "white" } }
                        ToolTipText { text: modelData.tip }
                        onClicked: modelData.act()
                    }
                }
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2
            Text {
                text: card.name
                color: Theme.text
                font.pixelSize: card.compact ? 12 : 13
                font.weight: Font.Medium
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                Layout.fillWidth: true
            }
            Text {
                text: card.date + (card.compact ? "" : "  ·  " + card.size)
                color: Theme.textFaint
                font.pixelSize: 12
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
        }
    }

    Menu {
        id: menu
        MenuItem { text: qsTr("Play"); onTriggered: win.openViewer(card.path) }
        MenuItem { text: qsTr("Copy"); onTriggered: Backend.copyClip(card.path) }
        MenuItem { text: qsTr("Show in folder"); onTriggered: Backend.showInFolder(card.path) }
        MenuItem { text: qsTr("Render"); onTriggered: win.renderClip(card.path) }
        MenuItem { text: qsTr("Rename"); onTriggered: card.renameRequested() }
        MenuSeparator {}
        MenuItem { text: qsTr("Move to trash"); onTriggered: Backend.trashClip(card.path) }
        background: Rectangle { implicitWidth: 200; color: Theme.surface2; border.color: Theme.borderStrong; radius: 8 }
        delegate: MenuItem {
            id: mi
            implicitHeight: 32
            contentItem: Text { text: mi.text; color: Theme.text; font.pixelSize: 13; leftPadding: 4 }
            background: Rectangle { color: mi.highlighted ? Theme.hover : "transparent"; radius: 5 }
        }
    }
}
