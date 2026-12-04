// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "keys.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ls {

namespace {

constexpr int kShift = 0x02000000, kCtrl = 0x04000000, kAlt = 0x08000000, kMeta = 0x10000000;
constexpr int kModMask = kShift | kCtrl | kAlt | kMeta;

struct Named {
    const char* text;  // Qt portable name
    int code;          // Qt::Key
    const char* xkb;   // XKB keysym name (GTK and the portal)
};

const Named kNamed[] = {
    {"Esc", 0x01000000, "Escape"},      {"Tab", 0x01000001, "Tab"},           {"Backspace", 0x01000003, "BackSpace"},
    {"Return", 0x01000004, "Return"},   {"Enter", 0x01000005, "KP_Enter"},    {"Ins", 0x01000006, "Insert"},
    {"Del", 0x01000007, "Delete"},      {"Pause", 0x01000008, "Pause"},       {"Print", 0x01000009, "Print"},
    {"SysReq", 0x0100000a, "Sys_Req"},  {"Home", 0x01000010, "Home"},         {"End", 0x01000011, "End"},
    {"Left", 0x01000012, "Left"},       {"Up", 0x01000013, "Up"},             {"Right", 0x01000014, "Right"},
    {"Down", 0x01000015, "Down"},       {"PgUp", 0x01000016, "Page_Up"},      {"PgDown", 0x01000017, "Page_Down"},
    {"CapsLock", 0x01000024, "Caps_Lock"}, {"NumLock", 0x01000025, "Num_Lock"}, {"ScrollLock", 0x01000026, "Scroll_Lock"},
    {"Menu", 0x01000055, "Menu"},       {"Space", 0x20, "space"},
    {"-", '-', "minus"},   {"=", '=', "equal"},     {"[", '[', "bracketleft"}, {"]", ']', "bracketright"},
    {";", ';', "semicolon"}, {"'", '\'', "apostrophe"}, {",", ',', "comma"}, {".", '.', "period"},
    {"/", '/', "slash"},   {"\\", '\\', "backslash"}, {"`", '`', "grave"},    {"+", '+', "plus"},
};

// Accepted spellings beyond Qt's own.
const struct {
    const char* alias;
    const char* text;
} kAliases[] = {{"escape", "Esc"}, {"insert", "Ins"}, {"delete", "Del"}, {"pageup", "PgUp"}, {"pagedown", "PgDown"},
                {"page_up", "PgUp"}, {"page_down", "PgDown"}, {"printscreen", "Print"}, {"backspace", "Backspace"}};

bool ieq(const std::string& a, const char* b) {
    if (a.size() != std::strlen(b)) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

int keyFromName(const std::string& n) {
    if (n.size() == 1) {
        unsigned char c = static_cast<unsigned char>(n[0]);
        if (std::isalpha(c)) return std::toupper(c);
        if (std::isdigit(c)) return c;
    }
    if ((n[0] == 'F' || n[0] == 'f') && n.size() <= 3 && n.size() >= 2) {
        int f = std::atoi(n.c_str() + 1);
        if (f >= 1 && f <= 35 && std::to_string(f) == n.substr(1)) return 0x01000030 + f - 1;
    }
    for (const auto& k : kNamed)
        if (ieq(n, k.text)) return k.code;
    for (const auto& a : kAliases)
        if (ieq(n, a.alias)) return keyFromName(a.text);
    return 0;
}

std::string nameFromKey(int key, bool xkb) {
    if (key >= 'A' && key <= 'Z') return std::string(1, static_cast<char>(xkb ? std::tolower(key) : key));
    if (key >= '0' && key <= '9') return std::string(1, static_cast<char>(key));
    if (key >= 0x01000030 && key <= 0x01000052) return "F" + std::to_string(key - 0x01000030 + 1);
    for (const auto& k : kNamed)
        if (k.code == key) return xkb ? k.xkb : k.text;
    return {};
}

// Splits "Ctrl+Alt++" into {"Ctrl","Alt","+"}.
std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '+' && !cur.empty()) {
            out.push_back(cur);
            cur.clear();
        } else if (c != ' ') {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

}  // namespace

int keyCodeFromText(const std::string& text) {
    auto parts = split(text);
    if (parts.empty()) return 0;
    int mods = 0;
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        const std::string& p = parts[i];
        if (ieq(p, "ctrl") || ieq(p, "control")) mods |= kCtrl;
        else if (ieq(p, "alt")) mods |= kAlt;
        else if (ieq(p, "shift")) mods |= kShift;
        else if (ieq(p, "meta") || ieq(p, "super") || ieq(p, "win") || ieq(p, "logo")) mods |= kMeta;
        else return 0;
    }
    int key = keyFromName(parts.back());
    return key ? (mods | key) : 0;
}

std::string keyTextFromCode(int code) {
    std::string key = nameFromKey(code & ~kModMask, false);
    if (key.empty()) return {};
    std::string s;
    if (code & kCtrl) s += "Ctrl+";
    if (code & kAlt) s += "Alt+";
    if (code & kShift) s += "Shift+";
    if (code & kMeta) s += "Meta+";
    return s + key;
}

std::string normalizeKeyText(const std::string& text, bool& ok) {
    std::string t;
    for (char c : text)
        if (c != ' ') t += c;
    ok = true;
    if (t.empty() || ieq(t, "none")) return {};
    int code = keyCodeFromText(t);
    if (!code) {
        ok = false;
        return {};
    }
    return keyTextFromCode(code);
}

std::string gtkAccelFromText(const std::string& text) {
    int code = keyCodeFromText(text);
    if (!code) return {};
    std::string key = nameFromKey(code & ~kModMask, true);
    if (key.empty()) return {};
    std::string s;
    if (code & kCtrl) s += "<Control>";
    if (code & kAlt) s += "<Alt>";
    if (code & kShift) s += "<Shift>";
    if (code & kMeta) s += "<Super>";
    return s + key;
}

std::string portalTriggerFromText(const std::string& text) {
    int code = keyCodeFromText(text);
    if (!code) return {};
    std::string key = nameFromKey(code & ~kModMask, true);
    if (key.empty()) return {};
    std::string s;
    if (code & kCtrl) s += "CTRL+";
    if (code & kAlt) s += "ALT+";
    if (code & kShift) s += "SHIFT+";
    if (code & kMeta) s += "LOGO+";
    return s + key;
}

}  // namespace ls
