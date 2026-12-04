// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "paths.hpp"

#include "../common/util.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <cstdlib>
#include <fstream>

namespace ls {

namespace {

constexpr const char* kDefaultSharedDir = "/home/replay";

bool isDir(const std::string& p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool exists(const std::string& p) {
    struct stat st{};
    return lstat(p.c_str(), &st) == 0;
}

// "Lightstop's" folder: the marker says either this user's uid (created by Lightstop for one user) or "shared"
// (created by the package for every user: root-owned, mode 1777, like /tmp). Either way it must be writable.
bool ownedByUs(const std::string& dir) {
    std::ifstream in(dir + "/" + clipsMarkerName());
    std::string first;
    if (!(in >> first)) return false;
    if (access(dir.c_str(), W_OK) != 0) return false;
    if (first == "shared") return true;
    char* end = nullptr;
    unsigned long uid = std::strtoul(first.c_str(), &end, 10);
    return end && *end == 0 && uid == getuid();
}

void writeMarker(const std::string& dir) {
    std::ofstream out(dir + "/" + clipsMarkerName());
    out << getuid() << "\n# This folder was created by Lightstop for the user with this uid.\n";
}

// Creates the shared folder only where the user may (some single-user setups have a writable /home). Lightstop
// never asks for privileges: on normal systems the package creates /home/replay at install time.
bool createShared(const std::string& sharedDir, bool /*allowPrompt*/) {
    if (mkdir(sharedDir.c_str(), 0755) != 0) return false;
    writeMarker(sharedDir);
    return true;
}

ClipsDir privateFallback(const std::string& why) {
    ClipsDir d;
    std::string home = homeDir();
    d.path = home + "/.var/replay";
    makeDirs(d.path);
    std::string link = home + "/replay";
    if (!exists(link)) {
        if (symlink(d.path.c_str(), link.c_str()) == 0) d.note = why + "; using " + d.path + " (shortcut: " + link + ")";
        else d.note = why + "; using " + d.path + " (could not create " + link + ": " + std::strerror(errno) + ")";
    } else {
        char target[4096] = {};
        ssize_t n = readlink(link.c_str(), target, sizeof target - 1);
        bool ours = n > 0 && d.path == std::string(target, static_cast<size_t>(n));
        d.note = why + "; using " + d.path + (ours ? " (shortcut: " + link + ")" : " (" + link + " already exists, no shortcut made)");
    }
    return d;
}

std::string stateFile() {
    const char* x = std::getenv("XDG_STATE_HOME");
    std::string dir = (x && *x) ? std::string(x) + "/lightstop" : homeDir() + "/.local/state/lightstop";
    makeDirs(dir);
    return dir + "/clips-dir";
}

ClipsDir remember(ClipsDir d) {
    std::ofstream(stateFile()) << d.path << "\n";
    return d;
}

}  // namespace

std::string clipsMarkerName() { return ".lightstop"; }

ClipsDir resolveClipsDir(const std::string& configured) { return resolveClipsDirFor(configured, kDefaultSharedDir, true); }

ClipsDir resolveClipsDirFor(const std::string& configured, const std::string& kSharedDir, bool allowPrompt) {
    if (!configured.empty()) {
        ClipsDir d{configured, "from config (clips_dir)"};
        if (!makeDirs(configured)) d = privateFallback("configured clips_dir " + configured + " is not usable");
        return d;
    }
    // A decision made on an earlier run sticks (no repeated permission prompts, no folder hopping).
    {
        std::ifstream in(stateFile());
        std::string prev;
        if (std::getline(in, prev) && !prev.empty() && isDir(prev) && access(prev.c_str(), W_OK) == 0) {
            if (prev != kSharedDir || ownedByUs(kSharedDir)) return {prev, prev + " (chosen on first run)"};
        }
    }
    if (isDir(kSharedDir)) {
        if (ownedByUs(kSharedDir)) return remember({kSharedDir, std::string(kSharedDir) + " (Lightstop's)"});
        return remember(privateFallback(std::string(kSharedDir) + " already exists"));
    }
    if (exists(kSharedDir)) return remember(privateFallback(std::string(kSharedDir) + " exists and is not a folder"));
    if (createShared(kSharedDir, allowPrompt)) return remember({kSharedDir, std::string("created ") + kSharedDir});
    return remember(privateFallback(std::string("could not create ") + kSharedDir));
}

}  // namespace ls
