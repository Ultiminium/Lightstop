// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — GPU frame converter.
//
// Reproduces, in one EGL/GLES context on the display GPU's render node, what the display engine does to produce
// the picture on the wire, and writes the result as YUV into encoder surfaces:
//
//   per plane:  dmabuf (any importable format/modifier) -> sample -> plane colour pipeline (DRM colorops)
//               -> premultiplied blend at its CRTC rectangle (scaled to the output size)
//   per output: CRTC DEGAMMA_LUT -> CTM -> GAMMA_LUT        => the signal the monitor receives (SDR or PQ/HLG)
//   encode:     signal -> target transfer (pass-through, tone map HDR->SDR, or SDR->PQ) -> Y'CbCr limited range
//               -> Y plane + interleaved CbCr plane of an NV12 (8-bit) or P010 (10-bit) VA surface
//
// Nothing is read back to the CPU. Framebuffer imports are cached by dmabuf inode, so a compositor swapchain is
// imported once, not once per frame.
#pragma once

#include "../capture/kms_client.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

typedef void* EGLDisplay;
typedef void* EGLContext;
typedef void* EGLImage;
struct gbm_device;

namespace ls {

enum class Transfer { Sdr, Pq, Hlg };

// One encoder input surface, exported by the encoder as separate Y and CbCr dmabuf layers.
struct SurfaceLayers {
    struct Layer {
        int fd = -1;            // borrowed; the converter dups what it needs during import
        uint32_t drmFormat = 0; // DRM_FORMAT_R8 / GR88 / R16 / GR1616
        uint64_t modifier = 0;
        uint32_t offset = 0, pitch = 0;
        uint32_t width = 0, height = 0;
    } y, uv;
};

struct ConvertParams {
    uint32_t outWidth = 0, outHeight = 0;  // encoder frame size (even)
    bool outTenBit = false;                // P010 (true) or NV12
    Transfer outTransfer = Transfer::Sdr;  // Sdr = BT.709 primaries; Pq/Hlg = BT.2020 primaries
    Transfer srcTransfer = Transfer::Sdr;  // signal on the wire, detected from HDR_OUTPUT_METADATA
    float sdrWhiteNits = 203.0f;           // reference white used to map between SDR and HDR
    float srcPeakNits = 1000.0f;           // HDR source peak for tone mapping (mastering max / maxCLL)
    bool includeCursor = true;
    bool applyCalibrationLut = false;      // apply a GAMMA_LUT that is only display calibration / night light
};

class GpuConverter {
public:
    GpuConverter();
    ~GpuConverter();
    GpuConverter(const GpuConverter&) = delete;
    GpuConverter& operator=(const GpuConverter&) = delete;

    bool init(const std::string& renderNode, std::string& error);
    // A GL context is current on one thread at a time: init() leaves it current on the calling thread; a worker
    // thread calls makeCurrent() before converting and releaseCurrent() before it exits.
    bool makeCurrent();
    void releaseCurrent();

    // Registers an encoder surface (keyed by an opaque id, e.g. VASurfaceID) once; returns false if the driver
    // cannot render into it.
    bool registerTarget(uint32_t id, const SurfaceLayers& layers, std::string& error);
    bool hasTarget(uint32_t id) const { return targets_.count(id) != 0; }
    void clearTargets();

    // Converts the given output of `frame` into target `id`. Blocks until the GPU finished writing, so the
    // surface can be handed to the encoder immediately afterwards.
    bool convert(const KmsFrame& frame, const proto::OutputInfo& out, uint32_t targetId, const ConvertParams& p,
                 std::string& error);

    // DMA-BUF modifiers this GPU can import for a DRM fourcc (for negotiating window streams).
    std::vector<uint64_t> importModifiers(uint32_t fourcc) const;

    // Drops cached framebuffer imports not used for `maxAgeFrames` conversions.
    void evictImports(uint64_t maxAgeFrames = 240);

private:
    struct Import;
    struct Target;
    struct Lut;

    Import* importPlane(const KmsFrame& frame, const proto::PlaneInfo& pl);
    bool compileShaders(std::string& error);
    void destroyImport(Import& im);

    int renderFd_ = -1;
    gbm_device* gbm_ = nullptr;
    EGLDisplay dpy_ = nullptr;
    EGLContext ctx_ = nullptr;

    unsigned compositeProg_ = 0, convertYProg_ = 0, convertUvProg_ = 0;
    unsigned vao_ = 0;
    unsigned compTex_ = 0, compFbo_ = 0;
    uint32_t compW_ = 0, compH_ = 0;
    unsigned lutTex_ = 0;      // all 1D LUTs of one frame, one row per LUT, RGB32F
    unsigned lut3dTex_[proto::kMaxPlanes] = {};

    std::map<uint64_t, std::unique_ptr<Import>> imports_;  // key: dmabuf inode of plane 0 (+ fb layout hash)
    std::map<uint32_t, std::unique_ptr<Target>> targets_;
    uint64_t frameCounter_ = 0;
    std::map<uint64_t, bool> warnedFormats_;
};

}  // namespace ls
