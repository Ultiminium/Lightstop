// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — where clips are saved.
//
// Rule (product decision):
//   1. clips_dir set in the config            -> that folder.
//   2. /home/replay does not exist             -> create it (owned by the user) and use it.
//   3. /home/replay exists and is Lightstop's  -> use it. "Lightstop's" = it carries the marker file
//      (.lightstop) saying "shared" (created by the package for all users) or naming this user's uid.
//   4. /home/replay exists otherwise           -> ~/.var/replay, plus a ~/replay symlink pointing to it.
// Lightstop itself never asks for privileges. /home is normally root-owned, so the package creates /home/replay
// (root, mode 1777, marker "shared") at install time; if it is missing at runtime and /home is not writable,
// rule 4 applies.
#pragma once

#include <string>

namespace ls {

struct ClipsDir {
    std::string path;
    std::string note;  // human-readable explanation of how it was chosen
};

ClipsDir resolveClipsDir(const std::string& configured);

// Test seam: the same rule with a different shared folder.
ClipsDir resolveClipsDirFor(const std::string& configured, const std::string& sharedDir, bool allowPrompt);

// Marker contents for a folder Lightstop created for `uid`.
std::string clipsMarkerName();

}  // namespace ls
