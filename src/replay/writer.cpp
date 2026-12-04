// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "writer.hpp"

#include "../common/util.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

#include <sys/stat.h>

#include <cstdio>

namespace ls {

namespace {
std::string averr(int e) {
    char b[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, b, sizeof b);
    return b;
}
constexpr AVRational kUs{1, 1000000};
}  // namespace

FileWriter::~FileWriter() { abort(); }

void FileWriter::abort() {
    if (!fmt_) return;
    if (fmt_->pb) avio_closep(&fmt_->pb);
    avformat_free_context(fmt_);
    fmt_ = nullptr;
    if (!partialPath_.empty()) std::remove(partialPath_.c_str());
}

bool FileWriter::open(const std::string& path, const std::string& container, const std::vector<TrackInfo>& tracks,
                      std::string& error) {
    abort();
    finalPath_ = path;
    size_t slash = path.rfind('/');
    std::string dir = slash == std::string::npos ? "." : path.substr(0, slash);
    std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    partialPath_ = dir + "/." + base + ".partial";
    const bool mkv = container == "mkv";
    int rc = avformat_alloc_output_context2(&fmt_, nullptr, mkv ? "matroska" : "mp4", partialPath_.c_str());
    if (rc < 0 || !fmt_) {
        error = "cannot create " + container + " muxer: " + averr(rc);
        fmt_ = nullptr;
        return false;
    }
    bool firstAudio = true;
    for (const TrackInfo& t : tracks) {
        AVStream* st = avformat_new_stream(fmt_, nullptr);
        avcodec_parameters_copy(st->codecpar, t.params.get());
        st->time_base = t.video ? AVRational{1, 90000} : AVRational{1, t.params->sample_rate > 0 ? t.params->sample_rate : 48000};
        if (!mkv && st->codecpar->codec_id == AV_CODEC_ID_HEVC) st->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
        else st->codecpar->codec_tag = 0;
        if (!t.title.empty()) av_dict_set(&st->metadata, mkv ? "title" : "handler_name", t.title.c_str(), 0);
        if (t.video) st->disposition = AV_DISPOSITION_DEFAULT;
        else if (firstAudio) {
            st->disposition = AV_DISPOSITION_DEFAULT;
            firstAudio = false;
        }
    }
    av_dict_set(&fmt_->metadata, "encoder", "Lightstop", 0);
    rc = avio_open(&fmt_->pb, partialPath_.c_str(), AVIO_FLAG_WRITE);
    if (rc < 0) {
        error = "cannot write " + partialPath_ + ": " + averr(rc);
        avformat_free_context(fmt_);
        fmt_ = nullptr;
        return false;
    }
    lastDts_.assign(tracks.size(), INT64_MIN);
    t0_ = INT64_MIN;
    lastUs_ = INT64_MIN;
    headerWritten_ = false;
    sawKey_ = false;
    return true;
}

bool FileWriter::write(const EncodedPacket& p) {
    if (!fmt_ || p.track < 0 || p.track >= static_cast<int>(fmt_->nb_streams) || !p.pkt) return false;
    if (t0_ == INT64_MIN) {
        if (p.track != 0 || !p.key) return true;  // a file must start on a video keyframe
        t0_ = p.ptsUs;
    }
    if (p.ptsUs < t0_) return true;  // anything from before the first picture
    if (p.track == 0 && !sawKey_) {
        if (!p.key) return true;      // video must begin with the start keyframe itself
        sawKey_ = true;
    }
    if (!headerWritten_) {
        AVDictionary* opts = nullptr;
        // Fragmented MP4: playable even if Lightstop or the machine dies mid-recording; no rewrite pass at the
        // end, so finishing a long recording is instant.
        if (std::string(fmt_->oformat->name) == "mp4") av_dict_set(&opts, "movflags", "+frag_keyframe+empty_moov+default_base_moof", 0);
        int rc = avformat_write_header(fmt_, &opts);
        av_dict_free(&opts);
        if (rc < 0) {
            LS_ERROR("writer: header failed: %s", averr(rc).c_str());
            return false;
        }
        headerWritten_ = true;
    }
    AVStream* st = fmt_->streams[p.track];
    AVPacket* pkt = av_packet_clone(p.pkt.get());
    if (!pkt) return false;
    pkt->stream_index = p.track;
    pkt->pts = av_rescale_q(p.ptsUs - t0_, kUs, st->time_base);
    pkt->dts = av_rescale_q(p.dtsUs - t0_, kUs, st->time_base);
    pkt->duration = 0;
    int64_t& last = lastDts_[p.track];
    if (last != INT64_MIN && pkt->dts <= last) {  // rounding collisions at 120+ fps
        pkt->dts = last + 1;
        if (pkt->pts < pkt->dts) pkt->pts = pkt->dts;
    }
    last = pkt->dts;
    lastUs_ = std::max(lastUs_, p.ptsUs);
    int rc = av_interleaved_write_frame(fmt_, pkt);
    av_packet_free(&pkt);
    if (rc < 0) {
        LS_ERROR("writer: write failed: %s", averr(rc).c_str());
        return false;
    }
    return true;
}

int64_t FileWriter::bytesWritten() const { return fmt_ && fmt_->pb ? avio_tell(fmt_->pb) : 0; }

std::string FileWriter::finish(std::string& error) {
    if (!fmt_) {
        error = "nothing to finish";
        return {};
    }
    if (!headerWritten_) {
        error = "no video was captured";
        abort();
        return {};
    }
    int rc = av_write_trailer(fmt_);
    avio_closep(&fmt_->pb);
    avformat_free_context(fmt_);
    fmt_ = nullptr;
    if (rc < 0) {
        error = "finishing the file failed: " + averr(rc);
        std::remove(partialPath_.c_str());
        return {};
    }
    // Never overwrite: two saves in the same second get distinct names.
    std::string target = finalPath_;
    struct stat st{};
    for (int i = 2; stat(target.c_str(), &st) == 0 && i < 1000; ++i) {
        size_t dot = finalPath_.rfind('.');
        target = finalPath_.substr(0, dot) + " (" + std::to_string(i) + ")" + finalPath_.substr(dot);
    }
    if (std::rename(partialPath_.c_str(), target.c_str()) != 0) {
        error = "cannot rename " + partialPath_;
        return {};
    }
    partialPath_.clear();
    return target;
}

std::string FileWriter::writeSnapshot(const std::string& path, const std::string& container, const std::vector<TrackInfo>& tracks,
                                      const std::vector<EncodedPacket>& pkts, std::string& error) {
    FileWriter w;
    if (!w.open(path, container, tracks, error)) return {};
    // Set the start explicitly: audio that arrived just before the first keyframe but plays after it is kept.
    for (const auto& p : pkts)
        if (p.track == 0 && p.key) {
            w.setStart(p.ptsUs);
            break;
        }
    if (w.t0_ == INT64_MIN) {
        error = "the replay buffer holds no video yet";
        w.abort();
        return {};
    }
    for (const auto& p : pkts) {
        if (!w.write(p)) {
            error = "write error";
            w.abort();
            return {};
        }
    }
    return w.finish(error);
}

}  // namespace ls
