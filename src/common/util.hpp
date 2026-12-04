// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — small shared utilities: logging, clocks, RAII fd, paths.
#pragma once

#include <unistd.h>

#include <cstdint>
#include <ctime>
#include <string>
#include <utility>

namespace ls {

enum class LogLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };

void setLogLevel(LogLevel l);
LogLevel logLevel();
void logf(LogLevel l, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

#define LS_DEBUG(...) ::ls::logf(::ls::LogLevel::Debug, __VA_ARGS__)
#define LS_INFO(...) ::ls::logf(::ls::LogLevel::Info, __VA_ARGS__)
#define LS_WARN(...) ::ls::logf(::ls::LogLevel::Warn, __VA_ARGS__)
#define LS_ERROR(...) ::ls::logf(::ls::LogLevel::Error, __VA_ARGS__)

// CLOCK_MONOTONIC in microseconds: the single time base of every captured video frame and audio sample.
inline int64_t monotonicUs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_(fd) {}
    ~UniqueFd() { reset(); }
    UniqueFd(UniqueFd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    UniqueFd& operator=(UniqueFd&& o) noexcept {
        if (this != &o) {
            reset();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }
    explicit operator bool() const { return fd_ >= 0; }
    void reset(int fd = -1) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

std::string fourccToString(uint32_t fourcc);
std::string homeDir();
std::string runtimeDir();   // $XDG_RUNTIME_DIR, or /tmp/lightstop-<uid>
std::string configDir();    // $XDG_CONFIG_HOME/lightstop
std::string expandHome(const std::string& path);
std::string controlSocketPath();
bool makeDirs(const std::string& path, unsigned mode = 0755);

}  // namespace ls
