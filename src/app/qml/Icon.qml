// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Shapes

// Line icons drawn as paths (24x24 grid), so they take any colour and stay sharp at any size.
Item {
    id: root
    property string name
    property color color: Theme.text
    property real size: 18
    property real stroke: 1.8
    implicitWidth: size
    implicitHeight: size

    readonly property var paths: ({
        "render": ["M5 19 14.5 9.5 M12.4 7.4l4.2 4.2 M17 3.5v3 M15.5 5h3 M20 9v2 M19 10h2", false],
        "home": ["M4 10.5 12 4l8 6.5V19a1 1 0 0 1-1 1h-4.5v-5.5h-5V20H5a1 1 0 0 1-1-1z", false],
        "clips": ["M4 6.5A2.5 2.5 0 0 1 6.5 4h11A2.5 2.5 0 0 1 20 6.5v11a2.5 2.5 0 0 1-2.5 2.5h-11A2.5 2.5 0 0 1 4 17.5z M10 9.2v5.6l4.6-2.8z", false],
        "settings": ["M4 7h8 M16 7h4 M14 5v4 M4 12h3 M11 12h9 M9 10v4 M4 17h10 M18 17h2 M16 15v4", false],
        "save": ["M12 4v10 M7.5 9.8 12 14.3l4.5-4.5 M5 19h14", false],
        "record": ["M12 5.5a6.5 6.5 0 1 1 0 13a6.5 6.5 0 1 1 0-13z", true],
        "stop": ["M7 8.5A1.5 1.5 0 0 1 8.5 7h7A1.5 1.5 0 0 1 17 8.5v7a1.5 1.5 0 0 1-1.5 1.5h-7A1.5 1.5 0 0 1 7 15.5z", true],
        "folder": ["M3.5 7.5A2 2 0 0 1 5.5 5.5h3.8l2 2h7.2a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2h-13a2 2 0 0 1-2-2z", false],
        "copy": ["M9 9.5A1.5 1.5 0 0 1 10.5 8h7A1.5 1.5 0 0 1 19 9.5v8a1.5 1.5 0 0 1-1.5 1.5h-7A1.5 1.5 0 0 1 9 17.5z M15 8V6.5A1.5 1.5 0 0 0 13.5 5h-7A1.5 1.5 0 0 0 5 6.5v8A1.5 1.5 0 0 0 6.5 16H9", false],
        "trash": ["M4.5 7h15 M9.5 7V5h5v2 M6.5 7l.8 11.2a1.5 1.5 0 0 0 1.5 1.3h6.4a1.5 1.5 0 0 0 1.5-1.3L17.5 7 M10 10.5v6 M14 10.5v6", false],
        "reveal": ["M14 4.5h5.5V10 M19.5 4.5 11 13 M17.5 14v4a1.5 1.5 0 0 1-1.5 1.5H6A1.5 1.5 0 0 1 4.5 18V8A1.5 1.5 0 0 1 6 6.5h4", false],
        "rename": ["M4.5 19.5h4l10-10-4-4-10 10z M13 7l4 4", false],
        "play": ["M8.5 6.2v11.6a.8.8 0 0 0 1.2.7l9.4-5.8a.8.8 0 0 0 0-1.4L9.7 5.5a.8.8 0 0 0-1.2.7z", true],
        "close": ["M7 7l10 10 M17 7 7 17", false],
        "warning": ["M12 4.5 3.5 19h17z M12 10v4.2 M12 16.8v.2", false],
        "check": ["M5.5 12.5l4 4 9-9", false],
        "power": ["M12 4v8 M7.2 7.2a7 7 0 1 0 9.6 0", false],
        "monitor": ["M4 5.5h16v10.5H4z M9 20h6 M12 16v4", false],
        "audio": ["M5 9.5h3l4-3.5v12l-4-3.5H5z M15.5 9a4 4 0 0 1 0 6 M18 6.5a7.5 7.5 0 0 1 0 11", false],
        "keyboard": ["M3.5 7h17v10h-17z M7 10.5h.01 M10 10.5h.01 M13 10.5h.01 M16.5 10.5h.01 M8 13.8h8", false],
        "info": ["M12 4a8 8 0 1 1 0 16a8 8 0 1 1 0-16z M12 11v5 M12 8v.2", false],
        "chevron": ["M9.5 6.5 15 12l-5.5 5.5", false],
        "pause": ["M7 5.5h3.5v13H7z M13.5 5.5H17v13h-3.5z", true],
        "back": ["M19 12H5 M11 6l-6 6 6 6", false],
        "fullscreen": ["M4.5 9V4.5H9 M15 4.5h4.5V9 M19.5 15v4.5H15 M9 19.5H4.5V15", false]
    })
    readonly property var entry: paths[name] !== undefined ? paths[name] : ["", false]

    Shape {
        width: 24
        height: 24
        scale: root.size / 24
        transformOrigin: Item.TopLeft
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeColor: root.entry[1] ? "transparent" : root.color
            fillColor: root.entry[1] ? root.color : "transparent"
            strokeWidth: root.stroke
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: root.entry[0] }
        }
    }
}
