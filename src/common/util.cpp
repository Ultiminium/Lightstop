// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "util.hpp"

#include <pwd.h>
#include <sys/stat.h>

#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace ls {

namespace {
std::atomic<LogLevel> gLevel{LogLevel::Info};
std::mutex gLogMutex;
}  // namespace

void setLogLevel(LogLevel l) { gLevel = l; }
LogLevel logLevel() { return gLevel; }

void logf(LogLevel l, const char* fmt, ...) {
    if (l < gLevel.load()) return;
    static const char* tags[] = {"debug", "info", "warn", "error"};
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tm t;
    localtime_r(&ts.tv_sec, &t);
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    std::lock_guard lk(gLogMutex);
    std::fprintf(stderr, "%02d:%02d:%02d.%03ld [%s] %s\n", t.tm_hour, t.tm_min, t.tm_sec, ts.tv_nsec / 1000000,
                 tags[static_cast<int>(l)], msg);
}

std::string fourccToString(uint32_t f) {
    std::string s(4, '?');
    for (int i = 0; i < 4; ++i) {
        char c = static_cast<char>((f >> (8 * i)) & 0xff);
        if (c >= 32 && c < 127) s[i] = c;
    }
    return s;
}

std::string homeDir() {
    if (const char* h = std::getenv("HOME"); h && *h) return h;
    if (passwd* pw = getpwuid(getuid())) return pw->pw_dir;
    return "/";
}

std::string runtimeDir() {
    if (const char* r = std::getenv("XDG_RUNTIME_DIR"); r && *r) return r;
    std::string d = "/tmp/lightstop-" + std::to_string(getuid());
    mkdir(d.c_str(), 0700);
    return d;
}

std::string configDir() {
    if (const char* c = std::getenv("XDG_CONFIG_HOME"); c && *c) return std::string(c) + "/lightstop";
    return homeDir() + "/.config/lightstop";
}

std::string expandHome(const std::string& p) {
    if (p == "~") return homeDir();
    if (p.rfind("~/", 0) == 0) return homeDir() + p.substr(1);
    return p;
}

std::string controlSocketPath() { return runtimeDir() + "/lightstop.sock"; }

bool makeDirs(const std::string& path, unsigned mode) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        if (j > i) {
            cur += path.substr(i, j - i);
            if (mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) return false;
            cur += '/';
        }
        i = j + 1;
    }
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

}  // namespace ls
