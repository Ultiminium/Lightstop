// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Lightstop

Flickable {
    id: page
    contentHeight: col.implicitHeight + 64
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}

    readonly property var s: Backend.settings
    readonly property var st: Backend.status
    readonly property var dev: Backend.devices
    function set(k, v) { Backend.setSetting(k, v) }

    // The monitor the settings apply to: the chosen one, else the one being captured, else the first.
    readonly property var monitor: {
        const mons = dev.monitors || []
        for (const m of mons) if (m.name === s.monitor) return m
        for (const m of mons) if (m.name === st.monitor) return m
        return mons.length ? mons[0] : null
    }
    readonly property int nativeW: monitor ? monitor.width : (st.width || 0)
    readonly property int nativeH: monitor ? monitor.height : (st.height || 0)
    readonly property real nativeHz: monitor ? monitor.refresh : (st.fps || 0)
    readonly property var codecs: dev.codecs || []
    function hasCodec(prefix) { return codecs.some(c => c.startsWith(prefix)) }
    readonly property bool custom: s.preset === "custom"
    readonly property bool appsMode: s.capture === "apps"
    readonly property var wins: Backend.windows
    // Chosen apps first (in their order), then the other apps with open windows.
    readonly property var appRows: {
        const rows = []
        const open = (wins.apps || []).map(a => a.id)
        for (const a of (s.apps || [])) {
            const info = Backend.appInfo(a.id)
            rows.push({ id: a.id, name: info.name, icon: info.icon || "image://appicon/application-x-executable", open: open.includes(a.id), video: true, audio: a.audio === true })
        }
        for (const a of (wins.apps || [])) {
            if (a.id === "io.github.ultiminium.Lightstop" || rows.some(r => r.id === a.id)) continue
            const info = Backend.appInfo(a.id)
            rows.push({ id: a.id, name: info.name, icon: info.icon || "image://appicon/application-x-executable", open: true, video: false, audio: false })
        }
        return rows
    }
    function setApp(id, video, audio) {
        const apps = (s.apps || []).map(a => ({ id: a.id, audio: a.audio }))
        const i = apps.findIndex(a => a.id === id)
        if (!video) { if (i >= 0) apps.splice(i, 1) }
        else if (i >= 0) apps[i].audio = audio
        else apps.push({ id: id, audio: audio })
        set("apps", apps)
    }
    Timer {
        interval: 2000
        repeat: true
        triggeredOnStart: true
        running: page.visible && page.appsMode && Backend.connected
        onTriggered: Backend.refreshWindows()
    }
    // Rough size of the replay in memory at the current quality (VBR peaks included).
    readonly property real replayMbEstimate: ((st.bitrateMbps || 25) + 0.4) * (s.replay_seconds || 120) / 8 * 1.3

    ColumnLayout {
        id: col
        x: 32
        y: 28
        width: Math.min(page.width - 64, 860)
        spacing: 26

        Text { text: qsTr("Settings"); color: Theme.text; font.pixelSize: 26; font.weight: Font.Bold }

        SettingsCard {
            title: qsTr("Capture")
            iconName: "clips"
            SettingRow {
                label: qsTr("Record")
                note: page.appsMode && page.wins.supported === false ? qsTr("Recording specific apps needs KDE Plasma.") : ""
                last: !page.appsMode || page.appRows.length === 0
                Choice {
                    value: page.s.capture
                    options: [{ text: qsTr("Entire screen"), value: "screen" }, { text: qsTr("Specific apps"), value: "apps" }]
                    onPicked: (v) => { page.set("capture", v); if (v === "apps") Backend.refreshWindows() }
                }
            }
            Repeater {
                model: page.appsMode ? page.appRows : []
                SettingRow {
                    label: modelData.name
                    note: modelData.open ? "" : qsTr("Not open")
                    iconSource: modelData.icon
                    last: index === page.appRows.length - 1
                    Row {
                        spacing: 20
                        Row {
                            spacing: 8
                            Text { text: qsTr("Video"); color: Theme.textDim; font.pixelSize: 13; anchors.verticalCenter: parent.verticalCenter }
                            LSwitch { checked: modelData.video; onToggled: page.setApp(modelData.id, checked, checked) }
                        }
                        Row {
                            spacing: 8
                            opacity: modelData.video ? 1 : 0.4
                            Text { text: qsTr("Audio"); color: Theme.textDim; font.pixelSize: 13; anchors.verticalCenter: parent.verticalCenter }
                            LSwitch { enabled: modelData.video; checked: modelData.audio; onToggled: page.setApp(modelData.id, true, checked) }
                        }
                    }
                }
            }
        }

        SettingsCard {
            title: qsTr("Video")
            iconName: "monitor"
            note: qsTr("Changes here clear the instant replay.")
            SettingRow {
                label: qsTr("Quality")
                Choice {
                    value: page.s.preset
                    options: [{ text: qsTr("Performance"), value: "performance" }, { text: qsTr("Balanced"), value: "balanced" },
                              { text: qsTr("Maximum"), value: "maximum" }, { text: qsTr("Custom"), value: "custom" }]
                    onPicked: (v) => page.set("preset", v)
                }
            }
            SettingRow {
                visible: page.custom
                label: qsTr("Resolution")
                Choice {
                    value: page.s.resolution
                    custom: true
                    customKind: "size"
                    options: {
                        const o = [{ text: qsTr("Native (%1×%2)").arg(page.nativeW).arg(page.nativeH), value: "native" }]
                        for (const r of [[3840, 2160], [2560, 1440], [1920, 1080], [1600, 900], [1280, 720]])
                            if (r[1] < page.nativeH) o.push({ text: r[0] + "×" + r[1], value: r[0] + "x" + r[1] })
                        return o
                    }
                    onPicked: (v) => page.set("resolution", v)
                }
            }
            SettingRow {
                visible: page.custom
                label: qsTr("Frame rate")
                note: page.s.fps !== "native" && page.nativeHz > 0 && Number(page.s.fps) > page.nativeHz + 0.5
                      ? qsTr("Your screen runs at %1 Hz, so this records at %1 FPS.").arg(Math.round(page.nativeHz)) : ""
                Choice {
                    value: page.s.fps
                    custom: true
                    unit: "FPS"
                    min: 1
                    max: 1000
                    options: {
                        const o = [{ text: qsTr("Native (%1 FPS)").arg(Math.round(page.nativeHz)), value: "native" }]
                        for (const f of [240, 165, 144, 120, 60, 30])
                            if (f < page.nativeHz - 0.5) o.push({ text: f + " FPS", value: f })
                        return o
                    }
                    onPicked: (v) => page.set("fps", v)
                }
            }
            SettingRow {
                visible: page.custom
                label: qsTr("Bitrate")
                Choice {
                    value: page.s.bitrate_mbps
                    custom: true
                    unit: "Mbit/s"
                    min: 0.1
                    max: 4000
                    options: [{ text: qsTr("Automatic"), value: 0 }].concat([20, 50, 80, 120, 200].map(v => ({ text: v + " Mbit/s", value: v })))
                    onPicked: (v) => page.set("bitrate_mbps", v)
                }
            }
            SettingRow {
                label: qsTr("Screen")
                visible: (page.dev.monitors || []).length > 1
                Choice {
                    value: page.s.monitor
                    options: [{ text: qsTr("Largest"), value: "auto" }].concat((page.dev.monitors || []).map(m =>
                        ({ text: m.name + "  " + m.width + "×" + m.height + " " + Math.round(m.refresh) + " Hz", value: m.name })))
                    onPicked: (v) => page.set("monitor", v)
                }
            }
            SettingRow {
                label: qsTr("Codec")
                Choice {
                    value: page.s.codec
                    options: {
                        const o = [{ text: qsTr("Automatic"), value: "auto" }]
                        if (page.hasCodec("h264")) o.push({ text: "H.264", value: "h264" })
                        if (page.hasCodec("hevc")) o.push({ text: "HEVC", value: "hevc" })
                        if (page.hasCodec("av1")) o.push({ text: "AV1", value: "av1" })
                        return o
                    }
                    onPicked: (v) => page.set("codec", v)
                }
            }
            SettingRow {
                label: qsTr("HDR")
                Choice {
                    value: page.s.hdr
                    options: [{ text: qsTr("Automatic"), value: "auto" }, { text: qsTr("On"), value: "on" }, { text: qsTr("Off"), value: "off" }]
                    onPicked: (v) => page.set("hdr", v)
                }
            }
            SettingRow {
                label: qsTr("File type")
                Choice {
                    value: page.s.container
                    options: [{ text: "MP4", value: "mp4" }, { text: "MKV", value: "mkv" }]
                    onPicked: (v) => page.set("container", v)
                }
            }
            SettingRow {
                label: qsTr("Mouse pointer")
                last: true
                LSwitch { checked: page.s.cursor === true; onToggled: page.set("cursor", checked) }
            }
        }

        SettingsCard {
            title: qsTr("Instant replay")
            iconName: "save"
            SettingRow {
                label: qsTr("Length")
                Choice {
                    value: page.s.replay_seconds
                    custom: true
                    unit: qsTr("sec")
                    integer: true
                    min: 1
                    max: 86400
                    options: [15, 30, 60, 120, 180, 300, 600, 900, 1200].map(v => ({ text: win.fmtLength(v), value: v }))
                    onPicked: (v) => page.set("replay_seconds", v)
                }
            }
            SettingRow {
                label: qsTr("Memory limit")
                note: page.s.replay_max_mb > 0 && page.replayMbEstimate > page.s.replay_max_mb
                      ? qsTr("Too small for this length. The replay will be shorter.") : ""
                last: true
                Choice {
                    value: page.s.replay_max_mb
                    custom: true
                    unit: "MB"
                    integer: true
                    min: 16
                    max: 16777216
                    options: [{ text: qsTr("Automatic"), value: 0 }]
                             .concat([1024, 2048, 4096, 8192, 16384].map(v => ({ text: (v / 1024) + " GB", value: v })))
                             .concat([{ text: qsTr("No limit"), value: -1 }])
                    onPicked: (v) => page.set("replay_max_mb", v)
                }
            }
        }

        SettingsCard {
            title: qsTr("Audio")
            iconName: "audio"
            SettingRow {
                visible: !page.appsMode
                label: qsTr("Desktop audio")
                LSwitch { checked: page.s.desktop_audio === true; onToggled: page.set("desktop_audio", checked) }
            }
            SettingRow {
                label: qsTr("Output device")
                visible: !page.appsMode && page.s.desktop_audio === true
                Choice {
                    value: page.s.desktop_audio_device
                    options: [{ text: qsTr("Default"), value: "" }].concat((page.dev.audio || []).filter(a => a.output).map(a => ({ text: a.description, value: a.name })))
                    onPicked: (v) => page.set("desktop_audio_device", v)
                }
            }
            SettingRow {
                label: qsTr("Microphone")
                LSwitch { checked: page.s.microphone === true; onToggled: page.set("microphone", checked) }
            }
            SettingRow {
                label: qsTr("Microphone device")
                visible: page.s.microphone === true
                Choice {
                    value: page.s.microphone_device
                    options: [{ text: qsTr("Default"), value: "" }].concat((page.dev.audio || []).filter(a => !a.output).map(a => ({ text: a.description, value: a.name })))
                    onPicked: (v) => page.set("microphone_device", v)
                }
            }
            SettingRow {
                label: qsTr("Audio bitrate")
                last: true
                Choice {
                    value: page.s.audio_bitrate_kbps
                    custom: true
                    unit: "kbit/s"
                    integer: true
                    min: 32
                    max: 512
                    options: [128, 160, 192, 256, 320].map(v => ({ text: v + " kbit/s", value: v }))
                    onPicked: (v) => page.set("audio_bitrate_kbps", v)
                }
            }
        }

        SettingsCard {
            title: qsTr("Hotkeys")
            iconName: "keyboard"
            note: page.st.hotkeyBackend === "none" ? qsTr("This desktop doesn't support app hotkeys. Bind these commands in its keyboard settings: lightstop save, lightstop record, lightstop replay.") : ""
            Repeater {
                model: [
                    { id: "save-replay", label: qsTr("Save replay") },
                    { id: "toggle-recording", label: qsTr("Start/stop recording") },
                    { id: "toggle-replay", label: qsTr("Instant replay on/off") }
                ]
                SettingRow {
                    label: modelData.label
                    last: index === 2 && page.st.hotkeyBackend !== "portal"
                    KeyRecorder {
                        visible: page.st.hotkeysEditable === true
                        hotkeyId: modelData.id
                        keys: (page.st.hotkeys || {})[modelData.id] || ""
                        problem: (page.st.hotkeyProblems || {})[modelData.id] || ""
                    }
                    KeyCaps {
                        visible: page.st.hotkeysEditable !== true && ((page.st.hotkeys || {})[modelData.id] || "") !== ""
                        keys: (page.st.hotkeys || {})[modelData.id] || ""
                    }
                }
            }
            SettingRow {
                visible: page.st.hotkeyBackend === "portal"
                label: qsTr("Change hotkeys")
                last: true
                LButton { text: qsTr("Open"); onClicked: Backend.configureHotkeys() }
            }
        }

        SettingsCard {
            title: qsTr("Clips")
            iconName: "folder"
            SettingRow {
                label: qsTr("Folder")
                note: page.st.clipsDir || ""
                last: true
                Row {
                    spacing: 8
                    LButton { text: qsTr("Change"); onClicked: folderDlg.open() }
                    LButton { kind: "ghost"; text: qsTr("Reset"); visible: (page.s.clips_dir || "") !== ""; onClicked: page.set("clips_dir", "") }
                }
            }
        }

        SettingsCard {
            title: qsTr("General")
            iconName: "settings"
            SettingRow {
                label: qsTr("Start on login")
                LSwitch { checked: Backend.autostart; onToggled: Backend.autostart = checked }
            }
            SettingRow {
                label: qsTr("Tray icon")
                LSwitch { checked: page.s.tray === true; onToggled: page.set("tray", checked) }
            }
            SettingRow {
                label: qsTr("Notifications")
                last: true
                LSwitch { checked: page.s.notifications === true; onToggled: page.set("notifications", checked) }
            }
        }

        SettingsCard {
            title: qsTr("About")
            iconName: "info"
            SettingRow {
                label: qsTr("Lightstop %1").arg(Backend.version)
                last: true
                Row {
                    spacing: 8
                    LButton { text: qsTr("Check setup"); onClicked: checks.run() }
                    LButton { kind: "ghost"; text: qsTr("Quit"); onClicked: Backend.quitLightstop() }
                }
            }
        }
    }

    FolderDialog {
        id: folderDlg
        title: qsTr("Clips folder")
        currentFolder: page.st.clipsDir ? "file://" + page.st.clipsDir : ""
        onAccepted: page.set("clips_dir", decodeURIComponent(selectedFolder.toString().replace(/^file:\/\//, "")))
    }
    ChecksDialog { id: checks }
}
