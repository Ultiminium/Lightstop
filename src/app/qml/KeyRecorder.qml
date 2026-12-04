// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Layouts
import Lightstop

// Click, press the keys you want: Lightstop registers them with the desktop. Esc cancels, Backspace clears.
ColumnLayout {
    id: root
    property string hotkeyId
    property string keys
    property string problem: ""   // from the daemon: why the key isn't active
    property string error: ""     // result of the last change
    property bool recording: false
    spacing: 4

    function stop() {
        if (!recording) return
        recording = false
        Backend.setShortcutsBlocked(false)
    }

    Connections {
        target: Backend
        function onHotkeyResult(id, ok, message) {
            if (id === root.hotkeyId) root.error = ok ? "" : message
        }
    }

    RowLayout {
        spacing: 6
        Layout.alignment: Qt.AlignRight
        Rectangle {
            id: field
            implicitWidth: 230
            implicitHeight: 36
            radius: Theme.radiusSmall
            color: root.recording ? Qt.rgba(1, 0.71, 0.28, 0.10) : (mouse.containsMouse ? Theme.hover : Theme.surface3)
            border.color: root.recording ? Theme.accent : (root.error !== "" || root.problem !== "") ? Theme.red : Theme.borderStrong
            focus: true
            activeFocusOnTab: true

            Text {
                visible: root.recording || root.keys === ""
                anchors.centerIn: parent
                text: root.recording ? qsTr("Press the keys…") : qsTr("Not set")
                color: root.recording ? Theme.accent : Theme.textFaint
                font.pixelSize: 13
            }
            KeyCaps {
                visible: !root.recording && root.keys !== ""
                anchors.centerIn: parent
                keys: root.keys
                dim: root.problem !== ""
            }
            MouseArea {
                id: mouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    root.error = ""
                    root.recording = true
                    Backend.setShortcutsBlocked(true)
                    field.forceActiveFocus()
                }
            }
            Keys.onPressed: (e) => {
                if (!root.recording) {
                    if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) {
                        root.recording = true
                        Backend.setShortcutsBlocked(true)
                        e.accepted = true
                    }
                    return
                }
                e.accepted = true
                if (e.modifiers === Qt.NoModifier && e.key === Qt.Key_Escape) { root.stop(); return }
                if (e.modifiers === Qt.NoModifier && (e.key === Qt.Key_Backspace || e.key === Qt.Key_Delete)) {
                    root.stop()
                    Backend.bindHotkey(root.hotkeyId, "")
                    return
                }
                const t = Backend.keyText(e.key, e.modifiers, e.nativeScanCode)
                if (t === "") return  // a modifier on its own: wait for the rest
                root.stop()
                Backend.bindHotkey(root.hotkeyId, t)
            }
            onActiveFocusChanged: if (!activeFocus) root.stop()
            Component.onDestruction: root.stop()
        }
        LButton {
            kind: "ghost"
            iconName: "close"
            implicitWidth: 36
            visible: root.keys !== "" && !root.recording
            ToolTipText { text: qsTr("Remove") }
            onClicked: Backend.bindHotkey(root.hotkeyId, "")
        }
    }
    Text {
        visible: root.error !== "" || root.problem !== ""
        text: root.error !== "" ? root.error : root.problem
        color: Theme.red
        font.pixelSize: 12
        Layout.alignment: Qt.AlignRight
        Layout.maximumWidth: 300
        horizontalAlignment: Text.AlignRight
        wrapMode: Text.Wrap
    }
}
