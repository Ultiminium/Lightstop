// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — AAC encoder for one audio track, with clock alignment.
//
// Input arrives in PipeWire-sized chunks stamped with CLOCK_MONOTONIC capture times. The encoder keeps a
// continuous sample timeline locked to that clock: small drift between the audio device clock and the system
// clock is corrected by dropping or repeating single samples (inaudible), short gaps are filled with silence,
// long gaps (device suspended, stream re-linked) restart the timeline at the new capture time.
#pragma once

#include "packet.hpp"

#include <functional>
#include <string>
#include <vector>

struct AVCodecContext;
struct AVFrame;

namespace ls {

class AudioEncoder {
public:
    using Sink = std::function<void(EncodedPacket&&)>;

    ~AudioEncoder();
    bool open(int track, int bitrate, const std::string& title, Sink sink, std::string& error);
    void close();

    // Interleaved float32 stereo at 48 kHz.
    void push(const float* interleaved, int frames, int64_t captureUs);

    TrackInfo track() const;

private:
    void appendSamples(const float* interleaved, int frames);
    void appendSilence(int frames);
    void drain(bool padPartial);
    void flushEncoder();

    AVCodecContext* ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    int track_ = 1;
    std::string title_;
    Sink sink_;
    std::vector<float> left_, right_;   // pending planar samples
    int64_t pendingStart_ = 0;          // sample position (monotonic sample clock) of left_[0]
    int64_t nextPos_ = -1;              // sample position the next pushed sample should have
    int64_t pendingCorrection_ = 0;     // net samples inserted (+) / dropped (-) by drift correction, for diagnostics
};

}  // namespace ls
