// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — wire protocol between the unprivileged daemon and the privileged KMS helper.
//
// Transport: an AF_UNIX SOCK_SEQPACKET socketpair inherited by the helper as fd 3. Every request is one
// `Request` packet; every reply is one `Snapshot` packet whose dmabuf / memfd file descriptors travel as
// SCM_RIGHTS ancillary data, in the order they are referenced (PlaneInfo::fd_index, OutputInfo::lut_fd_index).
//
// The structs are plain-old-data, fixed size, and only ever exchanged between two binaries of the same build
// (the daemon refuses a helper whose kVersion differs), so no endianness/packing negotiation is needed.
#pragma once

#include <cstdint>

namespace ls::proto {

constexpr uint32_t kMagic = 0x4b54534cu;   // "LSTK" little-endian
constexpr uint32_t kVersion = 3;

constexpr int kMaxOutputs = 8;
constexpr int kMaxPlanes = 8;          // per output, includes cursor
constexpr int kMaxFbPlanes = 4;        // memory planes of one framebuffer (multi-planar formats)
constexpr int kMaxColorOps = 8;        // per plane, DRM color pipeline (colorop) chain
constexpr int kMaxFds = 250;           // SCM_MAX_FD is 253

enum class Op : uint32_t {
    Hello = 1,     // reply carries no fds, only the version/status: sanity check after spawn
    Snapshot = 2,  // reply describes every active CRTC of the card and passes its framebuffers
};

enum class Status : uint32_t {
    Ok = 0,
    BadRequest = 1,
    NoPermission = 2,  // GetFB2 returned no handles: helper lacks CAP_SYS_ADMIN
    DrmError = 3,
};

enum PlaneType : uint8_t { kOverlay = 0, kPrimary = 1, kCursor = 2 };

enum BlendMode : uint8_t { kPremultiplied = 0, kCoverage = 1, kBlendNone = 2 };

// DRM colorop types (uapi enum drm_colorop_type) and 1D curve types (enum drm_colorop_curve_1d_type). Mirrored
// here so the daemon does not depend on new kernel headers; values are kernel ABI.
enum ColorOpType : uint8_t {
    kColorOpCurve1D = 0,
    kColorOpLut1D = 1,
    kColorOpCtm3x4 = 2,
    kColorOpMultiplier = 3,
    kColorOpLut3D = 4,
    kColorOpUnknown = 255,
};

enum Curve1D : uint8_t {
    kCurveSrgbEotf = 0,
    kCurveSrgbInvEotf = 1,
    kCurvePq125Eotf = 2,
    kCurvePq125InvEotf = 3,
    kCurveBt2020InvOetf = 4,
    kCurveBt2020Oetf = 5,
    kCurveGamma22 = 6,
    kCurveGamma22Inv = 7,
    kCurveUnknown = 255,
};

struct ColorOp {
    uint8_t type;        // ColorOpType
    uint8_t curve;       // Curve1D, for kColorOpCurve1D
    uint8_t pad[2];
    uint32_t lut_size;   // entries for 1D LUT, edge length for 3D LUT
    uint32_t data_offset;// byte offset of LUT data inside the output's LUT memfd (kColorOpLut1D / kColorOpLut3D)
    uint32_t pad2;
    int64_t matrix[12];  // S31.32 sign-magnitude, row-major 3x4 (kColorOpCtm3x4)
    uint64_t multiplier; // S31.32 sign-magnitude (kColorOpMultiplier)
};

struct PlaneInfo {
    uint32_t plane_id;
    uint32_t fb_id;
    uint32_t fourcc;
    uint32_t pad0;
    uint64_t modifier;
    uint32_t width, height;
    uint32_t num_fb_planes;
    int32_t fd_index[kMaxFbPlanes];   // index into the SCM_RIGHTS array; equal indices share one dmabuf
    uint32_t offsets[kMaxFbPlanes];
    uint32_t pitches[kMaxFbPlanes];
    int32_t crtc_x, crtc_y;           // destination rectangle on the CRTC, pixels
    uint32_t crtc_w, crtc_h;
    uint32_t src_x, src_y, src_w, src_h;  // source rectangle in the framebuffer, 16.16 fixed point
    int32_t zpos;
    uint32_t rotation;                // DRM_MODE_ROTATE_* | DRM_MODE_REFLECT_*
    uint16_t alpha;                   // 0xffff = opaque
    uint8_t type;                     // PlaneType
    uint8_t blend;                    // BlendMode
    uint8_t color_encoding;           // YCbCr planes: 0 BT.601, 1 BT.709, 2 BT.2020
    uint8_t color_range;              // YCbCr planes: 0 limited, 1 full
    uint8_t num_color_ops;            // 0 = colour pipeline bypassed / unsupported
    uint8_t pad1;
    ColorOp color_ops[kMaxColorOps];
};

struct HdrMetadata {
    uint8_t present;      // HDR_OUTPUT_METADATA blob set on the connector
    uint8_t eotf;         // 0 SDR gamma, 1 HDR gamma, 2 SMPTE ST 2084 (PQ), 3 HLG
    uint8_t pad[2];
    uint16_t primaries_x[3], primaries_y[3];  // units of 0.00002
    uint16_t white_x, white_y;
    uint16_t max_mastering_nits;              // cd/m2
    uint16_t min_mastering;                   // units of 0.0001 cd/m2
    uint16_t max_cll, max_fall;               // cd/m2
};

struct OutputInfo {
    uint32_t crtc_id;
    uint32_t connector_id;
    char name[32];                // connector name, e.g. "HDMI-A-2" (matches /sys/class/drm and compositors)
    uint32_t mode_w, mode_h;
    uint32_t refresh_mhz;         // refresh in milli-Hz
    uint8_t vrr_enabled;
    uint8_t colorspace;           // connector "Colorspace": 0 default, 1 BT.2020 RGB/YCC, 2 other
    uint8_t num_planes;
    uint8_t has_ctm;
    HdrMetadata hdr;
    // Legacy CRTC colour management (applied after blending): DEGAMMA_LUT -> CTM -> GAMMA_LUT.
    uint32_t degamma_size;        // entries (struct drm_color_lut), 0 = none
    uint32_t gamma_size;
    uint32_t degamma_offset;      // byte offsets inside the LUT memfd
    uint32_t gamma_offset;
    int64_t ctm[9];               // S31.32 sign-magnitude, row-major 3x3
    int32_t lut_fd_index;         // -1 when the output has no LUT data (no LUTs, no LUT colorops)
    uint32_t lut_bytes;           // size of the LUT memfd
    PlaneInfo planes[kMaxPlanes]; // sorted by zpos ascending (bottom first)
};

struct Request {
    uint32_t magic;
    uint32_t version;
    Op op;
    uint32_t pad;
};

struct Snapshot {
    uint32_t magic;
    uint32_t version;
    Status status;
    uint32_t num_outputs;
    uint32_t num_fds;
    uint32_t pad;
    OutputInfo outputs[kMaxOutputs];
};

}  // namespace ls::proto
