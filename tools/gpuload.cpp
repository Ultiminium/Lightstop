// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
// gpuload — GPU-bound load generator for measuring Lightstop's FPS cost.
// Renders a heavy fragment shader into an offscreen 2560x1440 target as fast as possible and reports frames/s.
// usage: gpuload [seconds] [/dev/dri/renderDN]
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <fcntl.h>
#include <gbm.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

static const char* kVs = "#version 300 es\nvoid main(){vec2 p=vec2(float(gl_VertexID&1),float(gl_VertexID>>1));gl_Position=vec4(p*2.0-1.0,0,1);}";
// Iterated domain warping: ALU-bound like a heavy game shader, no textures.
static const char* kFs = R"(#version 300 es
precision highp float;
uniform float t; out vec4 o;
void main(){
  vec2 p = gl_FragCoord.xy / 1440.0;
  vec3 c = vec3(0.0);
  for (int i = 0; i < 360; ++i) {
    p = vec2(sin(p.y * 3.1 + t + float(i) * 0.1), cos(p.x * 2.7 - t)) + p * 0.9;
    c += 0.02 * vec3(sin(p.x), cos(p.y), sin(p.x + p.y));
  }
  o = vec4(c, 1.0);
})";

int main(int argc, char** argv) {
    double seconds = argc > 1 ? atof(argv[1]) : 20;
    const char* node = argc > 2 ? argv[2] : "/dev/dri/renderD128";
    int fd = open(node, O_RDWR | O_CLOEXEC);
    gbm_device* gbm = gbm_create_device(fd);
    auto getDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay d = getDisplay(EGL_PLATFORM_GBM_KHR, gbm, nullptr);
    eglInitialize(d, nullptr, nullptr);
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    EGLContext c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ca);
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c);
    GLuint vs = glCreateShader(GL_VERTEX_SHADER), fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vs, 1, &kVs, nullptr); glCompileShader(vs);
    glShaderSource(fs, 1, &kFs, nullptr); glCompileShader(fs);
    GLuint p = glCreateProgram(); glAttachShader(p, vs); glAttachShader(p, fs); glLinkProgram(p); glUseProgram(p);
    GLint tl = glGetUniformLocation(p, "t");
    GLuint tex, fbo, vao;
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2560, 1440);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glViewport(0, 0, 2560, 1440);
    using clk = std::chrono::steady_clock;
    // warm-up
    for (int i = 0; i < 30; ++i) { glUniform1f(tl, i * 0.01f); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); glFinish(); }
    auto start = clk::now();
    long frames = 0;
    while (std::chrono::duration<double>(clk::now() - start).count() < seconds) {
        glUniform1f(tl, frames * 0.01f);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();  // one frame = one complete GPU frame, like a game presenting
        ++frames;
    }
    double el = std::chrono::duration<double>(clk::now() - start).count();
    printf("%.1f\n", frames / el);
    return 0;
}
