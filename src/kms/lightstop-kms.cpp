// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// lightstop-kms — the only privileged part of Lightstop.
//
// Installed with file capability cap_sys_admin+ep (never setuid root). CAP_SYS_ADMIN is what the kernel requires
// for drmModeGetFB2 to return GEM handles of framebuffers owned by another client (the compositor); with those
// handles we export read-only dmabufs that the unprivileged daemon imports into EGL. The helper never maps or
// reads pixel memory itself, opens nothing but the DRM card node given on the command line, and serves exactly
// one peer: the socket it inherits as fd 3 from the daemon that spawned it.
//
// Modes:
//   lightstop-kms serve /dev/dri/cardN      serve Snapshot requests on fd 3 until the peer hangs up
//   lightstop-kms dump  /dev/dri/cardN      print the full display state (diagnostics for bug reports)
#include "../common/proto.hpp"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/capability.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifndef DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE
#define DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE 7
#endif
#ifndef DRM_MODE_OBJECT_COLOROP
#define DRM_MODE_OBJECT_COLOROP 0xfafafafa
#endif

namespace {

using namespace ls::proto;

// ---------------------------------------------------------------------------------------------------------------
// Property helpers
// ---------------------------------------------------------------------------------------------------------------

struct Prop {
    uint64_t value = 0;
    drmModePropertyRes* meta = nullptr;  // owned by PropSet
};

class PropSet {
public:
    PropSet(int fd, uint32_t id, uint32_t type) {
        drmModeObjectProperties* p = drmModeObjectGetProperties(fd, id, type);
        if (!p) return;
        for (uint32_t i = 0; i < p->count_props; ++i) {
            drmModePropertyRes* m = drmModeGetProperty(fd, p->props[i]);
            if (!m) continue;
            props_[m->name] = Prop{p->prop_values[i], m};
        }
        drmModeFreeObjectProperties(p);
    }
    ~PropSet() {
        for (auto& [_, p] : props_) drmModeFreeProperty(p.meta);
    }
    PropSet(const PropSet&) = delete;
    PropSet& operator=(const PropSet&) = delete;

    bool has(const char* name) const { return props_.count(name) != 0; }
    uint64_t get(const char* name, uint64_t fallback = 0) const {
        auto it = props_.find(name);
        return it == props_.end() ? fallback : it->second.value;
    }
    // Name of the current value of an enum property, or "" if not an enum / not present.
    std::string enumName(const char* name) const {
        auto it = props_.find(name);
        if (it == props_.end()) return {};
        const drmModePropertyRes* m = it->second.meta;
        for (int i = 0; i < m->count_enums; ++i)
            if (m->enums[i].value == it->second.value) return m->enums[i].name;
        return {};
    }
    const std::map<std::string, Prop>& all() const { return props_; }

private:
    std::map<std::string, Prop> props_;
};

std::vector<uint8_t> readBlob(int fd, uint64_t blobId) {
    std::vector<uint8_t> out;
    if (!blobId) return out;
    drmModePropertyBlobRes* b = drmModeGetPropertyBlob(fd, static_cast<uint32_t>(blobId));
    if (!b) return out;
    out.assign(static_cast<const uint8_t*>(b->data), static_cast<const uint8_t*>(b->data) + b->length);
    drmModeFreePropertyBlob(b);
    return out;
}

uint8_t colorOpTypeFromName(const std::string& n) {
    if (n == "1D Curve") return kColorOpCurve1D;
    if (n == "1D LUT") return kColorOpLut1D;
    if (n == "3x4 Matrix") return kColorOpCtm3x4;
    if (n == "Multiplier") return kColorOpMultiplier;
    if (n == "3D LUT") return kColorOpLut3D;
    return kColorOpUnknown;
}

uint8_t curveFromName(const std::string& n) {
    if (n == "sRGB EOTF") return kCurveSrgbEotf;
    if (n == "sRGB Inverse EOTF") return kCurveSrgbInvEotf;
    if (n == "PQ 125 EOTF") return kCurvePq125Eotf;
    if (n == "PQ 125 Inverse EOTF") return kCurvePq125InvEotf;
    if (n == "BT.2020 Inverse OETF") return kCurveBt2020InvOetf;
    if (n == "BT.2020 OETF") return kCurveBt2020Oetf;
    if (n == "Gamma 2.2") return kCurveGamma22;
    if (n == "Gamma 2.2 Inverse") return kCurveGamma22Inv;
    return kCurveUnknown;
}

// LUT data travels to the daemon as float32 RGB triplets (format-independent), appended to one buffer per output.
struct LutBuffer {
    std::vector<float> data;
    uint32_t appendLut16(const std::vector<uint8_t>& blob, uint32_t& entries) {
        entries = static_cast<uint32_t>(blob.size() / sizeof(drm_color_lut));
        uint32_t off = static_cast<uint32_t>(data.size() * sizeof(float));
        auto* e = reinterpret_cast<const drm_color_lut*>(blob.data());
        for (uint32_t i = 0; i < entries; ++i) {
            data.push_back(e[i].red / 65535.0f);
            data.push_back(e[i].green / 65535.0f);
            data.push_back(e[i].blue / 65535.0f);
        }
        return off;
    }
    uint32_t appendLut32(const std::vector<uint8_t>& blob, uint32_t entries) {
        struct L32 { uint32_t r, g, b, x; };
        uint32_t have = static_cast<uint32_t>(blob.size() / sizeof(L32));
        entries = std::min(entries, have);
        uint32_t off = static_cast<uint32_t>(data.size() * sizeof(float));
        auto* e = reinterpret_cast<const L32*>(blob.data());
        for (uint32_t i = 0; i < entries; ++i) {
            data.push_back(static_cast<float>(e[i].r / 4294967295.0));
            data.push_back(static_cast<float>(e[i].g / 4294967295.0));
            data.push_back(static_cast<float>(e[i].b / 4294967295.0));
        }
        return off;
    }
};

// ---------------------------------------------------------------------------------------------------------------
// Snapshot construction
// ---------------------------------------------------------------------------------------------------------------

struct FdList {
    std::vector<int> fds;
    ~FdList() { closeAll(); }
    void closeAll() {
        for (int f : fds) close(f);
        fds.clear();
    }
    int push(int f) {
        fds.push_back(f);
        return static_cast<int>(fds.size()) - 1;
    }
};

class Card {
public:
    explicit Card(int fd) : fd_(fd) {
        drmSetClientCap(fd_, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
        atomic_ = drmSetClientCap(fd_, DRM_CLIENT_CAP_ATOMIC, 1) == 0;
        if (atomic_) colorPipeline_ = drmSetClientCap(fd_, DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE, 1) == 0;
    }

    bool atomic() const { return atomic_; }
    bool colorPipelineCap() const { return colorPipeline_; }

    // Fills `snap` with every active CRTC. When `fds` is non-null, framebuffers are exported as dmabufs.
    Status build(Snapshot& snap, FdList* fds, bool& noHandles) {
        noHandles = false;
        std::memset(&snap, 0, sizeof snap);
        drmModeRes* res = drmModeGetResources(fd_);
        drmModePlaneRes* pres = drmModeGetPlaneResources(fd_);
        if (!res || !pres) {
            if (res) drmModeFreeResources(res);
            if (pres) drmModeFreePlaneResources(pres);
            return Status::DrmError;
        }

        // connector -> crtc mapping through the connector's CRTC_ID (atomic) or its encoder (legacy).
        std::map<uint32_t, uint32_t> crtcToConnector;
        for (int i = 0; i < res->count_connectors; ++i) {
            drmModeConnector* c = drmModeGetConnector(fd_, res->connectors[i]);
            if (!c) continue;
            uint32_t crtc = 0;
            PropSet cp(fd_, c->connector_id, DRM_MODE_OBJECT_CONNECTOR);
            if (cp.has("CRTC_ID")) crtc = static_cast<uint32_t>(cp.get("CRTC_ID"));
            if (!crtc && c->encoder_id) {
                if (drmModeEncoder* e = drmModeGetEncoder(fd_, c->encoder_id)) {
                    crtc = e->crtc_id;
                    drmModeFreeEncoder(e);
                }
            }
            if (crtc && c->connection == DRM_MODE_CONNECTED) crtcToConnector[crtc] = c->connector_id;
            drmModeFreeConnector(c);
        }

        LutBuffer luts[kMaxOutputs];
        for (int ci = 0; ci < res->count_crtcs && snap.num_outputs < kMaxOutputs; ++ci) {
            uint32_t crtcId = res->crtcs[ci];
            PropSet crp(fd_, crtcId, DRM_MODE_OBJECT_CRTC);
            drmModeCrtc* crtc = drmModeGetCrtc(fd_, crtcId);
            if (!crtc) continue;
            bool active = crp.has("ACTIVE") ? crp.get("ACTIVE") != 0 : crtc->mode_valid;
            if (!active || !crtc->mode_valid) {
                drmModeFreeCrtc(crtc);
                continue;
            }
            OutputInfo& out = snap.outputs[snap.num_outputs];
            const int outIndex = static_cast<int>(snap.num_outputs);
            out.crtc_id = crtcId;
            out.mode_w = crtc->mode.hdisplay;
            out.mode_h = crtc->mode.vdisplay;
            {
                // milli-Hz from the timing, more precise than mode.vrefresh
                uint64_t num = static_cast<uint64_t>(crtc->mode.clock) * 1000000ull;
                uint64_t den = static_cast<uint64_t>(crtc->mode.htotal) * crtc->mode.vtotal;
                if (crtc->mode.flags & DRM_MODE_FLAG_INTERLACE) num *= 2;
                if (crtc->mode.flags & DRM_MODE_FLAG_DBLSCAN) den *= 2;
                out.refresh_mhz = den ? static_cast<uint32_t>(num / den) : crtc->mode.vrefresh * 1000u;
            }
            drmModeFreeCrtc(crtc);
            out.vrr_enabled = crp.get("VRR_ENABLED") ? 1 : 0;
            out.lut_fd_index = -1;

            // Connector: name, HDR metadata, colorspace.
            auto cit = crtcToConnector.find(crtcId);
            if (cit != crtcToConnector.end()) {
                out.connector_id = cit->second;
                if (drmModeConnector* c = drmModeGetConnector(fd_, cit->second)) {
                    const char* tn = drmModeGetConnectorTypeName(c->connector_type);
                    std::snprintf(out.name, sizeof out.name, "%s-%u", tn ? tn : "Unknown", c->connector_type_id);
                    drmModeFreeConnector(c);
                }
                PropSet cp(fd_, cit->second, DRM_MODE_OBJECT_CONNECTOR);
                std::string cs = cp.enumName("Colorspace");
                out.colorspace = cs.empty() || cs == "Default" ? 0 : (cs.find("BT2020") != std::string::npos ? 1 : 2);
                auto blob = readBlob(fd_, cp.get("HDR_OUTPUT_METADATA"));
                if (blob.size() >= sizeof(hdr_output_metadata)) {
                    hdr_output_metadata m;
                    std::memcpy(&m, blob.data(), sizeof m);
                    const auto& t = m.hdmi_metadata_type1;
                    out.hdr.present = 1;
                    out.hdr.eotf = t.eotf;
                    for (int k = 0; k < 3; ++k) {
                        out.hdr.primaries_x[k] = t.display_primaries[k].x;
                        out.hdr.primaries_y[k] = t.display_primaries[k].y;
                    }
                    out.hdr.white_x = t.white_point.x;
                    out.hdr.white_y = t.white_point.y;
                    out.hdr.max_mastering_nits = t.max_display_mastering_luminance;
                    out.hdr.min_mastering = t.min_display_mastering_luminance;
                    out.hdr.max_cll = t.max_cll;
                    out.hdr.max_fall = t.max_fall;
                }
            }

            // Legacy CRTC colour management.
            LutBuffer& lb = luts[outIndex];
            {
                auto dg = readBlob(fd_, crp.get("DEGAMMA_LUT"));
                if (!dg.empty()) out.degamma_offset = lb.appendLut16(dg, out.degamma_size);
                auto g = readBlob(fd_, crp.get("GAMMA_LUT"));
                if (!g.empty()) out.gamma_offset = lb.appendLut16(g, out.gamma_size);
                auto ctm = readBlob(fd_, crp.get("CTM"));
                if (ctm.size() >= sizeof(drm_color_ctm)) {
                    drm_color_ctm m;
                    std::memcpy(&m, ctm.data(), sizeof m);
                    for (int k = 0; k < 9; ++k) out.ctm[k] = static_cast<int64_t>(m.matrix[k]);
                    out.has_ctm = 1;
                }
            }

            // Planes on this CRTC.
            std::vector<PlaneInfo> planes;
            for (uint32_t pi = 0; pi < pres->count_planes; ++pi) {
                uint32_t planeId = pres->planes[pi];
                PropSet pp(fd_, planeId, DRM_MODE_OBJECT_PLANE);
                uint32_t fbId = static_cast<uint32_t>(pp.get("FB_ID"));
                uint32_t onCrtc = static_cast<uint32_t>(pp.get("CRTC_ID"));
                if (!pp.has("FB_ID")) {  // non-atomic kernels: legacy plane query
                    if (drmModePlane* p = drmModeGetPlane(fd_, planeId)) {
                        fbId = p->fb_id;
                        onCrtc = p->crtc_id;
                        drmModeFreePlane(p);
                    }
                }
                if (!fbId || onCrtc != crtcId) continue;

                PlaneInfo pl{};
                pl.plane_id = planeId;
                pl.fb_id = fbId;
                pl.type = static_cast<uint8_t>(pp.get("type", kOverlay));
                pl.crtc_x = static_cast<int32_t>(static_cast<int64_t>(pp.get("CRTC_X")));
                pl.crtc_y = static_cast<int32_t>(static_cast<int64_t>(pp.get("CRTC_Y")));
                pl.crtc_w = static_cast<uint32_t>(pp.get("CRTC_W"));
                pl.crtc_h = static_cast<uint32_t>(pp.get("CRTC_H"));
                pl.src_x = static_cast<uint32_t>(pp.get("SRC_X"));
                pl.src_y = static_cast<uint32_t>(pp.get("SRC_Y"));
                pl.src_w = static_cast<uint32_t>(pp.get("SRC_W"));
                pl.src_h = static_cast<uint32_t>(pp.get("SRC_H"));
                pl.zpos = static_cast<int32_t>(pp.get("zpos", pl.type == kPrimary ? 0 : (pl.type == kCursor ? 1000 : 1)));
                pl.rotation = static_cast<uint32_t>(pp.get("rotation", DRM_MODE_ROTATE_0));
                pl.alpha = static_cast<uint16_t>(pp.get("alpha", 0xffff));
                pl.blend = static_cast<uint8_t>(pp.get("pixel blend mode", kPremultiplied));
                pl.color_encoding = static_cast<uint8_t>(pp.get("COLOR_ENCODING", 1));
                pl.color_range = static_cast<uint8_t>(pp.get("COLOR_RANGE", 0));

                // Plane colour pipeline (DRM colorops). Walk the NEXT chain, skipping bypassed ops.
                uint64_t op = pp.get("COLOR_PIPELINE");
                for (int guard = 0; op && guard < 32; ++guard) {
                    PropSet cop(fd_, static_cast<uint32_t>(op), DRM_MODE_OBJECT_COLOROP);
                    uint64_t next = cop.get("NEXT");
                    if (!cop.get("BYPASS") && pl.num_color_ops < kMaxColorOps) {
                        ColorOp& c = pl.color_ops[pl.num_color_ops++];
                        c.type = colorOpTypeFromName(cop.enumName("TYPE"));
                        c.curve = kCurveUnknown;
                        switch (c.type) {
                        case kColorOpCurve1D: c.curve = curveFromName(cop.enumName("CURVE_1D_TYPE")); break;
                        case kColorOpLut1D: {
                            auto blob = readBlob(fd_, cop.get("DATA"));
                            c.lut_size = static_cast<uint32_t>(cop.get("SIZE", blob.size() / 16));
                            c.data_offset = lb.appendLut32(blob, c.lut_size);
                            break;
                        }
                        case kColorOpLut3D: {
                            auto blob = readBlob(fd_, cop.get("DATA"));
                            c.lut_size = static_cast<uint32_t>(cop.get("SIZE"));
                            c.data_offset = lb.appendLut32(blob, c.lut_size * c.lut_size * c.lut_size);
                            break;
                        }
                        case kColorOpCtm3x4: {
                            auto blob = readBlob(fd_, cop.get("DATA"));
                            if (blob.size() >= 12 * sizeof(uint64_t)) std::memcpy(c.matrix, blob.data(), 12 * sizeof(uint64_t));
                            break;
                        }
                        case kColorOpMultiplier: c.multiplier = cop.get("MULTIPLIER"); break;
                        default: break;
                        }
                    }
                    op = next;
                }

                drmModeFB2* fb = drmModeGetFB2(fd_, fbId);
                if (!fb) continue;
                pl.fourcc = fb->pixel_format;
                pl.modifier = (fb->flags & DRM_MODE_FB_MODIFIERS) ? fb->modifier : DRM_FORMAT_MOD_INVALID;
                pl.width = fb->width;
                pl.height = fb->height;
                for (int k = 0; k < kMaxFbPlanes; ++k) pl.fd_index[k] = -1;
                uint32_t nfb = 0;
                for (int k = 0; k < kMaxFbPlanes; ++k) {
                    if (!fb->handles[k]) break;
                    pl.offsets[k] = fb->offsets[k];
                    pl.pitches[k] = fb->pitches[k];
                    ++nfb;
                }
                pl.num_fb_planes = nfb;
                if (nfb == 0) noHandles = true;  // kernel strips handles without CAP_SYS_ADMIN

                if (fds && nfb) {
                    bool ok = true;
                    for (uint32_t k = 0; k < nfb && ok; ++k) {
                        // Planes sharing a handle share one dmabuf.
                        int shared = -1;
                        for (uint32_t j = 0; j < k; ++j)
                            if (fb->handles[j] == fb->handles[k]) shared = pl.fd_index[j];
                        if (shared >= 0) {
                            pl.fd_index[k] = shared;
                            continue;
                        }
                        int dmabuf = -1;
                        if (drmPrimeHandleToFD(fd_, fb->handles[k], O_RDONLY | DRM_CLOEXEC, &dmabuf) != 0 || dmabuf < 0) {
                            ok = false;
                            break;
                        }
                        if (static_cast<int>(fds->fds.size()) >= kMaxFds) {
                            close(dmabuf);
                            ok = false;
                            break;
                        }
                        pl.fd_index[k] = fds->push(dmabuf);
                    }
                    if (!ok) pl.num_fb_planes = 0;
                }
                // GEM handles are per-open-file and leak unless closed; close each distinct one once.
                for (int k = 0; k < kMaxFbPlanes; ++k) {
                    if (!fb->handles[k]) continue;
                    bool seen = false;
                    for (int j = 0; j < k; ++j) seen |= fb->handles[j] == fb->handles[k];
                    if (!seen) drmCloseBufferHandle(fd_, fb->handles[k]);
                }
                drmModeFreeFB2(fb);
                planes.push_back(pl);
            }
            std::stable_sort(planes.begin(), planes.end(),
                             [](const PlaneInfo& a, const PlaneInfo& b) { return a.zpos < b.zpos; });
            out.num_planes = static_cast<uint8_t>(std::min<size_t>(planes.size(), kMaxPlanes));
            for (uint32_t k = 0; k < out.num_planes; ++k) out.planes[k] = planes[k];

            // LUT memfd for this output.
            if (fds && !lb.data.empty() && static_cast<int>(fds->fds.size()) < kMaxFds) {
                int mfd = memfd_create("lightstop-lut", MFD_CLOEXEC | MFD_ALLOW_SEALING);
                size_t bytes = lb.data.size() * sizeof(float);
                if (mfd >= 0 && write(mfd, lb.data.data(), bytes) == static_cast<ssize_t>(bytes)) {
                    fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
                    out.lut_fd_index = fds->push(mfd);
                    out.lut_bytes = static_cast<uint32_t>(bytes);
                } else if (mfd >= 0) {
                    close(mfd);
                }
            } else if (!fds) {
                out.lut_bytes = static_cast<uint32_t>(lb.data.size() * sizeof(float));
            }
            ++snap.num_outputs;
        }
        drmModeFreePlaneResources(pres);
        drmModeFreeResources(res);
        snap.magic = kMagic;
        snap.version = kVersion;
        snap.status = Status::Ok;
        return Status::Ok;
    }

    int fd() const { return fd_; }

private:
    int fd_;
    bool atomic_ = false;
    bool colorPipeline_ = false;
};

// ---------------------------------------------------------------------------------------------------------------
// I/O
// ---------------------------------------------------------------------------------------------------------------

bool sendSnapshot(int sock, const Snapshot& snap, const std::vector<int>& fds) {
    // Only send the populated part of the outputs array.
    size_t len = offsetof(Snapshot, outputs) + snap.num_outputs * sizeof(OutputInfo);
    iovec iov{const_cast<Snapshot*>(&snap), len};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    std::vector<char> ctrl;
    if (!fds.empty()) {
        ctrl.resize(CMSG_SPACE(sizeof(int) * fds.size()));
        msg.msg_control = ctrl.data();
        msg.msg_controllen = ctrl.size();
        cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
        std::memcpy(CMSG_DATA(c), fds.data(), sizeof(int) * fds.size());
    }
    for (;;) {
        ssize_t n = sendmsg(sock, &msg, MSG_NOSIGNAL);
        if (n >= 0) return true;
        if (errno != EINTR) return false;
    }
}

bool validCardPath(const char* p) {
    // Only /dev/dri/cardN, and only a character device: the helper must not become a generic file opener.
    const char* prefix = "/dev/dri/card";
    if (std::strncmp(p, prefix, std::strlen(prefix)) != 0) return false;
    const char* d = p + std::strlen(prefix);
    if (!*d) return false;
    for (; *d; ++d)
        if (*d < '0' || *d > '9') return false;
    return true;
}

int openCard(const char* path) {
    if (!validCardPath(path)) {
        std::fprintf(stderr, "lightstop-kms: refusing device path '%s' (expected /dev/dri/cardN)\n", path);
        return -1;
    }
    int fd = open(path, O_RDWR | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) fd = open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) {
        std::fprintf(stderr, "lightstop-kms: open %s: %s\n", path, std::strerror(errno));
        return -1;
    }
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode)) {
        std::fprintf(stderr, "lightstop-kms: %s is not a character device\n", path);
        close(fd);
        return -1;
    }
    return fd;
}

// Keep only CAP_SYS_ADMIN, and only in the effective/permitted sets; nothing is inheritable, no new privileges.
void restrictPrivileges() {
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
    cap_t caps = cap_init();
    cap_value_t keep[] = {CAP_SYS_ADMIN};
    cap_t cur = cap_get_proc();
    cap_flag_value_t have = CAP_CLEAR;
    if (cur) {
        cap_get_flag(cur, CAP_SYS_ADMIN, CAP_PERMITTED, &have);
        cap_free(cur);
    }
    if (have == CAP_SET) {
        cap_set_flag(caps, CAP_PERMITTED, 1, keep, CAP_SET);
        cap_set_flag(caps, CAP_EFFECTIVE, 1, keep, CAP_SET);
    }
    cap_set_proc(caps);
    cap_free(caps);
}

const char* fourccName(uint32_t f, char buf[8]) {
    for (int i = 0; i < 4; ++i) {
        char c = static_cast<char>((f >> (8 * i)) & 0xff);
        buf[i] = (c >= 32 && c < 127) ? c : '?';
    }
    buf[4] = 0;
    return buf;
}

const char* colorOpName(uint8_t t) {
    switch (t) {
    case kColorOpCurve1D: return "1D Curve";
    case kColorOpLut1D: return "1D LUT";
    case kColorOpCtm3x4: return "3x4 Matrix";
    case kColorOpMultiplier: return "Multiplier";
    case kColorOpLut3D: return "3D LUT";
    default: return "unknown";
    }
}

int dump(const char* path) {
    int fd = openCard(path);
    if (fd < 0) return 1;
    restrictPrivileges();
    Card card(fd);
    Snapshot snap;
    bool noHandles = false;
    if (card.build(snap, nullptr, noHandles) != Status::Ok) {
        std::fprintf(stderr, "lightstop-kms: could not read display state from %s\n", path);
        return 1;
    }
    std::printf("device %s  atomic=%d colorop-cap=%d  privileged=%s\n", path, card.atomic(), card.colorPipelineCap(),
                noHandles ? "NO (framebuffer handles hidden: install with setcap cap_sys_admin+ep)" : "yes");
    for (uint32_t i = 0; i < snap.num_outputs; ++i) {
        const OutputInfo& o = snap.outputs[i];
        std::printf("output %s  crtc=%u connector=%u  %ux%u @ %.3f Hz  vrr=%d colorspace=%u\n", o.name[0] ? o.name : "?",
                    o.crtc_id, o.connector_id, o.mode_w, o.mode_h, o.refresh_mhz / 1000.0, o.vrr_enabled, o.colorspace);
        if (o.hdr.present)
            std::printf("  hdr: eotf=%u (2=PQ 3=HLG) mastering max=%u nits min=%.4f  maxCLL=%u maxFALL=%u\n", o.hdr.eotf,
                        o.hdr.max_mastering_nits, o.hdr.min_mastering / 10000.0, o.hdr.max_cll, o.hdr.max_fall);
        else
            std::printf("  hdr: none (SDR)\n");
        std::printf("  crtc colour: degamma=%u entries, ctm=%s, gamma=%u entries\n", o.degamma_size, o.has_ctm ? "yes" : "no",
                    o.gamma_size);
        for (uint32_t k = 0; k < o.num_planes; ++k) {
            const PlaneInfo& p = o.planes[k];
            char fc[8];
            std::printf("  plane %u %-7s z=%d fb=%u %s mod=0x%016" PRIx64 " %ux%u  src=%.1f,%.1f %.1fx%.1f -> crtc=%d,%d %ux%u"
                        " alpha=0x%04x blend=%u rot=0x%x\n",
                        p.plane_id, p.type == kPrimary ? "primary" : p.type == kCursor ? "cursor" : "overlay", p.zpos, p.fb_id,
                        fourccName(p.fourcc, fc), p.modifier, p.width, p.height, p.src_x / 65536.0, p.src_y / 65536.0,
                        p.src_w / 65536.0, p.src_h / 65536.0, p.crtc_x, p.crtc_y, p.crtc_w, p.crtc_h, p.alpha, p.blend,
                        p.rotation);
            for (uint32_t c = 0; c < p.num_color_ops; ++c) {
                const ColorOp& op = p.color_ops[c];
                std::printf("    colorop %u: %s curve=%u size=%u\n", c, colorOpName(op.type), op.curve, op.lut_size);
            }
        }
    }
    close(fd);
    return 0;
}

int serve(const char* path) {
    constexpr int kSock = 3;
    struct stat st{};
    if (fstat(kSock, &st) != 0 || !S_ISSOCK(st.st_mode)) {
        std::fprintf(stderr, "lightstop-kms: serve mode must be started by lightstopd (fd 3 is not a socket)\n");
        return 1;
    }
    int fd = openCard(path);
    if (fd < 0) return 1;
    restrictPrivileges();
    Card card(fd);

    for (;;) {
        Request req{};
        ssize_t n = recv(kSock, &req, sizeof req, 0);
        if (n == 0) break;  // daemon closed the socket
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        static Snapshot snap;  // ~80 KB: keep off the stack
        std::memset(&snap, 0, offsetof(Snapshot, outputs));
        snap.magic = kMagic;
        snap.version = kVersion;
        if (n != sizeof req || req.magic != kMagic || req.version != kVersion) {
            snap.status = Status::BadRequest;
            if (!sendSnapshot(kSock, snap, {})) break;
            continue;
        }
        if (req.op == Op::Hello) {
            snap.status = Status::Ok;
            if (!sendSnapshot(kSock, snap, {})) break;
            continue;
        }
        FdList fds;
        bool noHandles = false;
        Status s = card.build(snap, &fds, noHandles);
        snap.status = s != Status::Ok ? s : (noHandles && fds.fds.empty() ? Status::NoPermission : Status::Ok);
        snap.num_fds = static_cast<uint32_t>(fds.fds.size());
        if (snap.status != Status::Ok) {
            snap.num_outputs = 0;
            snap.num_fds = 0;
            fds.closeAll();
        }
        bool ok = sendSnapshot(kSock, snap, fds.fds);
        fds.closeAll();  // the kernel duplicated them into the peer
        if (!ok) break;
    }
    close(fd);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "serve") == 0) return serve(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "dump") == 0) return dump(argv[2]);
    std::fprintf(stderr,
                 "usage: lightstop-kms serve /dev/dri/cardN   (started by lightstopd)\n"
                 "       lightstop-kms dump  /dev/dri/cardN   (print display state for bug reports)\n");
    return 2;
}
