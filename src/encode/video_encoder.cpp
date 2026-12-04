// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "video_encoder.hpp"

#include "../common/util.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
}
#include <drm_fourcc.h>
#include <va/va.h>
#include <va/va_drmcommon.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ls {

namespace {

std::string averr(int e) {
    char b[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, b, sizeof b);
    return b;
}

const char* encoderFor(Codec c) {
    switch (c) {
    case Codec::H264: return "h264_vaapi";
    case Codec::Hevc: return "hevc_vaapi";
    case Codec::Av1: return "av1_vaapi";
    default: return nullptr;
    }
}

// Bits per pixel per frame for HEVC at each preset, from VMAF measurements on 1440p/120 PvP footage
// (distant nametags, fast camera). HEVC VBR at 1440p/120 measured: 26 Mbit/s -> VMAF 94.9 (worst frame 80.8,
// visibly smeared detail); 71 -> 98.6 (worst 90.5); 105 -> 99.0 (92.4); 159 -> 99.3 (95.0). VAAPI VBR lands ~10-15%
// under its target, which the table includes. Frame rate counts with exponent 0.75 above 60 FPS: consecutive frames
// differ less, but fine detail in motion still needs bits every frame.
double presetBpp(Preset p) {
    switch (p) {
        case Preset::Performance: return 0.134;
        case Preset::Maximum: return 0.43;
        default: return 0.215;  // Balanced, Custom
    }
}
double codecFactor(const char* codec) {
    if (std::strcmp(codec, "h264_vaapi") == 0) return 1.25;  // H.264 needs ~25% more for the same quality
    if (std::strcmp(codec, "av1_vaapi") == 0) return 0.85;
    return 1.0;
}

}  // namespace

int64_t VideoEncoder::presetBitrate(const char* codec, uint32_t w, uint32_t h, double fps, bool tenBit, Preset p) {
    double effFps = fps <= 60.0 ? fps : 60.0 * std::pow(fps / 60.0, 0.75);
    double bits = presetBpp(p) * codecFactor(codec) * w * h * effFps * (tenBit ? 1.1 : 1.0);
    return static_cast<int64_t>(std::clamp(bits, 4e6, 400e6));
}

// How hard the encoder works (VAAPI quality level). Drivers number these differently:
// - Mesa (AMD): bits 1-2 of the level select speed / balanced / quality / high quality. Measured at 1440p on an
//   RX 9060 XT: speed and balanced ~160 FPS, quality ~118 FPS, high quality ~49 FPS; balanced +0.2 and quality
//   +0.4 VMAF over speed.
// - Intel iHD: 1 (best) to 7 (fastest), 4 by default.
// The slower settings are used only where the encoder keeps up with the live frame rate with room to spare.
int VideoEncoder::encoderEffort() const {
    std::string vendor;
    if (device_) {
        auto* hw = reinterpret_cast<AVHWDeviceContext*>(device_->data);
        auto* va = static_cast<AVVAAPIDeviceContext*>(hw->hwctx);
        if (const char* v = vaQueryVendorString(va->display)) vendor = v;
    }
    const double pixelRate = double(cfg_.width) * cfg_.height * cfg_.fps;
    const bool roomForQuality = pixelRate <= 260e6;  // e.g. 1440p/60, 1080p/120; not 1440p/120
    if (vendor.find("Mesa") != std::string::npos) {
        switch (cfg_.preset) {
            case Preset::Performance: return 0;            // speed
            case Preset::Maximum: return roomForQuality ? 4 : 2;  // quality, else balanced
            default: return 2;                             // balanced
        }
    }
    if (vendor.find("Intel") != std::string::npos) {
        switch (cfg_.preset) {
            case Preset::Performance: return 7;
            case Preset::Maximum: return roomForQuality ? 2 : 4;
            default: return 4;
        }
    }
    return -1;  // driver default
}

VideoEncoder::~VideoEncoder() { close(); }

void VideoEncoder::close() {
    if (bsf_) av_bsf_free(&bsf_);
    extradata_.clear();
    headersFromStream_ = false;
    trackUpdated_ = false;
    if (ctx_) avcodec_free_context(&ctx_);
    if (frames_) av_buffer_unref(&frames_);
    if (device_) av_buffer_unref(&device_);
}

bool VideoEncoder::openCodec(const char* name, std::string& error) {
    const AVCodec* codec = avcodec_find_encoder_by_name(name);
    if (!codec) {
        error = std::string("FFmpeg was built without ") + name;
        return false;
    }
    AVCodecContext* c = avcodec_alloc_context3(codec);
    c->width = static_cast<int>(cfg_.width);
    c->height = static_cast<int>(cfg_.height);
    c->time_base = AVRational{1, 1000000};  // packets carry monotonic microseconds
    c->framerate = av_d2q(cfg_.fps, 1000000);
    c->pix_fmt = AV_PIX_FMT_VAAPI;
    c->sw_pix_fmt = tenBit_ ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12;
    c->hw_frames_ctx = av_buffer_ref(frames_);
    // One keyframe per second: a replay can start within one second of any requested point.
    c->gop_size = std::max(1, static_cast<int>(std::lround(cfg_.fps)));
    c->max_b_frames = 0;  // no reordering: lowest latency, dts == pts, exact keyframe cuts
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    c->color_range = AVCOL_RANGE_MPEG;
    c->chroma_sample_location = AVCHROMA_LOC_CENTER;
    if (cfg_.hdr) {
        c->color_primaries = AVCOL_PRI_BT2020;
        c->color_trc = AVCOL_TRC_SMPTE2084;
        c->colorspace = AVCOL_SPC_BT2020_NCL;
    } else {
        c->color_primaries = AVCOL_PRI_BT709;
        c->color_trc = AVCOL_TRC_BT709;
        c->colorspace = AVCOL_SPC_BT709;
    }
    int64_t br = cfg_.bitrate > 0 ? cfg_.bitrate : presetBitrate(name, cfg_.width, cfg_.height, cfg_.fps, tenBit_, cfg_.preset);
    c->bit_rate = br;
    c->rc_max_rate = cfg_.preset == Preset::Maximum ? br * 2 : br * 3 / 2;
    c->rc_buffer_size = static_cast<int>(std::min<int64_t>(br * 2, INT32_MAX));
    if (std::strcmp(name, "h264_vaapi") == 0) c->profile = AV_PROFILE_H264_HIGH;
    else if (std::strcmp(name, "hevc_vaapi") == 0) c->profile = tenBit_ ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
    else c->profile = AV_PROFILE_AV1_MAIN;
    av_opt_set(c->priv_data, "rc_mode", "VBR", 0);
    c->compression_level = encoderEffort();
    av_opt_set_int(c->priv_data, "async_depth", 4, 0);

    int rc = avcodec_open2(c, codec, nullptr);
    if (rc < 0) {
        error = std::string(name) + ": " + averr(rc);
        avcodec_free_context(&c);
        return false;
    }
    ctx_ = c;
    codecName_ = name;
    bitrate_ = br;
    // Hardware encoders write their own parameter sets into keyframes, and they need not match the global header
    // FFmpeg reports at open time (Mesa's VCN HEVC encoder differs: wrong SPS/PPS in the MP4 header => every frame
    // decodes with the wrong PPS). The file header is therefore taken from the first real keyframe.
    if (const AVBitStreamFilter* f = av_bsf_get_by_name("extract_extradata")) {
        if (av_bsf_alloc(f, &bsf_) == 0) {
            avcodec_parameters_from_context(bsf_->par_in, ctx_);
            bsf_->time_base_in = ctx_->time_base;
            if (av_bsf_init(bsf_) < 0) av_bsf_free(&bsf_);
        }
    }
    return true;
}

void VideoEncoder::captureStreamHeaders(const AVPacket* pkt) {
    if (!bsf_ || !(pkt->flags & AV_PKT_FLAG_KEY)) return;
    AVPacket* in = av_packet_clone(pkt);
    if (!in) return;
    if (av_bsf_send_packet(bsf_, in) == 0) {
        AVPacket* out = av_packet_alloc();
        while (av_bsf_receive_packet(bsf_, out) == 0) {
            size_t sz = 0;
            const uint8_t* d = av_packet_get_side_data(out, AV_PKT_DATA_NEW_EXTRADATA, &sz);
            if (d && sz && !headersFromStream_) {
                extradata_.assign(d, d + sz);
                headersFromStream_ = true;
                bool differs = !ctx_->extradata || static_cast<size_t>(ctx_->extradata_size) != sz ||
                               std::memcmp(ctx_->extradata, d, sz) != 0;
                trackUpdated_ = true;
                if (differs) LS_INFO("video: encoder's in-stream headers differ from its global header; using the in-stream ones");
            }
            av_packet_unref(out);
        }
        av_packet_free(&out);
    }
    av_packet_free(&in);
}

bool VideoEncoder::open(const VideoEncoderConfig& cfg, GpuConverter& gpu, std::string& error) {
    close();
    gpu.clearTargets();
    cfg_ = cfg;
    cfg_.width &= ~1u;
    cfg_.height &= ~1u;
    tenBit_ = cfg_.hdr;

    int rc = av_hwdevice_ctx_create(&device_, AV_HWDEVICE_TYPE_VAAPI, cfg_.renderNode.c_str(), nullptr, 0);
    if (rc < 0) {
        error = "VAAPI is not available on " + cfg_.renderNode + " (" + averr(rc) +
                "). AMD/Intel need the Mesa / intel-media VA driver installed.";
        return false;
    }
    frames_ = av_hwframe_ctx_alloc(device_);
    auto* fc = reinterpret_cast<AVHWFramesContext*>(frames_->data);
    fc->format = AV_PIX_FMT_VAAPI;
    fc->sw_format = tenBit_ ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12;
    fc->width = static_cast<int>(cfg_.width);
    fc->height = static_cast<int>(cfg_.height);
    fc->initial_pool_size = 16;  // fixed pool: every surface is exported to EGL exactly once
    rc = av_hwframe_ctx_init(frames_);
    if (rc < 0) {
        error = std::string("cannot allocate ") + (tenBit_ ? "P010" : "NV12") + " VA surfaces: " + averr(rc);
        return false;
    }

    std::vector<const char*> order;
    if (const char* forced = encoderFor(cfg_.codec)) {
        order.push_back(forced);
    } else if (cfg_.hdr) {
        order = {"hevc_vaapi", "av1_vaapi"};  // 10-bit HDR: HEVC Main10 is what HDR players expect
    } else {
        // SDR: H.264 plays everywhere a clip gets shared; above its level limits fall back to HEVC, then AV1.
        if (cfg_.width <= 4096 && cfg_.height <= 2304) order = {"h264_vaapi", "hevc_vaapi", "av1_vaapi"};
        else order = {"hevc_vaapi", "av1_vaapi", "h264_vaapi"};
    }
    std::string errs;
    for (const char* name : order) {
        std::string e;
        if (openCodec(name, e)) {
            LS_INFO("video: %s %ux%u @ %.3f fps, %s, %.1f Mbit/s VBR", name, cfg_.width, cfg_.height, cfg_.fps,
                    cfg_.hdr ? "10-bit HDR (BT.2020 PQ)" : "8-bit SDR (BT.709)", bitrate_ / 1e6);
            return true;
        }
        errs += (errs.empty() ? "" : "; ") + e;
    }
    error = "no hardware encoder accepted " + std::to_string(cfg_.width) + "x" + std::to_string(cfg_.height) +
            (cfg_.hdr ? " 10-bit" : "") + ": " + errs;
    return false;
}

bool VideoEncoder::registerSurface(GpuConverter& gpu, AVFrame* f, std::string& error) {
    auto surface = static_cast<VASurfaceID>(reinterpret_cast<uintptr_t>(f->data[3]));
    if (gpu.hasTarget(surface)) return true;
    auto* dc = reinterpret_cast<AVHWDeviceContext*>(device_->data);
    auto* va = static_cast<AVVAAPIDeviceContext*>(dc->hwctx);
    VADRMPRIMESurfaceDescriptor d{};
    VAStatus st = vaExportSurfaceHandle(va->display, surface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                                        VA_EXPORT_SURFACE_WRITE_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &d);
    if (st != VA_STATUS_SUCCESS) {
        error = std::string("vaExportSurfaceHandle: ") + vaErrorStr(st);
        return false;
    }
    bool ok = d.num_layers >= 2;
    SurfaceLayers L;
    if (ok) {
        auto fill = [&](SurfaceLayers::Layer& l, uint32_t layer, uint32_t w, uint32_t h) {
            uint32_t obj = d.layers[layer].object_index[0];
            l.fd = d.objects[obj].fd;
            l.modifier = d.objects[obj].drm_format_modifier;
            l.drmFormat = d.layers[layer].drm_format;
            l.offset = d.layers[layer].offset[0];
            l.pitch = d.layers[layer].pitch[0];
            l.width = w;
            l.height = h;
        };
        fill(L.y, 0, cfg_.width, cfg_.height);
        fill(L.uv, 1, (cfg_.width + 1) / 2, (cfg_.height + 1) / 2);
        ok = gpu.registerTarget(surface, L, error);
    } else {
        error = "VA driver exported an unexpected surface layout";
    }
    for (uint32_t i = 0; i < d.num_objects; ++i) ::close(d.objects[i].fd);  // EGL holds its own references
    return ok;
}

bool VideoEncoder::encode(GpuConverter& gpu, const KmsFrame& frame, const proto::OutputInfo& out, const ConvertParams& base,
                          int64_t ptsUs, std::vector<EncodedPacket>& outPackets, std::string& error) {
    AVFrame* f = av_frame_alloc();
    int rc = av_hwframe_get_buffer(frames_, f, 0);
    if (rc < 0) {
        av_frame_free(&f);
        error = "no free encoder surface: " + averr(rc);
        return false;
    }
    if (!registerSurface(gpu, f, error)) {
        av_frame_free(&f);
        return false;
    }
    ConvertParams p = base;
    p.outWidth = cfg_.width;
    p.outHeight = cfg_.height;
    p.outTenBit = tenBit_;
    auto surface = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(f->data[3]));
    if (!gpu.convert(frame, out, surface, p, error)) {
        av_frame_free(&f);
        return false;
    }
    f->pts = ptsUs;
    f->color_range = ctx_->color_range;
    f->color_primaries = ctx_->color_primaries;
    f->color_trc = ctx_->color_trc;
    f->colorspace = ctx_->colorspace;
    f->chroma_location = ctx_->chroma_sample_location;
    if (cfg_.hdr && cfg_.hdrMeta.present) {
        // Lets the encoder write mastering-display / content-light SEI so players tone map correctly.
        if (AVMasteringDisplayMetadata* m = av_mastering_display_metadata_create_side_data(f)) {
            for (int i = 0; i < 3; ++i) {
                m->display_primaries[i][0] = av_make_q(cfg_.hdrMeta.primaries_x[i], 50000);
                m->display_primaries[i][1] = av_make_q(cfg_.hdrMeta.primaries_y[i], 50000);
            }
            m->white_point[0] = av_make_q(cfg_.hdrMeta.white_x, 50000);
            m->white_point[1] = av_make_q(cfg_.hdrMeta.white_y, 50000);
            m->max_luminance = av_make_q(cfg_.hdrMeta.max_mastering_nits, 1);
            m->min_luminance = av_make_q(cfg_.hdrMeta.min_mastering, 10000);
            m->has_primaries = cfg_.hdrMeta.primaries_x[0] != 0;
            m->has_luminance = cfg_.hdrMeta.max_mastering_nits != 0;
        }
        if (cfg_.hdrMeta.max_cll || cfg_.hdrMeta.max_fall) {
            if (AVContentLightMetadata* l = av_content_light_metadata_create_side_data(f)) {
                l->MaxCLL = cfg_.hdrMeta.max_cll;
                l->MaxFALL = cfg_.hdrMeta.max_fall;
            }
        }
    }
    rc = avcodec_send_frame(ctx_, f);
    av_frame_free(&f);
    if (rc < 0 && rc != AVERROR(EAGAIN)) {
        error = "encoder rejected frame: " + averr(rc);
        return false;
    }
    receive(outPackets);
    return true;
}

void VideoEncoder::receive(std::vector<EncodedPacket>& outPackets) {
    for (;;) {
        AVPacket* pkt = av_packet_alloc();
        int rc = avcodec_receive_packet(ctx_, pkt);
        if (rc < 0) {
            av_packet_free(&pkt);
            return;
        }
        if (!headersFromStream_) captureStreamHeaders(pkt);
        EncodedPacket ep;
        ep.track = 0;
        ep.ptsUs = pkt->pts;
        ep.dtsUs = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
        ep.key = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
        ep.pkt = makePacketRef(pkt);
        outPackets.push_back(std::move(ep));
    }
}

bool VideoEncoder::flush(std::vector<EncodedPacket>& outPackets) {
    if (!ctx_) return false;
    avcodec_send_frame(ctx_, nullptr);
    receive(outPackets);
    return true;
}

TrackInfo VideoEncoder::track() const {
    TrackInfo t;
    t.video = true;
    t.title = "Video";
    AVCodecParameters* par = avcodec_parameters_alloc();
    avcodec_parameters_from_context(par, ctx_);
    if (!extradata_.empty()) {
        av_freep(&par->extradata);
        par->extradata = static_cast<uint8_t*>(av_mallocz(extradata_.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        std::memcpy(par->extradata, extradata_.data(), extradata_.size());
        par->extradata_size = static_cast<int>(extradata_.size());
    }
    if (cfg_.hdr && cfg_.hdrMeta.present) {
        // Container-level HDR description (mp4 mdcv/clli boxes, Matroska colour elements).
        if (AVPacketSideData* sd = av_packet_side_data_new(&par->coded_side_data, &par->nb_coded_side_data,
                                                           AV_PKT_DATA_MASTERING_DISPLAY_METADATA,
                                                           sizeof(AVMasteringDisplayMetadata), 0)) {
            auto* m = reinterpret_cast<AVMasteringDisplayMetadata*>(sd->data);
            *m = {};
            for (int i = 0; i < 3; ++i) {
                m->display_primaries[i][0] = av_make_q(cfg_.hdrMeta.primaries_x[i], 50000);
                m->display_primaries[i][1] = av_make_q(cfg_.hdrMeta.primaries_y[i], 50000);
            }
            m->white_point[0] = av_make_q(cfg_.hdrMeta.white_x, 50000);
            m->white_point[1] = av_make_q(cfg_.hdrMeta.white_y, 50000);
            m->max_luminance = av_make_q(cfg_.hdrMeta.max_mastering_nits, 1);
            m->min_luminance = av_make_q(cfg_.hdrMeta.min_mastering, 10000);
            m->has_primaries = cfg_.hdrMeta.primaries_x[0] != 0;
            m->has_luminance = cfg_.hdrMeta.max_mastering_nits != 0;
        }
        if (cfg_.hdrMeta.max_cll || cfg_.hdrMeta.max_fall) {
            if (AVPacketSideData* sd = av_packet_side_data_new(&par->coded_side_data, &par->nb_coded_side_data,
                                                               AV_PKT_DATA_CONTENT_LIGHT_LEVEL, sizeof(AVContentLightMetadata), 0)) {
                auto* l = reinterpret_cast<AVContentLightMetadata*>(sd->data);
                l->MaxCLL = cfg_.hdrMeta.max_cll;
                l->MaxFALL = cfg_.hdrMeta.max_fall;
            }
        }
    }
    t.params = std::shared_ptr<AVCodecParameters>(par, AvParamsDeleter{});
    return t;
}

const char* VideoEncoder::codecName() const { return codecName_.c_str(); }

std::vector<std::string> VideoEncoder::probeCodecs(const std::string& renderNode) {
    std::vector<std::string> out;
    AVBufferRef* dev = nullptr;
    if (av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_VAAPI, renderNode.c_str(), nullptr, 0) < 0) return out;
    for (bool ten : {false, true}) {
        AVBufferRef* fr = av_hwframe_ctx_alloc(dev);
        auto* fc = reinterpret_cast<AVHWFramesContext*>(fr->data);
        fc->format = AV_PIX_FMT_VAAPI;
        fc->sw_format = ten ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12;
        fc->width = 640;
        fc->height = 360;
        fc->initial_pool_size = 4;
        if (av_hwframe_ctx_init(fr) == 0) {
            for (const char* name : {"h264_vaapi", "hevc_vaapi", "av1_vaapi"}) {
                if (ten && std::strcmp(name, "h264_vaapi") == 0) continue;
                const AVCodec* codec = avcodec_find_encoder_by_name(name);
                if (!codec) continue;
                AVCodecContext* c = avcodec_alloc_context3(codec);
                c->width = 640;
                c->height = 360;
                c->time_base = AVRational{1, 60};
                c->pix_fmt = AV_PIX_FMT_VAAPI;
                c->hw_frames_ctx = av_buffer_ref(fr);
                if (ten) c->profile = std::strcmp(name, "hevc_vaapi") == 0 ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_AV1_MAIN;
                if (avcodec_open2(c, codec, nullptr) == 0) out.push_back(std::string(name) + (ten ? " 10-bit" : " 8-bit"));
                avcodec_free_context(&c);
            }
        }
        av_buffer_unref(&fr);
    }
    av_buffer_unref(&dev);
    return out;
}

}  // namespace ls
