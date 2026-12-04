// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "ring.hpp"

namespace ls {

void ReplayRing::configure(int64_t windowUs, size_t maxBytes) {
    std::lock_guard lk(m_);
    windowUs_ = windowUs;
    maxBytes_ = maxBytes;
    trimLocked();
}

void ReplayRing::clear() {
    std::lock_guard lk(m_);
    q_.clear();
    bytes_ = 0;
    newestVideoUs_ = INT64_MIN;
}

void ReplayRing::push(EncodedPacket&& p) {
    std::lock_guard lk(m_);
    bool trimNow = false;
    if (p.track == 0) {
        newestVideoUs_ = std::max(newestVideoUs_, p.ptsUs);
        trimNow = p.key;  // trimming can only advance to a keyframe; checking on keyframes is enough
    }
    bytes_ += p.size();
    q_.push_back(std::move(p));
    if (trimNow || bytes_ > maxBytes_) trimLocked();
}

void ReplayRing::trimLocked() {
    if (q_.empty() || newestVideoUs_ == INT64_MIN) return;
    const int64_t cutoff = newestVideoUs_ - windowUs_;
    // Cut at the newest keyframe at/before the cutoff; while over the byte budget, additionally drop whole GOPs
    // from the front (cut at the next keyframe), always keeping at least one GOP.
    for (;;) {
        size_t cut = 0;
        bool overBudget = bytes_ > maxBytes_;
        size_t keyframesSeen = 0;
        for (size_t i = 0; i < q_.size(); ++i) {
            const EncodedPacket& p = q_[i];
            if (p.track != 0 || !p.key) continue;
            ++keyframesSeen;
            if (p.ptsUs <= cutoff) {
                cut = i;
                continue;
            }
            if (!overBudget) break;
            if (keyframesSeen >= 2) {  // over budget: drop the oldest GOP, i.e. cut at the second keyframe
                cut = std::max(cut, i);
                break;
            }
        }
        if (cut == 0) break;
        for (size_t i = 0; i < cut; ++i) {
            bytes_ -= q_.front().size();
            q_.pop_front();
        }
        if (bytes_ <= maxBytes_) break;
    }
    // Drop audio well before the first retained keyframe: no saved file can ever start that early.
    int64_t firstKeyUs = INT64_MIN;
    for (const auto& p : q_)
        if (p.track == 0 && p.key) {
            firstKeyUs = p.ptsUs;
            break;
        }
    while (firstKeyUs != INT64_MIN && !q_.empty() && q_.front().track != 0 && q_.front().ptsUs < firstKeyUs - 200000) {
        bytes_ -= q_.front().size();
        q_.pop_front();
    }
}

std::vector<EncodedPacket> ReplayRing::snapshot(int64_t durationUs) const {
    std::lock_guard lk(m_);
    std::vector<EncodedPacket> out;
    if (q_.empty()) return out;
    size_t start = q_.size();
    const int64_t want = durationUs > 0 ? newestVideoUs_ - durationUs : INT64_MIN;
    // Latest keyframe at/before `want`; if none, the earliest keyframe.
    size_t firstKey = q_.size();
    for (size_t i = 0; i < q_.size(); ++i) {
        const EncodedPacket& p = q_[i];
        if (p.track != 0 || !p.key) continue;
        if (firstKey == q_.size()) firstKey = i;
        if (p.ptsUs <= want) start = i;
        else break;
    }
    if (start == q_.size()) start = firstKey;
    if (start == q_.size()) return out;
    // Audio that plays after the keyframe can arrive before it (the video encoder pipeline is ~30 ms deeper than
    // audio's), interleaved with older video. Take every packet from up to 200 ms back; the writer drops anything
    // that starts before the keyframe.
    const int64_t t0 = q_[start].ptsUs;
    size_t s = start;
    while (s > 0 && q_[s - 1].ptsUs >= t0 - 200000) --s;
    out.assign(q_.begin() + static_cast<long>(s), q_.end());
    return out;
}

std::vector<EncodedPacket> ReplayRing::fromLastKeyframe() const {
    std::lock_guard lk(m_);
    std::vector<EncodedPacket> out;
    for (size_t i = q_.size(); i-- > 0;) {
        if (q_[i].track == 0 && q_[i].key) {
            size_t s = i;
            const int64_t t0 = q_[i].ptsUs;
            while (s > 0 && q_[s - 1].ptsUs >= t0 - 200000) --s;
            out.assign(q_.begin() + static_cast<long>(s), q_.end());
            break;
        }
    }
    return out;
}

int64_t ReplayRing::heldUs() const {
    std::lock_guard lk(m_);
    for (const auto& p : q_)
        if (p.track == 0 && p.key) return newestVideoUs_ - p.ptsUs;
    return 0;
}

size_t ReplayRing::bytes() const {
    std::lock_guard lk(m_);
    return bytes_;
}

}  // namespace ls
