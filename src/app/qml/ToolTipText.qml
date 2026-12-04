// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls

ToolTip {
    id: tt
    visible: parent && parent.hovered !== undefined ? parent.hovered : false
    delay: 500
    contentItem: Text { text: tt.text; color: Theme.text; font.pixelSize: 12 }
    background: Rectangle { color: Theme.surface3; border.color: Theme.borderStrong; radius: 6 }
}
