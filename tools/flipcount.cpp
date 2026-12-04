// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// flipcount — counts frames actually reaching a monitor: new primary-plane framebuffers per second, sampled every
// vblank (unprivileged). usage: flipcount SECONDS [/dev/dri/cardN] [crtc_index]
#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
int main(int argc, char** argv) {
    double secs = argc > 1 ? atof(argv[1]) : 10;
    const char* card = argc > 2 ? argv[2] : "/dev/dri/card1";
    unsigned idx = argc > 3 ? atoi(argv[3]) : 0;
    int fd = open(card, O_RDWR | O_CLOEXEC);
    drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
    drmModeRes* res = drmModeGetResources(fd);
    uint32_t crtc = res->crtcs[idx];
    drmModePlaneRes* pr = drmModeGetPlaneResources(fd);
    uint32_t primary = 0;
    for (uint32_t i = 0; i < pr->count_planes && !primary; ++i) {
        drmModePlane* p = drmModeGetPlane(fd, pr->planes[i]);
        if (p && p->crtc_id == crtc) {
            drmModeObjectProperties* props = drmModeObjectGetProperties(fd, p->plane_id, DRM_MODE_OBJECT_PLANE);
            for (uint32_t k = 0; k < props->count_props; ++k) {
                drmModePropertyRes* m = drmModeGetProperty(fd, props->props[k]);
                if (!strcmp(m->name, "type") && props->prop_values[k] == DRM_PLANE_TYPE_PRIMARY) primary = p->plane_id;
                drmModeFreeProperty(m);
            }
            drmModeFreeObjectProperties(props);
        }
        if (p) drmModeFreePlane(p);
    }
    uint32_t last = 0;
    long changes = 0, vblanks = 0;
    auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < secs) {
        drmVBlank v{};
        v.request.type = (drmVBlankSeqType)(DRM_VBLANK_RELATIVE | ((idx << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK));
        v.request.sequence = 1;
        drmWaitVBlank(fd, &v);
        ++vblanks;
        drmModePlane* p = drmModeGetPlane(fd, primary);
        if (p) { if (p->fb_id != last) { if (last) ++changes; last = p->fb_id; } drmModeFreePlane(p); }
    }
    double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("%.1f %.1f\n", changes / el, vblanks / el);
}
