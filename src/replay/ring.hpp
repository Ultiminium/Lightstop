// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — instant-replay ring: the last N seconds of encoded audio/video packets, in RAM.
//
// Holding encoded packets (not frames) keeps a 2-minute 1440p120 replay around 400-700 MB. Trimming always cuts
// at a video keyframe so the oldest retained packet can start a decodable file.
#pragma once

#include "../encode/packet.hpp"

#include <deque>
#include <mutex>
#include <vector>

namespace ls {

class ReplayRing {
public:
    void configure(int64_t windowUs, size_t maxBytes);
    void push(EncodedPacket&& p);
    void clear();

    // Packets from the latest video keyframe at or before (newest - durationUs) up to now, in arrival order.
    // durationUs <= 0 means everything held.
    std::vector<EncodedPacket> snapshot(int64_t durationUs) const;
    // Packets from the most recent video keyframe onwards (to start a recording instantly).
    std::vector<EncodedPacket> fromLastKeyframe() const;

    int64_t heldUs() const;
    size_t bytes() const;

private:
    void trimLocked();

    mutable std::mutex m_;
    std::deque<EncodedPacket> q_;
    int64_t windowUs_ = 120'000'000;
    size_t maxBytes_ = size_t(2) << 30;
    size_t bytes_ = 0;
    int64_t newestVideoUs_ = INT64_MIN;
};

}  // namespace ls
