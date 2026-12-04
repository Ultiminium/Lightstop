// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "kms_client.hpp"

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <cerrno>
#include <cstring>

extern char** environ;

#ifndef LIGHTSTOP_LIBEXECDIR
#define LIGHTSTOP_LIBEXECDIR "/usr/lib/lightstop"
#endif

namespace ls {

using namespace proto;

// ---------------------------------------------------------------------------------------------------------------
// Discovery (unprivileged)
// ---------------------------------------------------------------------------------------------------------------

std::vector<DisplayDevice> enumerateDisplays() {
    std::vector<DisplayDevice> out;
    drmDevicePtr devs[32];
    int n = drmGetDevices2(0, devs, 32);
    for (int i = 0; i < n; ++i) {
        drmDevicePtr d = devs[i];
        if (!(d->available_nodes & (1 << DRM_NODE_PRIMARY))) continue;
        DisplayDevice dev;
        dev.cardPath = d->nodes[DRM_NODE_PRIMARY];
        if (d->available_nodes & (1 << DRM_NODE_RENDER)) dev.renderPath = d->nodes[DRM_NODE_RENDER];
        UniqueFd fd(open(dev.cardPath.c_str(), O_RDWR | O_CLOEXEC));
        if (!fd) fd.reset(open(dev.cardPath.c_str(), O_RDONLY | O_CLOEXEC));
        if (!fd) continue;
        if (drmVersionPtr v = drmGetVersion(fd.get())) {
            dev.driver.assign(v->name, v->name_len);
            drmFreeVersion(v);
        }
        drmModeRes* res = drmModeGetResources(fd.get());
        if (!res) continue;
        for (int c = 0; c < res->count_connectors; ++c) {
            drmModeConnector* con = drmModeGetConnector(fd.get(), res->connectors[c]);
            if (!con) continue;
            if (con->connection == DRM_MODE_CONNECTED && con->encoder_id) {
                if (drmModeEncoder* enc = drmModeGetEncoder(fd.get(), con->encoder_id)) {
                    if (enc->crtc_id) {
                        if (drmModeCrtc* crtc = drmModeGetCrtc(fd.get(), enc->crtc_id)) {
                            if (crtc->mode_valid) {
                                DisplayOutput o;
                                const char* tn = drmModeGetConnectorTypeName(con->connector_type);
                                o.name = std::string(tn ? tn : "Unknown") + "-" + std::to_string(con->connector_type_id);
                                o.crtcId = crtc->crtc_id;
                                for (int k = 0; k < res->count_crtcs; ++k)
                                    if (res->crtcs[k] == crtc->crtc_id) o.crtcIndex = static_cast<uint32_t>(k);
                                o.width = crtc->mode.hdisplay;
                                o.height = crtc->mode.vdisplay;
                                uint64_t num = static_cast<uint64_t>(crtc->mode.clock) * 1000000ull;
                                uint64_t den = static_cast<uint64_t>(crtc->mode.htotal) * crtc->mode.vtotal;
                                o.refreshMhz = den ? static_cast<uint32_t>(num / den) : crtc->mode.vrefresh * 1000u;
                                dev.outputs.push_back(o);
                            }
                            drmModeFreeCrtc(crtc);
                        }
                    }
                    drmModeFreeEncoder(enc);
                }
            }
            drmModeFreeConnector(con);
        }
        drmModeFreeResources(res);
        if (!dev.outputs.empty()) out.push_back(std::move(dev));
    }
    if (n > 0) drmFreeDevices(devs, n);
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Helper process
// ---------------------------------------------------------------------------------------------------------------

std::string KmsClient::helperPath() {
    // Development builds: helper sits next to the daemon. Installed builds: libexec dir.
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = 0;
        std::string dir(self);
        dir = dir.substr(0, dir.rfind('/'));
        std::string local = dir + "/lightstop-kms";
        if (access(local.c_str(), X_OK) == 0) return local;
    }
    return std::string(LIGHTSTOP_LIBEXECDIR) + "/lightstop-kms";
}

KmsClient::~KmsClient() { stop(); }

void KmsClient::stop() {
    sock_.reset();  // EOF makes the helper exit on its own
    if (pid_ > 0) {
        int status = 0;
        for (int i = 0; i < 50; ++i) {
            if (waitpid(pid_, &status, WNOHANG) == pid_) {
                pid_ = -1;
                return;
            }
            usleep(10000);
        }
        kill(pid_, SIGKILL);
        waitpid(pid_, &status, 0);
        pid_ = -1;
    }
}

bool KmsClient::start(const std::string& cardPath, std::string& error) {
    stop();
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
        error = std::string("socketpair: ") + std::strerror(errno);
        return false;
    }
    std::string helper = helperPath();
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 3);  // dup2 clears CLOEXEC on the target
    char* argv[] = {const_cast<char*>(helper.c_str()), const_cast<char*>("serve"), const_cast<char*>(cardPath.c_str()), nullptr};
    pid_t pid = -1;
    int rc = posix_spawn(&pid, helper.c_str(), &fa, nullptr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(sv[1]);
    if (rc != 0) {
        close(sv[0]);
        error = "cannot start " + helper + ": " + std::strerror(rc);
        return false;
    }
    pid_ = pid;
    sock_.reset(sv[0]);

    // Handshake: a stale helper from another build must not be used.
    Request req{kMagic, kVersion, Op::Hello, 0};
    if (send(sock_.get(), &req, sizeof req, MSG_NOSIGNAL) != sizeof req) {
        error = "KMS helper did not start (" + helper + ")";
        stop();
        return false;
    }
    Snapshot hello{};
    ssize_t n = recv(sock_.get(), &hello, sizeof hello, 0);
    if (n < static_cast<ssize_t>(offsetof(Snapshot, outputs)) || hello.magic != kMagic || hello.version != kVersion) {
        error = "KMS helper " + helper + " is missing, failed, or from a different Lightstop version";
        stop();
        return false;
    }
    return true;
}

bool KmsClient::snapshot(KmsFrame& out, std::string& error) {
    out.fds.clear();
    if (!sock_) {
        error = "KMS helper not running";
        return false;
    }
    Request req{kMagic, kVersion, Op::Snapshot, 0};
    if (send(sock_.get(), &req, sizeof req, MSG_NOSIGNAL) != sizeof req) {
        error = "KMS helper exited";
        return false;
    }
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int) * kMaxFds)];
    iovec iov{&out.snap, sizeof out.snap};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl;
    msg.msg_controllen = sizeof ctrl;
    ssize_t n;
    do {
        n = recvmsg(sock_.get(), &msg, MSG_CMSG_CLOEXEC);
    } while (n < 0 && errno == EINTR);
    // Take ownership of every received fd first so nothing leaks on any error path below.
    for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
        size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        const int* p = reinterpret_cast<const int*>(CMSG_DATA(c));
        for (size_t i = 0; i < count; ++i) out.fds.emplace_back(p[i]);
    }
    if (n <= 0) {
        error = "KMS helper exited";
        return false;
    }
    if (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) {
        error = "KMS helper reply truncated";
        return false;
    }
    if (out.snap.magic != kMagic || out.snap.version != kVersion) {
        error = "KMS helper protocol mismatch";
        return false;
    }
    switch (out.snap.status) {
    case Status::Ok: break;
    case Status::NoPermission:
        error = "the KMS helper lacks CAP_SYS_ADMIN; run: sudo setcap cap_sys_admin+ep " + helperPath();
        return false;
    default: error = "KMS helper could not read the display state"; return false;
    }
    if (out.snap.num_outputs > kMaxOutputs || out.fds.size() != out.snap.num_fds) {
        error = "KMS helper reply inconsistent";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Vblank pacing
// ---------------------------------------------------------------------------------------------------------------

bool VblankWaiter::open(const std::string& cardPath, uint32_t crtcIndex) {
    fd_.reset(::open(cardPath.c_str(), O_RDWR | O_CLOEXEC));
    crtcIndex_ = crtcIndex;
    if (!fd_) return false;
    // Probe once: some drivers/virtual GPUs do not implement vblank events.
    drmVBlank vbl{};
    vbl.request.type = static_cast<drmVBlankSeqType>(DRM_VBLANK_RELATIVE |
                                                     ((crtcIndex_ << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK));
    vbl.request.sequence = 0;
    if (drmWaitVBlank(fd_.get(), &vbl) != 0) {
        fd_.reset();
        return false;
    }
    return true;
}

int64_t VblankWaiter::wait() {
    if (!fd_) return -1;
    drmVBlank vbl{};
    vbl.request.type = static_cast<drmVBlankSeqType>(DRM_VBLANK_RELATIVE |
                                                     ((crtcIndex_ << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK));
    vbl.request.sequence = 1;
    if (drmWaitVBlank(fd_.get(), &vbl) != 0) return -1;
    return static_cast<int64_t>(vbl.reply.tval_sec) * 1000000 + vbl.reply.tval_usec;
}

}  // namespace ls
