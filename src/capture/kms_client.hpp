// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — client side of the privileged KMS helper, plus display discovery and vblank pacing.
#pragma once

#include "../common/proto.hpp"
#include "../common/util.hpp"

#include <sys/types.h>

#include <memory>
#include <string>
#include <vector>

namespace ls {

// One received snapshot: the descriptor packet plus ownership of every fd it references.
struct KmsFrame {
    proto::Snapshot snap{};
    std::vector<UniqueFd> fds;

    const proto::OutputInfo* findOutput(uint32_t crtcId) const {
        for (uint32_t i = 0; i < snap.num_outputs; ++i)
            if (snap.outputs[i].crtc_id == crtcId) return &snap.outputs[i];
        return nullptr;
    }
    int fd(int index) const { return index >= 0 && index < static_cast<int>(fds.size()) ? fds[index].get() : -1; }
};

// A display device (card node) with at least one lit output, as seen without privileges.
struct DisplayOutput {
    std::string name;      // connector name, e.g. "DP-1"
    uint32_t crtcId = 0;
    uint32_t crtcIndex = 0;
    uint32_t width = 0, height = 0;
    uint32_t refreshMhz = 0;
};

struct DisplayDevice {
    std::string cardPath;    // /dev/dri/cardN
    std::string renderPath;  // /dev/dri/renderDN of the same GPU
    std::string driver;      // kernel driver name, e.g. amdgpu, i915, xe, nvidia-drm
    std::vector<DisplayOutput> outputs;
};

std::vector<DisplayDevice> enumerateDisplays();

class KmsClient {
public:
    ~KmsClient();
    // Spawns the helper for `cardPath`. Returns false with a user-facing reason in `error`.
    bool start(const std::string& cardPath, std::string& error);
    void stop();
    // Requests one snapshot. On NoPermission / helper death returns false and sets `error`.
    bool snapshot(KmsFrame& out, std::string& error);

    static std::string helperPath();

private:
    UniqueFd sock_;
    pid_t pid_ = -1;
};

// Blocks until the next vblank of the given CRTC (unprivileged DRM_IOCTL_WAIT_VBLANK on the card node). Returns
// the vblank timestamp in CLOCK_MONOTONIC microseconds, or -1 when vblank waiting is unavailable/timed out.
class VblankWaiter {
public:
    bool open(const std::string& cardPath, uint32_t crtcIndex);
    int64_t wait();
    bool valid() const { return static_cast<bool>(fd_); }

private:
    UniqueFd fd_;
    uint32_t crtcIndex_ = 0;
};

}  // namespace ls
