// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Render jobs: the FFmpeg filter chains, and real renders of a generated clip through the same arguments the app
// uses (frame rate up/down with motion blur, rescaling, trimming, GPU and CPU encoders).
#include "../src/app/render.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>

#include <cmath>
#include <cstdio>

static int gChecks = 0, gFailures = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        ++gChecks;                                                                \
        if (!(c)) {                                                               \
            ++gFailures;                                                          \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);            \
        }                                                                         \
    } while (0)

namespace {

struct Probe { int w = 0, h = 0; double fps = 0; int frames = 0; QString codec, transfer; };

Probe probe(const QString& path) {
    QProcess p;
    p.start("ffprobe", {"-v", "error", "-count_frames", "-select_streams", "v:0", "-show_entries",
                        "stream=width,height,avg_frame_rate,nb_read_frames,codec_name,color_transfer", "-of", "json", path});
    p.waitForFinished(60000);
    QJsonObject s = QJsonDocument::fromJson(p.readAllStandardOutput()).object()["streams"].toArray()[0].toObject();
    Probe r;
    r.w = s["width"].toInt();
    r.h = s["height"].toInt();
    auto parts = s["avg_frame_rate"].toString().split('/');
    r.fps = parts.size() == 2 && parts[1].toDouble() > 0 ? parts[0].toDouble() / parts[1].toDouble() : 0;
    r.frames = s["nb_read_frames"].toString().toInt();
    r.codec = s["codec_name"].toString();
    r.transfer = s["color_transfer"].toString();
    return r;
}

bool run(const QStringList& args) {
    QProcess p;
    p.start("ffmpeg", args);
    if (!p.waitForFinished(300000)) return false;
    if (p.exitCode() != 0) std::printf("    ffmpeg: %s\n", p.readAllStandardError().trimmed().constData());
    return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

bool hasVaapi(const QString& enc) {
    QProcess p;
    p.start("ffmpeg", {"-hide_banner", "-v", "error", "-vaapi_device", "/dev/dri/renderD128", "-f", "lavfi", "-i",
                       "testsrc2=s=640x360:d=0.1", "-vf", "format=nv12,hwupload", "-c:v", enc, "-f", "null", "-"});
    return p.waitForFinished(20000) && p.exitCode() == 0;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    RenderOptions o;

    // ---- filter chains ----
    o.srcFps = 120;
    o.outFps = 60;
    o.gpu = false;
    o.blur = 0.5;
    CHECK(renderFilter(o).startsWith("fps=60,setparams=") && renderFilter(o).endsWith(",format=yuv420p"));  // half the shutter at 120 -> 60: one frame each, no blend
    o.blur = 1.0;
    CHECK(renderFilter(o).startsWith("tmix=frames=2,fps=60,setparams="));  // real frames, no interpolation needed
    o.srcFps = 60;
    CHECK(renderFilter(o).startsWith("minterpolate=fps=480:"));  // too few real frames: make 8 per output frame
    CHECK(renderFilter(o).contains("tmix=frames=8,fps=60"));
    o.interp = "blend";
    o.blurSamples = 4;
    o.blur = 0.5;
    CHECK(renderFilter(o).startsWith("framerate=fps=240,tmix=frames=2,fps=60,setparams="));
    o.blur = 0;
    o.outFps = 30;
    CHECK(renderFilter(o).startsWith("fps=30,setparams="));
    o.outFps = 0;
    o.srcW = 2560, o.srcH = 1440, o.outW = 1920, o.outH = 1080;
    o.scaler = "nearest";
    CHECK(renderFilter(o).startsWith("scale=1920:1080:flags=neighbor"));
    o.gpu = true;
    o.scaler = "gpu";
    CHECK(renderFilter(o).contains("scale_vaapi=w=1920:h=1080:mode=hq"));
    o.transfer = "smpte2084";
    CHECK(renderFilter(o).contains("color_trc=smpte2084") && renderFilter(o).contains("format=p010,hwupload"));
    o.codec = "h264";
    CHECK(renderArgs(o).contains("hevc_vaapi"));  // HDR is never rendered as H.264

    // ---- real renders ----
    QTemporaryDir dir;
    const QString src = dir.path() + "/src.mp4";
    CHECK(run({"-hide_banner", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=60:d=2", "-f", "lavfi", "-i",
               "sine=f=440:d=2", "-c:v", "libx264", "-preset", "ultrafast", "-c:a", "aac", "-shortest", src}));

    auto render = [&](RenderOptions r, const QString& name) {
        r.input = src;
        r.output = dir.path() + "/" + name;
        r.srcW = 640, r.srcH = 360, r.srcFps = 60;
        return run(renderArgs(r)) ? probe(r.output) : Probe{};
    };

    RenderOptions a;  // 60 -> 120 with motion interpolation, CPU HEVC
    a.outFps = 120;
    a.gpu = false;
    a.codec = "hevc";
    Probe pa = render(a, "a.mp4");
    CHECK(std::fabs(pa.fps - 120) < 0.5);
    CHECK(pa.frames >= 230 && pa.frames <= 242);
    CHECK(pa.codec == "hevc");

    RenderOptions b;  // 60 -> 30, 100% motion blur (makes frames), upscale 2x, trim 0.5..1.5 s, CPU H.264
    b.outFps = 30;
    b.blur = 1;
    b.outW = 1280, b.outH = 720;
    b.start = 0.5, b.end = 1.5;
    b.gpu = false;
    b.codec = "h264";
    Probe pb = render(b, "b.mp4");
    CHECK(pb.w == 1280 && pb.h == 720);
    CHECK(std::fabs(pb.fps - 30) < 0.5);
    CHECK(pb.frames >= 28 && pb.frames <= 32);

    RenderOptions c;  // AV1 on the CPU, aspect change pads instead of stretching
    c.gpu = false;
    c.codec = "av1";
    c.outW = 1000, c.outH = 1000;
    c.quality = 40;
    Probe pc = render(c, "c.mp4");
    CHECK(pc.codec == "av1" && pc.w == 1000 && pc.h == 1000);

    // Lossless trim (the player's "Save trim"): stream copy, keeps the container, ends where asked.
    const QString cut = dir.path() + "/cut.mp4";
    CHECK(run(trimCopyArgs(src, 0.5, 1.5, cut)));
    Probe pt = probe(cut);
    CHECK(pt.codec == "h264" && pt.w == 640);
    CHECK(pt.frames >= 55 && pt.frames <= 95);  // starts at the keyframe at or before 0.5 s

    if (hasVaapi("hevc_vaapi")) {
        RenderOptions d;  // GPU encode + GPU scaling
        d.gpu = true;
        d.codec = "hevc";
        d.scaler = "gpu";
        d.outW = 1920, d.outH = 1080;
        d.quality = 22;
        Probe pd = render(d, "d.mp4");
        CHECK(pd.codec == "hevc" && pd.w == 1920 && pd.h == 1080);
        CHECK(pd.frames >= 118 && pd.frames <= 122);
        // HDR (PQ) stays HDR: 10-bit HEVC with BT.2020 / PQ tags, here through motion blur.
        const QString hdrSrc = dir.path() + "/hdr.mp4";
        CHECK(run({"-hide_banner", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=60:d=1", "-pix_fmt", "yuv420p10le",
                   "-c:v", "libx265", "-preset", "ultrafast", "-x265-params", "log-level=error", "-color_primaries", "bt2020",
                   "-color_trc", "smpte2084", "-colorspace", "bt2020nc", hdrSrc}));
        RenderOptions e;
        e.input = hdrSrc;
        e.output = dir.path() + "/e.mp4";
        e.srcW = 640, e.srcH = 360, e.srcFps = 60, e.outFps = 30, e.blur = 0.5;
        e.gpu = true;
        e.codec = "h264";
        e.transfer = "smpte2084";
        CHECK(run(renderArgs(e)));
        Probe pe = probe(e.output);
        CHECK(pe.codec == "hevc" && pe.transfer == "smpte2084");
    } else {
        std::printf("  (no VAAPI HEVC encoder: GPU render skipped)\n");
    }

    std::printf("\n%d checks, %d failed\n", gChecks, gFailures);
    return gFailures ? 1 : 0;
}
