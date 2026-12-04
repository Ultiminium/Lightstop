// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Lightstop

Item {
    id: page
    readonly property string folder: Backend.status.clipsDir || ""

    ClipModel { id: clips; folder: page.folder; filter: filterBar.value }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 32
        anchors.rightMargin: 20
        anchors.topMargin: 28
        spacing: 16

        RowLayout {
            Layout.fillWidth: true
            Layout.rightMargin: 12
            spacing: 12
            ColumnLayout {
                spacing: 3
                Layout.fillWidth: true
                Text { text: qsTr("Clips"); color: Theme.text; font.pixelSize: 26; font.weight: Font.Bold }
                Text {
                    text: page.folder === "" ? "" : (clips.count === 1 ? "1 clip" : clips.count + " clips") + "  ·  " + clips.totalSize + "  ·  " + page.folder
                    color: Theme.textFaint
                    font.pixelSize: 12
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    Layout.fillWidth: true
                }
            }
            // All / Replays / Recordings
            Rectangle {
                id: filterBar
                property string value: "all"
                implicitWidth: segs.implicitWidth + 8
                implicitHeight: 36
                radius: Theme.radiusSmall
                color: Theme.surface2
                border.color: Theme.border
                Row {
                    id: segs
                    anchors.centerIn: parent
                    spacing: 2
                    Repeater {
                        model: [{ t: qsTr("All"), v: "all" }, { t: qsTr("Replays"), v: "replay" }, { t: qsTr("Recordings"), v: "recording" }]
                        AbstractButton {
                            height: 28
                            width: lbl.implicitWidth + 24
                            hoverEnabled: true
                            readonly property bool sel: filterBar.value === modelData.v
                            background: Rectangle { radius: 5; color: parent.sel ? Theme.surface3 : parent.hovered ? Theme.surface : "transparent" }
                            contentItem: Text { id: lbl; text: modelData.t; color: parent.sel ? Theme.text : Theme.textDim; font.pixelSize: 13; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                            onClicked: filterBar.value = modelData.v
                        }
                    }
                }
            }
            LButton { text: qsTr("Open file"); iconName: "play"; onClicked: win.openFile() }
            LButton { text: qsTr("Open folder"); iconName: "folder"; enabled: page.folder !== ""; onClicked: Backend.openPath(page.folder) }
        }

        // A grid whose rows are as tall as their tallest card, so long names wrap instead of being cut off.
        Flickable {
            id: grid
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentHeight: flow.implicitHeight + 20
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            readonly property int columns: Math.max(2, Math.floor(width / 290))
            GridLayout {
                id: flow
                width: grid.width - 18
                columns: grid.columns
                columnSpacing: 18
                rowSpacing: 18
                Repeater {
                    model: clips
                    ClipCard {
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        Layout.alignment: Qt.AlignTop
                        path: model.path; name: model.name; date: model.date; size: model.size; duration: model.duration; thumb: model.thumb
                        onRenameRequested: renameDlg.ask(model.path, model.name)
                    }
                }
                Repeater { model: Math.max(0, grid.columns - clips.count); Item { Layout.fillWidth: true; Layout.preferredWidth: 1 } }
            }
        }
    }

    ColumnLayout {
        visible: clips.count === 0
        anchors.centerIn: parent
        spacing: 10
        Icon { name: "clips"; size: 40; color: Theme.textFaint; Layout.alignment: Qt.AlignHCenter }
        Text {
            text: filterBar.value === "recording" ? qsTr("No recordings yet") : filterBar.value === "replay" ? qsTr("No replays yet") : qsTr("No clips yet")
            color: Theme.text
            font.pixelSize: 16
            font.weight: Font.DemiBold
            Layout.alignment: Qt.AlignHCenter
        }
        Text {
            readonly property var k: Backend.status.hotkeys || ({})
            visible: text !== ""
            text: k["save-replay"] ? qsTr("Press %1 to save one.").arg(k["save-replay"]) : ""
            color: Theme.textFaint
            font.pixelSize: 13
            Layout.alignment: Qt.AlignHCenter
        }
    }

    RenameDialog { id: renameDlg }
}
