// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — a minimal JSON writer for the control socket (the app reads it with Qt's JSON parser).
#pragma once

#include <cmath>
#include <cstdio>
#include <string>

namespace ls {

class Json {
public:
    Json& beginObject() { sep(); out_ += '{'; first_ = true; return *this; }
    Json& endObject() { out_ += '}'; first_ = false; return *this; }
    Json& beginArray() { sep(); out_ += '['; first_ = true; return *this; }
    Json& endArray() { out_ += ']'; first_ = false; return *this; }
    Json& key(const std::string& k) {
        sep();
        str(k);
        out_ += ':';
        first_ = true;  // the value that follows needs no comma
        return *this;
    }
    Json& value(const std::string& v) { sep(); str(v); return *this; }
    Json& value(const char* v) { return value(std::string(v ? v : "")); }
    Json& value(bool v) { sep(); out_ += v ? "true" : "false"; return *this; }
    Json& value(double v) {
        sep();
        if (!std::isfinite(v)) v = 0;
        char b[32];
        std::snprintf(b, sizeof b, "%.6g", v);
        out_ += b;
        return *this;
    }
    Json& value(int v) { return value(static_cast<double>(v)); }
    Json& value(long v) { return value(static_cast<double>(v)); }
    Json& value(unsigned long v) { return value(static_cast<double>(v)); }
    Json& value(unsigned v) { return value(static_cast<double>(v)); }
    template <typename T>
    Json& kv(const std::string& k, const T& v) { return key(k).value(v); }
    const std::string& str() const { return out_; }

private:
    void sep() {
        if (!first_) out_ += ',';
        first_ = false;
    }
    void str(const std::string& s) {
        out_ += '"';
        for (unsigned char c : s) {
            switch (c) {
                case '"': out_ += "\\\""; break;
                case '\\': out_ += "\\\\"; break;
                case '\n': out_ += "\\n"; break;
                case '\r': out_ += "\\r"; break;
                case '\t': out_ += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char b[8];
                        std::snprintf(b, sizeof b, "\\u%04x", c);
                        out_ += b;
                    } else {
                        out_ += static_cast<char>(c);
                    }
            }
        }
        out_ += '"';
    }
    std::string out_;
    bool first_ = true;
};

}  // namespace ls
