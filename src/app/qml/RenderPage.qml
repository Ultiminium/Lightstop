// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Lightstop

// After the fact: trim a clip, change its frame rate, add motion blur, rescale it, re-encode it.
Flickable {
    id: page
    contentHeight: col.implicitHeight + 64
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ScrollBar {}

    readonly property var info: Renderer.clip !== "" ? Renderer.probe(Renderer.clip) : ({})
    readonly property bool hasClip: (info.width || 0) > 0
    readonly property real srcFps: info.fps || 0
    readonly property real duration: info.duration || 0
    readonly property var codecs: Backend.devices.codecs || []

    // Choices (reset to "same as the clip" whenever another clip is picked).
    property var outFps: "same"
    property string interp: "motion"
    property real blur: 0  // percent of each frame's time
    property int blurSamples: 0
    property var size: "same"
    property string scaler: "lanczos"
    property string codec: "hevc"
    property bool gpu: codecs.some(c => c.startsWith(codec))
    property int quality: Renderer.qualitySteps(codec, gpu)[0].value
    property real start: 0
    property real end: 0

    readonly property real targetFps: outFps === "same" ? srcFps : Number(outFps)
    readonly property bool makesFrames: hasClip && (targetFps > srcFps + 0.01 || (blur > 0 && (blurSamples > 0 || srcFps < targetFps * 2 - 0.01)))

    Connections {
        target: Renderer
        function onClipChanged() { page.start = 0; page.end = 0; page.outFps = "same"; page.size = "same" }
        function onFinished(path, ok) { if (ok && !Renderer.copying) toast.show(qsTr("Rendered %1").arg(path.split("/").pop()), false) }
    }
    onCodecChanged: quality = Renderer.qualitySteps(codec, gpu)[0].value
    onGpuChanged: quality = Renderer.qualitySteps(codec, gpu)[0].value

    function fmtClock(s) {
        s = Math.max(0, s)
        const m = Math.floor(s / 60), sec = s - m * 60
        return m + ":" + (sec < 10 ? "0" : "") + sec.toFixed(1)
    }
    function parseClock(t) {
        const p = t.trim().split(":")
        let v = 0
        for (const x of p) { const n = Number(x); if (isNaN(n)) return NaN; v = v * 60 + n }
        return v
    }

    ClipModel { id: clips; folder: Backend.status.clipsDir || ""; limit: 60 }

    ColumnLayout {
        id: col
        x: 32
        y: 28
        width: Math.min(page.width - 64, 860)
        spacing: 26

        Text { text: qsTr("Render"); color: Theme.text; font.pixelSize: 26; font.weight: Font.Bold }

        SettingsCard {
            title: qsTr("Clip")
            iconName: "clips"
            SettingRow {
                label: page.hasClip ? qsTr("Clip") : qsTr("No clip chosen")
                note: page.hasClip ? qsTr("%1×%2  ·  %3 FPS  ·  %4%5").arg(page.info.width).arg(page.info.height)
                                     .arg(Math.round(page.srcFps * 100) / 100).arg(win.fmtTime(page.duration)).arg(page.info.hdr ? "  ·  HDR" : "") : ""
                iconSource: ""
                last: true
                Row {
                    spacing: 8
                    Choice {
                        visible: clips.count > 0 || Renderer.clip !== ""
                        value: Renderer.clip
                        options: {
                            const o = []
                            for (let i = 0; i < clips.count; ++i) o.push({ text: clips.nameAt(i), value: clips.pathAt(i) })
                            if (Renderer.clip !== "" && !o.some(x => x.value === Renderer.clip))
                                o.unshift({ text: Renderer.clip.split("/").pop().replace(/\.[^.]+$/, ""), value: Renderer.clip })
                            return o
                        }
                        onPicked: (v) => Renderer.clip = v
                    }
                    LButton { text: qsTr("Browse"); iconName: "folder"; onClicked: fileDlg.open() }
                }
            }
        }

        SettingsCard {
            visible: page.hasClip
            title: qsTr("Trim")
            iconName: "rename"
            SettingRow {
                label: qsTr("Start")
                Choice {
                    value: page.start
                    custom: true
                    min: 0
                    max: page.duration
                    unit: qsTr("sec")
                    options: [{ text: qsTr("Beginning"), value: 0 }]
                    onPicked: (v) => page.start = Math.min(v, page.end > 0 ? page.end - 0.1 : page.duration)
                }
            }
            SettingRow {
                label: qsTr("End")
                last: true
                Choice {
                    value: page.end
                    custom: true
                    min: 0
                    max: page.duration
                    unit: qsTr("sec")
                    options: [{ text: qsTr("End of clip"), value: 0 }]
                    onPicked: (v) => page.end = v > page.start ? v : 0
                }
            }
        }

        SettingsCard {
            visible: page.hasClip
            title: qsTr("Frame rate")
            iconName: "play"
            SettingRow {
                label: qsTr("Frame rate")
                Choice {
                    value: page.outFps
                    custom: true
                    unit: "FPS"
                    min: 1
                    max: 2000
                    options: [{ text: qsTr("Same (%1 FPS)").arg(Math.round(page.srcFps)), value: "same" }]
                             .concat([24, 30, 60, 120, 144, 240].filter(f => Math.abs(f - page.srcFps) > 0.5).map(f => ({ text: f + " FPS", value: f })))
                    onPicked: (v) => page.outFps = v
                }
            }
            SettingRow {
                label: qsTr("Motion blur")
                last: page.blur <= 0 && !page.makesFrames
                Choice {
                    value: page.blur
                    custom: true
                    unit: "%"
                    min: 0
                    max: 100
                    options: [{ text: qsTr("Off"), value: 0 }].concat([25, 50, 75, 100].map(p => ({ text: p + "%", value: p })))
                    onPicked: (v) => page.blur = v
                }
            }
            SettingRow {
                visible: page.blur > 0
                label: qsTr("Blur samples")
                last: !page.makesFrames
                Choice {
                    value: page.blurSamples
                    custom: true
                    integer: true
                    min: 2
                    max: 64
                    options: [{ text: qsTr("Automatic"), value: 0 }].concat([4, 8, 16, 32].map(n => ({ text: String(n), value: n })))
                    onPicked: (v) => page.blurSamples = v
                }
            }
            SettingRow {
                visible: page.makesFrames
                label: qsTr("New frames")
                last: true
                Choice {
                    value: page.interp
                    options: [{ text: qsTr("Motion interpolation"), value: "motion" }, { text: qsTr("Frame blending"), value: "blend" },
                              { text: qsTr("Duplicate frames"), value: "duplicate" }]
                    onPicked: (v) => page.interp = v
                }
            }
        }

        SettingsCard {
            visible: page.hasClip
            title: qsTr("Size")
            iconName: "monitor"
            SettingRow {
                label: qsTr("Resolution")
                last: page.size === "same"
                Choice {
                    value: page.size
                    custom: true
                    customKind: "size"
                    options: [{ text: qsTr("Same (%1×%2)").arg(page.info.width).arg(page.info.height), value: "same" }]
                             .concat([[3840, 2160], [2560, 1440], [1920, 1080], [1280, 720]].filter(r => r[0] !== page.info.width || r[1] !== page.info.height)
                                     .map(r => ({ text: r[0] + "×" + r[1], value: r[0] + "x" + r[1] })))
                    onPicked: (v) => page.size = v
                }
            }
            SettingRow {
                visible: page.size !== "same"
                label: qsTr("Scaling")
                last: true
                Choice {
                    value: page.scaler
                    options: [{ text: "Lanczos", value: "lanczos" }, { text: qsTr("Bicubic"), value: "bicubic" },
                              { text: qsTr("Spline"), value: "spline" }, { text: qsTr("Bilinear"), value: "bilinear" },
                              { text: qsTr("Nearest (pixel art)"), value: "nearest" }]
                             .concat(Renderer.caps.gpuScaling || page.gpu ? [{ text: qsTr("GPU"), value: "gpu" }] : [])
                    onPicked: (v) => page.scaler = v
                }
            }
        }

        SettingsCard {
            visible: page.hasClip
            title: qsTr("Output")
            iconName: "save"
            SettingRow {
                label: qsTr("Codec")
                Choice {
                    value: page.codec
                    options: (page.info.hdr ? [] : [{ text: "H.264", value: "h264" }]).concat([{ text: "HEVC", value: "hevc" }, { text: "AV1", value: "av1" }])
                    onPicked: (v) => page.codec = v
                }
            }
            SettingRow {
                label: qsTr("Encoder")
                Choice {
                    value: page.gpu
                    options: (page.codecs.some(c => c.startsWith(page.codec)) ? [{ text: qsTr("GPU"), value: true }] : [])
                             .concat([{ text: qsTr("CPU"), value: false }])
                    onPicked: (v) => page.gpu = v
                }
            }
            SettingRow {
                label: qsTr("Quality")
                last: true
                Choice {
                    value: page.quality
                    custom: true
                    integer: true
                    min: 0
                    max: 63
                    unit: page.gpu ? "QP" : "CRF"
                    options: Renderer.qualitySteps(page.codec, page.gpu)
                    onPicked: (v) => page.quality = v
                }
            }
        }

        // Start / progress / result.
        ColumnLayout {
            visible: page.hasClip
            Layout.fillWidth: true
            spacing: 10
            RowLayout {
                spacing: 10
                LButton {
                    visible: !Renderer.running
                    big: true
                    kind: "primary"
                    iconName: "render"
                    text: qsTr("Render")
                    enabled: Renderer.caps.ffmpeg === true
                    onClicked: {
                        const sz = page.size === "same" ? [0, 0] : String(page.size).split("x").map(Number)
                        Renderer.start({
                            input: Renderer.clip, duration: page.duration, start: page.start, end: page.end,
                            srcFps: page.srcFps, outFps: page.outFps === "same" ? 0 : Number(page.outFps),
                            srcW: page.info.width, srcH: page.info.height, outW: sz[0], outH: sz[1],
                            interp: page.interp, blur: page.blur / 100, blurSamples: page.blurSamples, scaler: page.scaler,
                            codec: page.info.hdr && page.codec === "h264" ? "hevc" : page.codec, gpu: page.gpu,
                            quality: page.quality, transfer: page.info.transfer || ""
                        })
                    }
                }
                LButton { visible: Renderer.running; big: true; kind: "danger"; iconName: "stop"; text: qsTr("Cancel"); onClicked: Renderer.cancel() }
                LButton { visible: !Renderer.running && Renderer.output !== ""; big: true; iconName: "play"; text: qsTr("Play"); onClicked: win.openViewer(Renderer.output) }
                LButton { visible: !Renderer.running && Renderer.output !== ""; big: true; kind: "ghost"; iconName: "reveal"; text: qsTr("Show in folder"); onClicked: Backend.showInFolder(Renderer.output) }
                Item { Layout.fillWidth: true }
            }
            ColumnLayout {
                visible: Renderer.running
                Layout.fillWidth: true
                spacing: 6
                Rectangle {
                    Layout.fillWidth: true
                    height: 6
                    radius: 3
                    color: Theme.surface3
                    Rectangle {
                        height: parent.height
                        radius: 3
                        color: Theme.accent
                        width: parent.width * Renderer.progress
                        Behavior on width { NumberAnimation { duration: 300 } }
                    }
                }
                Text {
                    color: Theme.textFaint
                    font.pixelSize: 12
                    text: Math.floor(Renderer.progress * 100) + "%" + (Renderer.secondsLeft > 0 ? "  ·  " + qsTr("%1 left").arg(win.fmtTime(Renderer.secondsLeft)) : "")
                }
            }
            Text {
                visible: Renderer.error !== "" && !Renderer.running
                text: Renderer.error
                color: Theme.red
                font.pixelSize: 13
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Text {
                visible: Renderer.caps.ffmpeg !== true
                text: qsTr("Rendering needs FFmpeg.")
                color: Theme.red
                font.pixelSize: 13
            }
        }
    }

    FileDialog {
        id: fileDlg
        title: qsTr("Choose a video")
        nameFilters: [qsTr("Videos (*.mp4 *.mkv *.mov *.webm)"), qsTr("All files (*)")]
        currentFolder: Backend.status.clipsDir ? "file://" + Backend.status.clipsDir : ""
        onAccepted: Renderer.clip = decodeURIComponent(selectedFile.toString().replace(/^file:\/\//, ""))
    }
}
