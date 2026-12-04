// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls

// A drop-down of {text, value} options bound to one setting. With `custom`, a last "Custom" entry opens a field
// beside the drop-down for any value. The drop-down is as wide as its longest option: text is never cut off.
Row {
    id: r
    spacing: 8
    property var options: []
    property var value
    property bool custom: false
    property string customKind: "number"  // number | size ("WIDTHxHEIGHT")
    property string unit: ""
    property real min: 0
    property real max: 1e9
    property bool integer: false
    signal picked(var value)

    readonly property var allOptions: custom ? options.concat([{ text: qsTr("Custom"), value: "__custom" }]) : options
    readonly property int matched: indexFor(value, options)
    property bool customMode: false
    readonly property bool showField: custom && (customMode || matched < 0)
    onMatchedChanged: if (matched >= 0 && !field.activeFocus) customMode = false
    onValueChanged: if (!field.activeFocus) field.text = fmt(value)

    function indexFor(v, opts) {
        for (let i = 0; i < opts.length; ++i)
            if (String(opts[i].value) === String(v)) return i
        return -1
    }
    function fmt(v) {
        if (v === undefined || v === null) return ""
        if (customKind === "size") return String(v) === "native" ? "" : String(v).replace("x", "×")
        const n = Number(v)
        return isNaN(n) ? "" : String(n)
    }
    function parse(t) {
        t = t.trim().replace(/[×*X ]/g, "x").replace(/,/g, ".")
        if (customKind === "size") {
            const m = t.match(/^(\d+)x(\d+)$/)
            if (!m) return undefined
            const w = Number(m[1]), h = Number(m[2])
            return w >= 16 && h >= 16 && w <= 16384 && h <= 16384 ? (w & ~1) + "x" + (h & ~1) : undefined
        }
        let n = Number(t)
        if (t === "" || isNaN(n)) return undefined
        if (integer) n = Math.round(n)
        return n >= min && n <= max ? n : undefined
    }
    function commit() {
        const v = parse(field.text)
        if (v === undefined) { field.text = fmt(value); field.bad = false; return }
        field.bad = false
        picked(v)
    }

    FontMetrics { id: fm; font.pixelSize: 13 }
    function widest(opts) {
        let w = 0
        for (const o of opts) w = Math.max(w, fm.advanceWidth(o.text))
        return Math.ceil(w)
    }

    ComboBox {
        id: c
        model: r.allOptions
        textRole: "text"
        implicitWidth: Math.max(120, r.widest(r.allOptions) + 52)
        implicitHeight: 36
        currentIndex: r.showField ? r.allOptions.length - 1 : r.matched
        displayText: currentIndex >= 0 ? r.allOptions[currentIndex].text : String(r.value)
        onActivated: (i) => {
            if (r.allOptions[i].value === "__custom") {
                r.customMode = true
                field.text = r.fmt(r.value)
                field.forceActiveFocus()
                field.selectAll()
            } else {
                r.customMode = false
                r.picked(r.allOptions[i].value)
            }
        }

        background: Rectangle {
            radius: Theme.radiusSmall
            color: c.hovered ? Theme.hover : Theme.surface3
            border.color: c.popup.visible ? Theme.accent : Theme.borderStrong
        }
        contentItem: Text {
            leftPadding: 12
            rightPadding: 30
            text: c.displayText
            color: c.enabled ? Theme.text : Theme.textFaint
            font.pixelSize: 13
            verticalAlignment: Text.AlignVCenter
        }
        indicator: Icon {
            name: "chevron"
            size: 16
            rotation: 90
            color: Theme.textDim
            x: c.width - width - 10
            y: (c.height - height) / 2
        }
        delegate: ItemDelegate {
            width: ListView.view.width
            implicitHeight: Math.max(34, dl.implicitHeight + 14)
            highlighted: c.highlightedIndex === index
            contentItem: Text {
                id: dl
                text: modelData.text
                color: index === c.currentIndex ? Theme.accent : Theme.text
                font.pixelSize: 13
                verticalAlignment: Text.AlignVCenter
                wrapMode: Text.Wrap
                leftPadding: 4
            }
            background: Rectangle {
                radius: 6
                color: highlighted ? Theme.hover : "transparent"
            }
        }
        popup: Popup {
            y: c.height + 4
            width: c.width
            implicitHeight: Math.min(contentItem.implicitHeight + 12, 380)
            padding: 6
            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: c.popup.visible ? c.delegateModel : null
                currentIndex: c.highlightedIndex
                ScrollIndicator.vertical: ScrollIndicator {}
            }
            background: Rectangle {
                radius: Theme.radius
                color: Theme.surface2
                border.color: Theme.borderStrong
            }
        }
    }

    TextField {
        id: field
        visible: r.showField
        property bool bad: false
        width: Math.ceil(fm.advanceWidth(r.customKind === "size" ? "00000×00000" : "000000")) + leftPadding + rightPadding
        height: 36
        font.pixelSize: 13
        color: Theme.text
        selectionColor: Theme.accent
        selectedTextColor: Theme.accentText
        leftPadding: 10
        rightPadding: unitLabel.visible ? unitLabel.implicitWidth + 16 : 10
        placeholderText: r.customKind === "size" ? "1920×1080" : ""
        placeholderTextColor: Theme.textFaint
        horizontalAlignment: TextInput.AlignLeft
        verticalAlignment: TextInput.AlignVCenter
        inputMethodHints: r.customKind === "size" ? Qt.ImhNone : Qt.ImhFormattedNumbersOnly
        Component.onCompleted: text = r.fmt(r.value)
        onTextEdited: bad = text.trim() !== "" && r.parse(text) === undefined
        onEditingFinished: r.commit()
        Keys.onEscapePressed: { text = r.fmt(r.value); focus = false }
        background: Rectangle {
            radius: Theme.radiusSmall
            color: Theme.surface3
            border.color: field.bad ? Theme.red : field.activeFocus ? Theme.accent : Theme.borderStrong
        }
        Text {
            id: unitLabel
            visible: r.unit !== ""
            text: r.unit
            color: Theme.textFaint
            font.pixelSize: 13
            anchors.right: parent.right
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
        }
    }
}
