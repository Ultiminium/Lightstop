// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — hardware video encoder (VAAPI through libavcodec).
//
// Owns a fixed pool of VA surfaces; for each frame the converter renders straight into one surface (zero copy),
// then the surface is submitted to the encoder. Codec choice, rate control and colour signalling are decided
// here from the capture's properties.
#pragma once

#include "../gpu/converter.hpp"
#include "packet.hpp"

#include <utility>
#include <string>
#include <vector>

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVBSFContext;
struct AVPacket;

namespace ls {

enum class Codec { Auto, H264, Hevc, Av1 };
// Quality presets. Bitrates and encoder effort were chosen by measuring VMAF on 1440p/120 game footage with fine
// detail in motion (see the audit log); Custom uses the user's bitrate with Balanced's encoder effort.
enum class Preset { Performance, Balanced, Maximum, Custom };

struct VideoEncoderConfig {
    std::string renderNode;
    uint32_t width = 0, height = 0;
    double fps = 60.0;
    Codec codec = Codec::Auto;
    bool hdr = false;            // 10-bit BT.2020 PQ output
    int64_t bitrate = 0;         // bits/s, 0 = from the preset, resolution, frame rate and codec
    Preset preset = Preset::Balanced;
    proto::HdrMetadata hdrMeta{};
};

class VideoEncoder {
public:
    ~VideoEncoder();
    bool open(const VideoEncoderConfig& cfg, GpuConverter& gpu, std::string& error);
    void close();

    // Renders the given output into a free surface via `gpu`, encodes it at ptsUs, appends finished packets.
    bool encode(GpuConverter& gpu, const KmsFrame& frame, const proto::OutputInfo& out, const ConvertParams& base,
                int64_t ptsUs, std::vector<EncodedPacket>& outPackets, std::string& error);
    bool flush(std::vector<EncodedPacket>& outPackets);

    TrackInfo track() const;
    // True once after the stream's real headers were captured: the track description must be refreshed.
    bool takeTrackUpdate() { return std::exchange(trackUpdated_, false); }
    const char* codecName() const;
    int64_t bitrate() const { return bitrate_; }
    bool tenBit() const { return tenBit_; }
    uint32_t width() const { return cfg_.width; }
    uint32_t height() const { return cfg_.height; }

    // Which of H.264/HEVC/AV1 this GPU can encode (8-bit / 10-bit), probed by opening the encoders.
    static std::vector<std::string> probeCodecs(const std::string& renderNode);
    // The bitrate a preset uses for this format (Custom: Balanced's).
    static int64_t presetBitrate(const char* codec, uint32_t w, uint32_t h, double fps, bool tenBit, Preset p);

private:
    bool openCodec(const char* name, std::string& error);
    int encoderEffort() const;
    bool registerSurface(GpuConverter& gpu, AVFrame* f, std::string& error);
    void receive(std::vector<EncodedPacket>& outPackets);
    void captureStreamHeaders(const AVPacket* pkt);

    VideoEncoderConfig cfg_;
    AVBufferRef* device_ = nullptr;
    AVBufferRef* frames_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    std::string codecName_;
    int64_t bitrate_ = 0;
    bool tenBit_ = false;
    AVBSFContext* bsf_ = nullptr;
    std::vector<uint8_t> extradata_;
    bool headersFromStream_ = false;
    bool trackUpdated_ = false;
};

}  // namespace ls
