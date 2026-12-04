// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — hotkey names.
//
// Lightstop stores a hotkey as text in Qt's portable form ("Alt+Shift+F10"): what the app's key recorder produces
// and what people can type in the config. The desktops each want their own form: KDE takes Qt key codes, GNOME
// takes GTK accelerators ("<Alt><Shift>F10"), the XDG portal takes "ALT+SHIFT+F10" with XKB key names.
#pragma once

#include <string>

namespace ls {

// Canonical text ("Ctrl+Alt+Shift+Meta+Key"), "" for none, or "" with ok=false when the text is not a hotkey.
std::string normalizeKeyText(const std::string& text, bool& ok);
// Qt key code (modifiers | key); 0 for none or invalid.
int keyCodeFromText(const std::string& text);
std::string keyTextFromCode(int code);
// "" when the key has no GTK/XKB name Lightstop knows.
std::string gtkAccelFromText(const std::string& text);
std::string portalTriggerFromText(const std::string& text);

}  // namespace ls
