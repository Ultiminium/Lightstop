// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — writes encoded packets to MP4 / Matroska files.
//
// Used two ways: a one-shot save of a replay snapshot, and a live recording that is fed packets as they are
// encoded. Files are written under a hidden ".partial" name and renamed into place when complete, so a crash
// never leaves a truncated file that looks finished.
#pragma once

#include "../encode/packet.hpp"

#include <string>
#include <vector>

struct AVFormatContext;

namespace ls {

class FileWriter {
public:
    ~FileWriter();
    // container: "mp4" or "mkv". Timestamps are rebased so the first video keyframe is t=0.
    bool open(const std::string& path, const std::string& container, const std::vector<TrackInfo>& tracks,
              std::string& error);
    // Start time of the file (pts of its first video keyframe). Packets before it are dropped; without it, the
    // first video keyframe written becomes the start.
    void setStart(int64_t us) { t0_ = us; }
    bool write(const EncodedPacket& p);
    // Finishes the file and renames it into place. Returns the final path ("" on failure).
    std::string finish(std::string& error);
    void abort();
    bool isOpen() const { return fmt_ != nullptr; }
    int64_t durationUs() const { return lastUs_ > t0_ && t0_ != INT64_MIN ? lastUs_ - t0_ : 0; }
    int64_t bytesWritten() const;

    // Convenience: write a whole snapshot to `path`.
    static std::string writeSnapshot(const std::string& path, const std::string& container,
                                     const std::vector<TrackInfo>& tracks, const std::vector<EncodedPacket>& pkts,
                                     std::string& error);

private:
    AVFormatContext* fmt_ = nullptr;
    std::string finalPath_, partialPath_;
    std::vector<int64_t> lastDts_;
    int64_t t0_ = INT64_MIN;
    int64_t lastUs_ = INT64_MIN;
    bool headerWritten_ = false;
    bool sawKey_ = false;
};

}  // namespace ls
