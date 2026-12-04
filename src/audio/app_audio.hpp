// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — audio of chosen applications only.
//
// One PipeWire input node ("Lightstop app audio") that nothing connects automatically; Lightstop links the
// playback streams of the chosen apps into it, port by port, and keeps the links in step as apps open and close
// streams. PipeWire mixes everything linked into one stereo track.
#pragma once

#include "pw_capture.hpp"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_registry;
struct pw_stream;
struct pw_proxy;
struct spa_dict;
struct spa_hook;

namespace ls {

struct AudioStreamInfo {
    uint32_t nodeId = 0;
    int pid = 0;
    std::string binary;   // application.process.binary
    std::string appName;  // application.name
    std::string sandbox;  // Flatpak instance id (pipewire.access.portal.instance_id); `pid` is then inside it
};

class AppAudioCapture {
public:
    using Matcher = std::function<bool(const AudioStreamInfo&)>;

    AppAudioCapture();
    ~AppAudioCapture();
    AppAudioCapture(const AppAudioCapture&) = delete;
    AppAudioCapture& operator=(const AppAudioCapture&) = delete;

    bool start(Matcher matcher, PwCapture::Callback cb, std::string& error);
    void stop();
    // New rules (apps chosen, windows opened/closed): re-links everything.
    void setMatcher(Matcher matcher);

    // Internal: PipeWire callbacks.
    struct Node {
        int pid = 0;
        std::string binary, appName, sandbox;
        bool playback = false, ready = false;
        pw_proxy* proxy = nullptr;
        std::shared_ptr<spa_hook> hook;
        void* owner = nullptr;
        uint32_t id = 0;
    };
    struct Port { uint32_t node = 0; bool output = false; std::string channel; };
    void onGlobal(uint32_t id, const char* type, const spa_dict* props);
    void onGlobalRemove(uint32_t id);
    void reconcile();
    pw_stream* stream() const { return stream_; }
    const PwCapture::Callback& callback() const { return cb_; }

private:
    pw_thread_loop* loop_ = nullptr;
    pw_context* ctx_ = nullptr;
    pw_core* core_ = nullptr;
    pw_registry* registry_ = nullptr;
    pw_stream* stream_ = nullptr;
    void* registryHook_ = nullptr;  // spa_hook, heap so the header needs no SPA includes
    void* streamHook_ = nullptr;
    PwCapture::Callback cb_;
    Matcher matcher_;
    std::map<uint32_t, Node> nodes_;
    std::map<uint32_t, Port> ports_;
    std::map<std::pair<uint32_t, uint32_t>, pw_proxy*> links_;  // (output port, our input port) -> link
};

}  // namespace ls
