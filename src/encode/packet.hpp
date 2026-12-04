// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — encoded packets and track descriptions shared by encoders, the replay ring and the muxer.
#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <cstdint>
#include <memory>
#include <string>

namespace ls {

struct AvPacketDeleter {
    void operator()(AVPacket* p) const { av_packet_free(&p); }
};
using PacketRef = std::shared_ptr<AVPacket>;

inline PacketRef makePacketRef(AVPacket* moved) { return PacketRef(moved, AvPacketDeleter{}); }

// Every packet in Lightstop carries pts/dts in microseconds of CLOCK_MONOTONIC.
struct EncodedPacket {
    int track = 0;      // 0 = video, 1.. = audio tracks
    int64_t ptsUs = 0;
    int64_t dtsUs = 0;
    bool key = false;
    PacketRef pkt;      // payload; its own pts/dts fields are ignored
    size_t size() const { return pkt ? static_cast<size_t>(pkt->size) : 0; }
};

struct AvParamsDeleter {
    void operator()(AVCodecParameters* p) const { avcodec_parameters_free(&p); }
};

struct TrackInfo {
    std::shared_ptr<AVCodecParameters> params;  // codec parameters incl. extradata and coded side data
    std::string title;                          // e.g. "Desktop audio"
    bool video = false;
};

}  // namespace ls
