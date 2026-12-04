// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "audio_encoder.hpp"

#include "../audio/pw_capture.hpp"
#include "../common/util.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ls {

namespace {
// Monotonic microseconds <-> positions on a 48 kHz sample clock.
int64_t usToPos(int64_t us) { return us * kAudioRate / 1000000; }
int64_t posToUs(int64_t pos) { return pos * 1000000 / kAudioRate; }

constexpr int64_t kSlewThreshold = kAudioRate / 100;  // 10 ms of drift starts gentle correction
constexpr int64_t kResyncThreshold = kAudioRate / 8;  // 125 ms off: discontinuity, jump
constexpr int64_t kMaxSilenceFill = kAudioRate * 5;   // fill gaps up to 5 s with silence
}  // namespace

AudioEncoder::~AudioEncoder() { close(); }

void AudioEncoder::close() {
    if (ctx_) {
        drain(true);
        flushEncoder();
        avcodec_free_context(&ctx_);
    }
    if (frame_) av_frame_free(&frame_);
}

bool AudioEncoder::open(int track, int bitrate, const std::string& title, Sink sink, std::string& error) {
    close();
    track_ = track;
    title_ = title;
    sink_ = std::move(sink);
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) {
        error = "FFmpeg has no AAC encoder";
        return false;
    }
    ctx_ = avcodec_alloc_context3(codec);
    ctx_->sample_rate = kAudioRate;
    ctx_->sample_fmt = AV_SAMPLE_FMT_FLTP;
    av_channel_layout_default(&ctx_->ch_layout, kAudioChannels);
    ctx_->bit_rate = bitrate;
    ctx_->time_base = AVRational{1, kAudioRate};
    ctx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    int rc = avcodec_open2(ctx_, codec, nullptr);
    if (rc < 0) {
        error = "cannot open AAC encoder";
        avcodec_free_context(&ctx_);
        return false;
    }
    frame_ = av_frame_alloc();
    frame_->format = AV_SAMPLE_FMT_FLTP;
    frame_->nb_samples = ctx_->frame_size;
    av_channel_layout_copy(&frame_->ch_layout, &ctx_->ch_layout);
    frame_->sample_rate = kAudioRate;
    av_frame_get_buffer(frame_, 0);
    left_.clear();
    right_.clear();
    nextPos_ = -1;
    return true;
}

void AudioEncoder::appendSamples(const float* in, int frames) {
    size_t base = left_.size();
    left_.resize(base + frames);
    right_.resize(base + frames);
    for (int i = 0; i < frames; ++i) {
        left_[base + i] = in[i * 2];
        right_[base + i] = in[i * 2 + 1];
    }
}

void AudioEncoder::appendSilence(int frames) {
    left_.resize(left_.size() + frames, 0.0f);
    right_.resize(right_.size() + frames, 0.0f);
}

void AudioEncoder::push(const float* in, int frames, int64_t captureUs) {
    if (!ctx_ || frames <= 0) return;
    int64_t pos = usToPos(captureUs);
    if (nextPos_ < 0) {
        drain(false);
        left_.clear();
        right_.clear();
        pendingStart_ = pos;
        nextPos_ = pos;
    }
    int64_t drift = pos - nextPos_;  // >0: input is later than our timeline (we are behind), <0: ahead
    if (drift > kResyncThreshold) {
        if (drift <= kMaxSilenceFill) {
            appendSilence(static_cast<int>(drift));
            nextPos_ += drift;
        } else {
            // Long gap: encode what we have (last frame padded with silence) and restart the timeline at the new
            // position; the encoder itself keeps running, the packet timestamps simply jump.
            drain(true);
            left_.clear();
            right_.clear();
            pendingStart_ = pos;
            nextPos_ = pos;
        }
        drift = 0;
    } else if (drift < -kResyncThreshold) {
        // Input jumped backwards (device clock reset): drop the overlapping part.
        int64_t skip = std::min<int64_t>(-drift, frames);
        in += skip * 2;
        frames -= static_cast<int>(skip);
        if (frames <= 0) return;
        drift = 0;
    }
    if (drift > kSlewThreshold || (drift < -kSlewThreshold && frames > 1)) {
        // Correct by up to 1% of the chunk (at least one sample), spread evenly through it: inaudible, and faster
        // than any real device clock drifts.
        int64_t want = (drift > 0 ? drift : -drift) - kSlewThreshold / 2;
        int k = static_cast<int>(std::clamp<int64_t>(want, 1, std::max(1, frames / 100)));
        std::vector<float> adj;
        adj.reserve((frames + k) * 2);
        int every = frames / k;
        for (int i = 0; i < frames; ++i) {
            bool mark = (i % every) == every / 2 && (i / every) < k;
            if (mark && drift < 0) continue;            // ahead: drop this sample
            adj.push_back(in[i * 2]);
            adj.push_back(in[i * 2 + 1]);
            if (mark && drift > 0) {                    // behind: repeat this sample
                adj.push_back(in[i * 2]);
                adj.push_back(in[i * 2 + 1]);
            }
        }
        int n = static_cast<int>(adj.size() / 2);
        appendSamples(adj.data(), n);
        // The timeline advances by the n samples emitted for `frames` of input; the difference is the correction.
        nextPos_ += n;
        pendingCorrection_ += n - frames;
        drain(false);
        return;
    }
    appendSamples(in, frames);
    nextPos_ += frames;
    drain(false);
}

void AudioEncoder::drain(bool final) {
    if (!ctx_ || !frame_) return;
    const int fs = ctx_->frame_size;
    size_t used = 0;
    while (left_.size() - used >= static_cast<size_t>(fs) || (final && left_.size() > used)) {
        int n = static_cast<int>(std::min<size_t>(fs, left_.size() - used));
        av_frame_make_writable(frame_);
        auto* l = reinterpret_cast<float*>(frame_->data[0]);
        auto* r = reinterpret_cast<float*>(frame_->data[1]);
        std::memcpy(l, left_.data() + used, n * sizeof(float));
        std::memcpy(r, right_.data() + used, n * sizeof(float));
        if (n < fs) {
            std::memset(l + n, 0, (fs - n) * sizeof(float));
            std::memset(r + n, 0, (fs - n) * sizeof(float));
        }
        frame_->nb_samples = fs;
        frame_->pts = pendingStart_ + static_cast<int64_t>(used);
        used += n;
        if (avcodec_send_frame(ctx_, frame_) < 0) break;
        for (;;) {
            AVPacket* pkt = av_packet_alloc();
            if (avcodec_receive_packet(ctx_, pkt) < 0) {
                av_packet_free(&pkt);
                break;
            }
            EncodedPacket ep;
            ep.track = track_;
            ep.ptsUs = posToUs(pkt->pts);
            ep.dtsUs = posToUs(pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts);
            ep.key = true;
            ep.pkt = makePacketRef(pkt);
            if (sink_) sink_(std::move(ep));
        }
    }
    if (used) {
        left_.erase(left_.begin(), left_.begin() + static_cast<long>(used));
        right_.erase(right_.begin(), right_.begin() + static_cast<long>(used));
        pendingStart_ += static_cast<int64_t>(used);
    }
}

void AudioEncoder::flushEncoder() {
    // Only at shutdown: an AAC encoder cannot be reused after draining.
    avcodec_send_frame(ctx_, nullptr);
    for (;;) {
        AVPacket* pkt = av_packet_alloc();
        if (avcodec_receive_packet(ctx_, pkt) < 0) {
            av_packet_free(&pkt);
            break;
        }
        EncodedPacket ep;
        ep.track = track_;
        ep.ptsUs = posToUs(pkt->pts);
        ep.dtsUs = posToUs(pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts);
        ep.key = true;
        ep.pkt = makePacketRef(pkt);
        if (sink_) sink_(std::move(ep));
    }
}

TrackInfo AudioEncoder::track() const {
    TrackInfo t;
    t.video = false;
    t.title = title_;
    AVCodecParameters* par = avcodec_parameters_alloc();
    avcodec_parameters_from_context(par, ctx_);
    t.params = std::shared_ptr<AVCodecParameters>(par, AvParamsDeleter{});
    return t;
}

}  // namespace ls
