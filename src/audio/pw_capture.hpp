// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// Lightstop — PipeWire audio capture (desktop output monitor, or a microphone).
//
// PipeWire's adapter converts whatever the device runs at into 48 kHz stereo float32, and follows the user's
// default device when it changes (headphones plugged in, Bluetooth connected...). Every buffer is stamped with
// the CLOCK_MONOTONIC time its first sample was captured, the same clock video frames use.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct pw_thread_loop;
struct pw_stream;

namespace ls {

constexpr int kAudioRate = 48000;
constexpr int kAudioChannels = 2;

class PwCapture {
public:
    enum class Source { Desktop, Microphone };
    // Interleaved float32 stereo; captureUs = capture time of samples[0] on CLOCK_MONOTONIC.
    using Callback = std::function<void(const float* samples, int frames, int64_t captureUs)>;

    PwCapture();
    ~PwCapture();
    PwCapture(const PwCapture&) = delete;
    PwCapture& operator=(const PwCapture&) = delete;

    // target: empty = follow the default device; otherwise a PipeWire node name.
    bool start(Source src, const std::string& target, Callback cb, std::string& error);
    void stop();

private:
    static void onProcess(void* data);
    static void onStateChanged(void* data, int old, int state, const char* error);

    pw_thread_loop* loop_ = nullptr;
    pw_stream* stream_ = nullptr;
    Callback cb_;
    Source src_ = Source::Desktop;
};

struct AudioDevice {
    std::string name;         // node.name: what the config stores and capture targets
    std::string description;  // what people see ("Speakers - Built-in Audio")
    bool output = false;      // a playback device (desktop audio is captured from its monitor) vs. an input
};

// The current playback and input devices. Empty if PipeWire is unreachable.
std::vector<AudioDevice> listAudioDevices(int timeoutMs = 1500);

// Dequeues one buffer of `stream` (F32 stereo), stamps it and hands it to `cb`.
void pwDeliverAudio(pw_stream* stream, const PwCapture::Callback& cb);

// PipeWire must be initialised once per process.
void pwGlobalInit();

}  // namespace ls
