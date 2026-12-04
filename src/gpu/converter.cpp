// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL
// was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
// SPDX-License-Identifier: MPL-2.0. Copyright (c) 2026 Ultiminium.
#include "converter.hpp"

#define EGL_EGLEXT_PROTOTYPES 0
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <cmath>
#include <cstring>

#ifndef EGL_CONTEXT_PRIORITY_LEVEL_IMG
#define EGL_CONTEXT_PRIORITY_LEVEL_IMG 0x3100
#define EGL_CONTEXT_PRIORITY_HIGH_IMG 0x3101
#endif

namespace ls {

using namespace proto;

namespace {

PFNEGLGETPLATFORMDISPLAYEXTPROC pGetPlatformDisplay;
PFNEGLCREATEIMAGEKHRPROC pCreateImage;
PFNEGLDESTROYIMAGEKHRPROC pDestroyImage;
PFNGLEGLIMAGETARGETTEXTURE2DOESPROC pImageTargetTexture;

bool hasExt(const char* list, const char* ext) {
    if (!list) return false;
    size_t n = std::strlen(ext);
    for (const char* p = list; (p = std::strstr(p, ext)); p += n)
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return true;
    return false;
}

bool isYuvFormat(uint32_t f) {
    switch (f) {
    case DRM_FORMAT_NV12: case DRM_FORMAT_NV21: case DRM_FORMAT_NV16: case DRM_FORMAT_NV24:
    case DRM_FORMAT_P010: case DRM_FORMAT_P012: case DRM_FORMAT_P016:
    case DRM_FORMAT_YUV420: case DRM_FORMAT_YVU420: case DRM_FORMAT_YUV422: case DRM_FORMAT_YUV444:
    case DRM_FORMAT_YUYV: case DRM_FORMAT_YVYU: case DRM_FORMAT_UYVY: case DRM_FORMAT_VYUY:
    case DRM_FORMAT_AYUV: case DRM_FORMAT_XYUV8888: case DRM_FORMAT_Y410: case DRM_FORMAT_Y416:
        return true;
    default: return false;
    }
}

// Formats with no alpha channel, or whose alpha the display engine ignores on these planes.
bool isOpaqueFormat(uint32_t f) {
    switch (f) {
    case DRM_FORMAT_XRGB8888: case DRM_FORMAT_XBGR8888: case DRM_FORMAT_RGBX8888: case DRM_FORMAT_BGRX8888:
    case DRM_FORMAT_XRGB2101010: case DRM_FORMAT_XBGR2101010: case DRM_FORMAT_RGBX1010102: case DRM_FORMAT_BGRX1010102:
    case DRM_FORMAT_XRGB16161616: case DRM_FORMAT_XBGR16161616: case DRM_FORMAT_XRGB16161616F:
    case DRM_FORMAT_XBGR16161616F: case DRM_FORMAT_RGB565: case DRM_FORMAT_BGR565: case DRM_FORMAT_RGB888:
    case DRM_FORMAT_BGR888: case DRM_FORMAT_XRGB1555: case DRM_FORMAT_XRGB4444:
        return true;
    default: return isYuvFormat(f);
    }
}

double s3132ToDouble(uint64_t v) {
    // sign-magnitude S31.32
    double mag = static_cast<double>(v & ~(1ull << 63)) / 4294967296.0;
    return (v >> 63) ? -mag : mag;
}

GLuint compile(GLenum type, const char* src, std::string& error) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096] = {};
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        error = std::string("shader compile failed: ") + log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link(const char* vs, const char* fs, std::string& error) {
    GLuint v = compile(GL_VERTEX_SHADER, vs, error);
    if (!v) return 0;
    GLuint f = compile(GL_FRAGMENT_SHADER, fs, error);
    if (!f) {
        glDeleteShader(v);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096] = {};
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        error = std::string("shader link failed: ") + log;
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

// ------------------------------------------------------------------------------------------------------------
// Shaders
// ------------------------------------------------------------------------------------------------------------

// Shared colour math. Constants are the published ones (SMPTE ST 2084, ARIB STD-B67 / BT.2100, IEC 61966-2-1,
// BT.2020, kernel drm_colorop curve definitions).
const char* kColorLib = R"GLSL(
float pqEotf1(float e) {            // PQ signal -> linear, 1.0 = 10000 cd/m2
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float p = pow(clamp(e, 0.0, 1.0), 1.0 / m2);
    return pow(max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}
float pqInv1(float y) {             // linear (1.0 = 10000 cd/m2) -> PQ signal
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float p = pow(clamp(y, 0.0, 1.0), m1);
    return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);
}
vec3 pqEotf(vec3 e) { return vec3(pqEotf1(e.r), pqEotf1(e.g), pqEotf1(e.b)); }
vec3 pqInv(vec3 y) { return vec3(pqInv1(y.r), pqInv1(y.g), pqInv1(y.b)); }
float srgbEotf1(float v) { return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
float srgbInv1(float v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055; }
vec3 srgbEotf(vec3 c) { return vec3(srgbEotf1(c.r), srgbEotf1(c.g), srgbEotf1(c.b)); }
vec3 srgbInv(vec3 c) { c = max(c, 0.0); return vec3(srgbInv1(c.r), srgbInv1(c.g), srgbInv1(c.b)); }
float bt2020InvOetf1(float e) { return e < 0.08124 ? e / 4.5 : pow((e + 0.0993) / 1.0993, 1.0 / 0.45); }
float bt2020Oetf1(float l) { return l < 0.018 ? 4.5 * l : 1.0993 * pow(l, 0.45) - 0.0993; }
float hlgInvOetf1(float e) {        // HLG signal -> scene linear [0,1]
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    return e <= 0.5 ? e * e / 3.0 : (exp((e - c) / a) + b) / 12.0;
}
float hlgOetf1(float l) {
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    return l <= 1.0 / 12.0 ? sqrt(3.0 * l) : a * log(12.0 * l - b) + c;
}
const mat3 kBt709To2020 = mat3(0.627404, 0.069097, 0.016391,   // column-major
                               0.329283, 0.919541, 0.088013,
                               0.043313, 0.011362, 0.895595);
const mat3 kBt2020To709 = mat3(1.660491, -0.124550, -0.018151,
                               -0.587641, 1.132900, -0.100579,
                               -0.072850, -0.008349, 1.118730);

uniform highp sampler2D uLut;       // 1D LUTs, one per row, RGB32F, sampled with linear interpolation by hand
vec3 lut1d(int row, int size, vec3 c) {
    vec3 x = clamp(c, 0.0, 1.0) * float(size - 1);
    ivec3 i0 = ivec3(floor(x));
    ivec3 i1 = min(i0 + 1, size - 1);
    vec3 f = x - vec3(i0);
    vec3 o;
    o.r = mix(texelFetch(uLut, ivec2(i0.r, row), 0).r, texelFetch(uLut, ivec2(i1.r, row), 0).r, f.r);
    o.g = mix(texelFetch(uLut, ivec2(i0.g, row), 0).g, texelFetch(uLut, ivec2(i1.g, row), 0).g, f.g);
    o.b = mix(texelFetch(uLut, ivec2(i0.b, row), 0).b, texelFetch(uLut, ivec2(i1.b, row), 0).b, f.b);
    return o;
}
)GLSL";

const char* kCompositeVs = R"GLSL(#version 300 es
precision highp float;
uniform vec4 uDst;        // destination rect in pixels: x0, y0, x1, y1 (top-left origin)
uniform vec2 uViewport;
uniform vec2 uSrc[4];     // texture coordinates for dest corners TL, TR, BL, BR (rotation/reflection applied)
out vec2 vUv;
void main() {
    int id = gl_VertexID;                         // triangle strip: TL, TR, BL, BR
    vec2 corner = vec2(float(id & 1), float(id >> 1));
    vec2 px = mix(uDst.xy, uDst.zw, corner);
    // Row 0 of the composite texture is the top row of the picture (matches the encoder surface memory order).
    gl_Position = vec4(px / uViewport * 2.0 - 1.0, 0.0, 1.0);
    vUv = uSrc[id];
}
)GLSL";

const char* kCompositeFsHead = R"GLSL(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
precision highp sampler3D;
)GLSL";

const char* kCompositeFsBody = R"GLSL(
uniform samplerExternalOES uTex;
uniform sampler3D uLut3d;
uniform float uAlpha;
uniform int uBlend;        // 0 premultiplied, 1 coverage, 2 none
uniform int uOpaque;
uniform int uNumOps;
uniform int uOpType[8];
uniform int uOpCurve[8];
uniform int uOpLutRow[8];
uniform int uOpLutSize[8];
uniform float uOpMul[8];
uniform vec4 uOpMat[24];   // 3 rows of a 3x4 matrix per op
in vec2 vUv;
out vec4 fragColor;

vec3 curve1d(int t, vec3 c) {
    if (t == 0) return srgbEotf(c);
    if (t == 1) return srgbInv(c);
    if (t == 2) return pqEotf(c) * 125.0;          // PQ 125: 1.0 = 80 cd/m2
    if (t == 3) return pqInv(c / 125.0);
    if (t == 4) return vec3(bt2020InvOetf1(c.r), bt2020InvOetf1(c.g), bt2020InvOetf1(c.b));
    if (t == 5) return vec3(bt2020Oetf1(c.r), bt2020Oetf1(c.g), bt2020Oetf1(c.b));
    if (t == 6) return pow(max(c, 0.0), vec3(2.2));
    if (t == 7) return pow(max(c, 0.0), vec3(1.0 / 2.2));
    return c;
}

vec3 lut3d(int n, vec3 c) {
    vec3 x = clamp(c, 0.0, 1.0) * float(n - 1);
    ivec3 b = ivec3(floor(x));
    ivec3 e = min(b + 1, n - 1);
    vec3 f = x - vec3(b);
    vec3 c000 = texelFetch(uLut3d, ivec3(b.x, b.y, b.z), 0).rgb, c100 = texelFetch(uLut3d, ivec3(e.x, b.y, b.z), 0).rgb;
    vec3 c010 = texelFetch(uLut3d, ivec3(b.x, e.y, b.z), 0).rgb, c110 = texelFetch(uLut3d, ivec3(e.x, e.y, b.z), 0).rgb;
    vec3 c001 = texelFetch(uLut3d, ivec3(b.x, b.y, e.z), 0).rgb, c101 = texelFetch(uLut3d, ivec3(e.x, b.y, e.z), 0).rgb;
    vec3 c011 = texelFetch(uLut3d, ivec3(b.x, e.y, e.z), 0).rgb, c111 = texelFetch(uLut3d, ivec3(e.x, e.y, e.z), 0).rgb;
    return mix(mix(mix(c000, c100, f.x), mix(c010, c110, f.x), f.y), mix(mix(c001, c101, f.x), mix(c011, c111, f.x), f.y), f.z);
}

void main() {
    vec4 c = texture(uTex, vUv);
    if (uOpaque == 1 || uBlend == 2) c.a = 1.0;
    // Plane colour pipeline operates on non-premultiplied colour.
    if (uNumOps > 0) {
        vec3 rgb = (uBlend == 0 && c.a > 0.0) ? c.rgb / c.a : c.rgb;
        for (int i = 0; i < 8; ++i) {
            if (i >= uNumOps) break;
            int t = uOpType[i];
            if (t == 0) rgb = curve1d(uOpCurve[i], rgb);
            else if (t == 1) rgb = lut1d(uOpLutRow[i], uOpLutSize[i], rgb);
            else if (t == 2) {
                vec4 r0 = uOpMat[i * 3], r1 = uOpMat[i * 3 + 1], r2 = uOpMat[i * 3 + 2];
                rgb = vec3(dot(r0.xyz, rgb) + r0.w, dot(r1.xyz, rgb) + r1.w, dot(r2.xyz, rgb) + r2.w);
            } else if (t == 3) rgb *= uOpMul[i];
            else if (t == 4) rgb = lut3d(uOpLutSize[i], rgb);
        }
        c.rgb = (uBlend == 0) ? rgb * c.a : rgb;
    }
    if (uBlend == 1) c.rgb *= c.a;  // coverage: premultiply now
    fragColor = c * uAlpha;
}
)GLSL";

const char* kFullscreenVs = R"GLSL(#version 300 es
precision highp float;
void main() {
    vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

const char* kConvertFsHead = R"GLSL(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
)GLSL";

const char* kConvertFsBody = R"GLSL(
uniform highp sampler2D uComp;   // composited planes, output resolution, row 0 = top
// Direct path (one opaque full-screen plane + optional cursor): sample the framebuffers themselves, no composite.
uniform int uDirect;
uniform samplerExternalOES uPrimary;
uniform samplerExternalOES uCursor;
uniform vec2 uOutSize;           // output pixels
uniform vec2 uModeScale;         // mode pixels per output pixel
uniform int uHasCursor;
uniform vec4 uCurRect;           // cursor destination in mode pixels: x, y, w, h
uniform vec4 uCurUv;             // cursor source in texture coords: u0, v0, du, dv
uniform int uCurBlend;           // 0 premultiplied, 1 coverage, 2 none
uniform float uCurAlpha;

vec3 scenePixel(ivec2 p) {
    if (uDirect == 0) return texelFetch(uComp, p, 0).rgb;
    vec2 centre = vec2(p) + 0.5;
    vec3 c = texture(uPrimary, centre / uOutSize).rgb;
    if (uHasCursor == 1) {
        vec2 q = (centre * uModeScale - uCurRect.xy) / uCurRect.zw;
        if (q.x >= 0.0 && q.y >= 0.0 && q.x < 1.0 && q.y < 1.0) {
            vec4 k = texture(uCursor, uCurUv.xy + q * uCurUv.zw);
            if (uCurBlend == 2) k.a = 1.0;
            else if (uCurBlend == 1) k.rgb *= k.a;
            k *= uCurAlpha;
            c = k.rgb + c * (1.0 - k.a);
        }
    }
    return c;
}
uniform int uDegammaRow, uDegammaSize, uGammaRow, uGammaSize, uHasCtm;
uniform mat3 uCtm;
uniform int uSrcTf, uOutTf;      // 0 SDR, 1 PQ, 2 HLG
uniform float uSdrWhite, uPeak;
uniform int uTenBit;
uniform int uPacked;             // 1: target is an 8-bit alias of a 16-bit plane, write low/high bytes
uniform int uPassUv;

// 16-bit code (0..65535) -> (low byte, high byte) as unorm8 values.
vec2 bytes16(float code16) {
    float v = clamp(floor(code16 + 0.5), 0.0, 65535.0);
    float hi = floor(v / 256.0);
    return vec2(v - hi * 256.0, hi) / 255.0;
}
out vec4 fragColor;

// The signal on the wire for one composited pixel.
vec3 wireSignal(ivec2 p) {
    vec3 c = scenePixel(p);
    if (uDegammaSize > 0) c = lut1d(uDegammaRow, uDegammaSize, c);
    if (uHasCtm == 1) c = uCtm * c;
    if (uGammaSize > 0) c = lut1d(uGammaRow, uGammaSize, c);
    return c;
}

// Smooth highlight roll-off for HDR -> SDR on the max channel (hue preserving). Slope 1 at the knee, asymptote 1.
vec3 toneMap(vec3 rgb, float peak) {
    float m = max(max(rgb.r, rgb.g), rgb.b);
    const float knee = 0.75;
    if (m <= knee || peak <= 1.0) return rgb;
    float x = m - knee;
    float range = 1.0 - knee;
    // Normalise so the source peak lands on (almost) 1.0: x -> range * (1 - exp(-x/range)) scaled.
    float y = knee + range * (1.0 - exp(-x / range)) / (1.0 - exp(-(peak - knee) / range));
    return rgb * (min(y, 1.0) / m);
}

// Wire signal -> target encoded R'G'B' (target primaries).
vec3 toTarget(vec3 s) {
    if (uSrcTf == uOutTf) return s;   // bit-faithful pass-through: what you see is what is recorded
    // Source to absolute linear light in BT.2020, 1.0 = 10000 cd/m2.
    vec3 lin;
    if (uSrcTf == 1) lin = pqEotf(s);
    else if (uSrcTf == 2) {
        vec3 scene = vec3(hlgInvOetf1(s.r), hlgInvOetf1(s.g), hlgInvOetf1(s.b));
        float ys = dot(scene, vec3(0.2627, 0.6780, 0.0593));
        lin = scene * pow(max(ys, 1e-6), 0.2) * 0.1;   // BT.2100 OOTF for a 1000 cd/m2 display
    } else lin = kBt709To2020 * srgbEotf(clamp(s, 0.0, 1.0)) * (uSdrWhite / 10000.0);

    if (uOutTf == 1) return pqInv(max(lin, 0.0));
    if (uOutTf == 2) {
        vec3 d = max(lin * 10.0, 0.0);   // 1.0 = 1000 cd/m2 display light, approximate inverse OOTF
        float yd = dot(d, vec3(0.2627, 0.6780, 0.0593));
        vec3 scene = d * pow(max(yd, 1e-6), -0.2 / 1.2);
        return vec3(hlgOetf1(scene.r), hlgOetf1(scene.g), hlgOetf1(scene.b));
    }
    // SDR target: relative to reference white, BT.709 primaries, tone mapped, sRGB-encoded.
    vec3 rel = kBt2020To709 * (lin * (10000.0 / uSdrWhite));
    rel = toneMap(max(rel, 0.0), uPeak / uSdrWhite);
    return srgbInv(clamp(rel, 0.0, 1.0));
}

void main() {
    // BT.709 for SDR output, BT.2020 non-constant luminance for HDR output.
    float kr = uOutTf == 0 ? 0.2126 : 0.2627;
    float kb = uOutTf == 0 ? 0.0722 : 0.0593;
    float kg = 1.0 - kr - kb;
    ivec2 o = ivec2(gl_FragCoord.xy);
    if (uPassUv == 0) {
        vec3 c = clamp(toTarget(wireSignal(o)), 0.0, 1.0);
        float y = kr * c.r + kg * c.g + kb * c.b;
        if (uTenBit == 1) {
            float code16 = floor(64.0 + 876.0 * y + 0.5) * 64.0;   // P010: 10-bit code in the top bits
            fragColor = uPacked == 1 ? vec4(bytes16(code16), 0.0, 1.0) : vec4(code16 / 65535.0, 0.0, 0.0, 1.0);
        } else {
            fragColor = vec4((16.0 + 219.0 * y) / 255.0, 0.0, 0.0, 1.0);
        }
    } else {
        // 4:2:0, chroma sited at the centre of each 2x2 block: average the four encoded pixels.
        ivec2 b = o * 2;
        ivec2 lim = textureSize(uComp, 0) - 1;
        vec3 c = clamp(toTarget(wireSignal(min(b, lim))), 0.0, 1.0)
               + clamp(toTarget(wireSignal(min(b + ivec2(1, 0), lim))), 0.0, 1.0)
               + clamp(toTarget(wireSignal(min(b + ivec2(0, 1), lim))), 0.0, 1.0)
               + clamp(toTarget(wireSignal(min(b + ivec2(1, 1), lim))), 0.0, 1.0);
        c *= 0.25;
        float y = kr * c.r + kg * c.g + kb * c.b;
        float cb = (c.b - y) / (2.0 * (1.0 - kb));
        float cr = (c.r - y) / (2.0 * (1.0 - kr));
        if (uTenBit == 1) {
            vec2 code16 = floor(512.0 + 896.0 * vec2(cb, cr) + 0.5) * 64.0;
            fragColor = uPacked == 1 ? vec4(bytes16(code16.x), bytes16(code16.y)) : vec4(code16 / 65535.0, 0.0, 1.0);
        } else {
            fragColor = vec4((128.0 + 224.0 * vec2(cb, cr)) / 255.0, 0.0, 1.0);
        }
    }
}
)GLSL";

}  // namespace

// ------------------------------------------------------------------------------------------------------------

struct GpuConverter::Import {
    EGLImage image = nullptr;
    GLuint tex = 0;
    uint64_t lastUsed = 0;
};

struct GpuConverter::Target {
    EGLImage imgY = nullptr, imgUv = nullptr;
    GLuint texY = 0, texUv = 0, fboY = 0, fboUv = 0;
    uint32_t w = 0, h = 0, uvW = 0, uvH = 0;
    bool packed = false;  // 16-bit planes written as byte pairs into 8-bit aliases
};

GpuConverter::GpuConverter() = default;

GpuConverter::~GpuConverter() {
    if (dpy_ && ctx_) {
        eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx_);
        for (auto& [_, im] : imports_) destroyImport(*im);
        imports_.clear();
        clearTargets();
        if (compFbo_) glDeleteFramebuffers(1, &compFbo_);
        if (compTex_) glDeleteTextures(1, &compTex_);
        if (lutTex_) glDeleteTextures(1, &lutTex_);
        glDeleteTextures(kMaxPlanes, lut3dTex_);
        if (vao_) glDeleteVertexArrays(1, &vao_);
        if (compositeProg_) glDeleteProgram(compositeProg_);
        if (convertYProg_) glDeleteProgram(convertYProg_);
        eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy_, ctx_);
    }
    if (dpy_) eglTerminate(dpy_);
    if (gbm_) gbm_device_destroy(gbm_);
    if (renderFd_ >= 0) close(renderFd_);
}

bool GpuConverter::init(const std::string& renderNode, std::string& error) {
    renderFd_ = open(renderNode.c_str(), O_RDWR | O_CLOEXEC);
    if (renderFd_ < 0) {
        error = "cannot open " + renderNode;
        return false;
    }
    gbm_ = gbm_create_device(renderFd_);
    if (!gbm_) {
        error = "gbm_create_device failed on " + renderNode;
        return false;
    }
    const char* clientExts = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    pGetPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (!pGetPlatformDisplay || (!hasExt(clientExts, "EGL_KHR_platform_gbm") && !hasExt(clientExts, "EGL_MESA_platform_gbm"))) {
        error = "EGL has no GBM platform support";
        return false;
    }
    dpy_ = pGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm_, nullptr);
    EGLint major = 0, minor = 0;
    if (!dpy_ || !eglInitialize(dpy_, &major, &minor)) {
        error = "eglInitialize failed";
        return false;
    }
    const char* exts = eglQueryString(dpy_, EGL_EXTENSIONS);
    for (const char* need : {"EGL_EXT_image_dma_buf_import", "EGL_EXT_image_dma_buf_import_modifiers", "EGL_KHR_surfaceless_context"}) {
        if (!hasExt(exts, need)) {
            error = std::string("EGL driver lacks ") + need;
            return false;
        }
    }
    pCreateImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
    pDestroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
    pImageTargetTexture = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    if (!pCreateImage || !pDestroyImage || !pImageTargetTexture) {
        error = "EGL image entry points missing";
        return false;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        error = "eglBindAPI(GLES) failed";
        return false;
    }
    std::vector<EGLint> attrs = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1};
    if (hasExt(exts, "EGL_IMG_context_priority")) {
        // The capture pass is tiny; high priority keeps it from waiting behind a saturated game queue.
        attrs.push_back(EGL_CONTEXT_PRIORITY_LEVEL_IMG);
        attrs.push_back(EGL_CONTEXT_PRIORITY_HIGH_IMG);
    }
    attrs.push_back(EGL_NONE);
    ctx_ = eglCreateContext(dpy_, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attrs.data());
    if (!ctx_ && attrs.size() > 5) {  // priority refused (needs CAP_SYS_NICE on some drivers): retry without
        attrs.resize(4);
        attrs.push_back(EGL_NONE);
        ctx_ = eglCreateContext(dpy_, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attrs.data());
    }
    if (!ctx_ || !eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx_)) {
        error = "cannot create a GLES 3.1 context";
        return false;
    }
    const char* glExts = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (!hasExt(glExts, "GL_OES_EGL_image_external_essl3")) {
        error = "GL driver lacks GL_OES_EGL_image_external_essl3";
        return false;
    }
    LS_INFO("gpu: %s / %s (EGL %d.%d)", glGetString(GL_VENDOR), glGetString(GL_RENDERER), major, minor);
    glGenVertexArrays(1, &vao_);
    glGenTextures(1, &lutTex_);
    glGenTextures(kMaxPlanes, lut3dTex_);
    return compileShaders(error);
}

bool GpuConverter::makeCurrent() { return dpy_ && ctx_ && eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx_); }

void GpuConverter::releaseCurrent() {
    if (dpy_) eglMakeCurrent(dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

bool GpuConverter::compileShaders(std::string& error) {
    std::string compFs = std::string(kCompositeFsHead) + kColorLib + kCompositeFsBody;
    compositeProg_ = link(kCompositeVs, compFs.c_str(), error);
    if (!compositeProg_) return false;
    std::string convFs = std::string(kConvertFsHead) + kColorLib + kConvertFsBody;
    convertYProg_ = link(kFullscreenVs, convFs.c_str(), error);
    convertUvProg_ = convertYProg_;  // one program, uPassUv selects the plane
    return convertYProg_ != 0;
}

void GpuConverter::destroyImport(Import& im) {
    if (im.tex) glDeleteTextures(1, &im.tex);
    if (im.image) pDestroyImage(dpy_, im.image);
    im = {};
}

void GpuConverter::clearTargets() {
    for (auto& [_, t] : targets_) {
        glDeleteFramebuffers(1, &t->fboY);
        glDeleteFramebuffers(1, &t->fboUv);
        glDeleteTextures(1, &t->texY);
        glDeleteTextures(1, &t->texUv);
        if (t->imgY) pDestroyImage(dpy_, t->imgY);
        if (t->imgUv) pDestroyImage(dpy_, t->imgUv);
    }
    targets_.clear();
}

std::vector<uint64_t> GpuConverter::importModifiers(uint32_t fourcc) const {
    std::vector<uint64_t> out;
    auto query = reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(eglGetProcAddress("eglQueryDmaBufModifiersEXT"));
    if (!dpy_ || !query) return out;
    EGLint n = 0;
    if (!query(dpy_, static_cast<EGLint>(fourcc), 0, nullptr, nullptr, &n) || n <= 0) return out;
    std::vector<EGLuint64KHR> mods(static_cast<size_t>(n));
    std::vector<EGLBoolean> external(static_cast<size_t>(n));
    if (!query(dpy_, static_cast<EGLint>(fourcc), n, mods.data(), external.data(), &n)) return out;
    // Every one works: frames are sampled through GL_TEXTURE_EXTERNAL_OES.
    out.assign(mods.begin(), mods.begin() + n);
    return out;
}

void GpuConverter::evictImports(uint64_t maxAge) {
    for (auto it = imports_.begin(); it != imports_.end();) {
        if (frameCounter_ - it->second->lastUsed > maxAge) {
            destroyImport(*it->second);
            it = imports_.erase(it);
        } else {
            ++it;
        }
    }
}

namespace {
EGLImage importDmabuf(EGLDisplay dpy, uint32_t fourcc, uint32_t w, uint32_t h, uint64_t modifier, int nplanes,
                      const int* fds, const uint32_t* offsets, const uint32_t* pitches, const PlaneInfo* yuvHints) {
    static const EGLint fdA[] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
    static const EGLint offA[] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
    static const EGLint pitchA[] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
    static const EGLint modLo[] = {EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
    static const EGLint modHi[] = {EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};
    std::vector<EGLint> a = {EGL_WIDTH, static_cast<EGLint>(w), EGL_HEIGHT, static_cast<EGLint>(h),
                             EGL_LINUX_DRM_FOURCC_EXT, static_cast<EGLint>(fourcc)};
    for (int i = 0; i < nplanes; ++i) {
        a.insert(a.end(), {fdA[i], fds[i], offA[i], static_cast<EGLint>(offsets[i]), pitchA[i], static_cast<EGLint>(pitches[i])});
        if (modifier != DRM_FORMAT_MOD_INVALID)
            a.insert(a.end(), {modLo[i], static_cast<EGLint>(modifier & 0xffffffff), modHi[i], static_cast<EGLint>(modifier >> 32)});
    }
    if (yuvHints && isYuvFormat(fourcc)) {
        EGLint cs = yuvHints->color_encoding == 0 ? EGL_ITU_REC601_EXT
                  : yuvHints->color_encoding == 2 ? EGL_ITU_REC2020_EXT : EGL_ITU_REC709_EXT;
        a.insert(a.end(), {EGL_YUV_COLOR_SPACE_HINT_EXT, cs, EGL_SAMPLE_RANGE_HINT_EXT,
                           yuvHints->color_range == 1 ? EGL_YUV_FULL_RANGE_EXT : EGL_YUV_NARROW_RANGE_EXT});
    }
    a.push_back(EGL_NONE);
    return pCreateImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, a.data());
}
}  // namespace

GpuConverter::Import* GpuConverter::importPlane(const KmsFrame& frame, const PlaneInfo& pl) {
    if (pl.num_fb_planes == 0 || pl.num_fb_planes > kMaxFbPlanes) return nullptr;
    int fds[kMaxFbPlanes];
    for (uint32_t i = 0; i < pl.num_fb_planes; ++i) {
        fds[i] = frame.fd(pl.fd_index[i]);
        if (fds[i] < 0) return nullptr;
    }
    // The same GEM object always re-exports as the same dma-buf, whose inode is unique while it lives.
    struct stat st{};
    if (fstat(fds[0], &st) != 0) return nullptr;
    uint64_t key = static_cast<uint64_t>(st.st_ino);
    key = key * 1099511628211ull ^ pl.fourcc;
    key = key * 1099511628211ull ^ pl.modifier;
    key = key * 1099511628211ull ^ (static_cast<uint64_t>(pl.width) << 32 | pl.height);
    for (uint32_t i = 0; i < pl.num_fb_planes; ++i)
        key = key * 1099511628211ull ^ (static_cast<uint64_t>(pl.offsets[i]) << 32 | pl.pitches[i]);

    auto it = imports_.find(key);
    if (it != imports_.end()) {
        it->second->lastUsed = frameCounter_;
        return it->second.get();
    }
    EGLImage img = importDmabuf(dpy_, pl.fourcc, pl.width, pl.height, pl.modifier, static_cast<int>(pl.num_fb_planes), fds,
                                pl.offsets, pl.pitches, &pl);
    if (!img) {
        uint64_t wkey = (static_cast<uint64_t>(pl.fourcc) << 32) ^ pl.modifier;
        if (!warnedFormats_[wkey]) {
            warnedFormats_[wkey] = true;
            LS_WARN("gpu: driver cannot import framebuffer %s modifier 0x%016llx (EGL error 0x%x); that plane is skipped",
                    fourccToString(pl.fourcc).c_str(), static_cast<unsigned long long>(pl.modifier), eglGetError());
        }
        return nullptr;
    }
    auto im = std::make_unique<Import>();
    im->image = img;
    glGenTextures(1, &im->tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, im->tex);
    pImageTargetTexture(GL_TEXTURE_EXTERNAL_OES, img);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    im->lastUsed = frameCounter_;
    Import* raw = im.get();
    imports_[key] = std::move(im);
    LS_DEBUG("gpu: imported framebuffer %ux%u %s (cache %zu)", pl.width, pl.height, fourccToString(pl.fourcc).c_str(), imports_.size());
    return raw;
}

bool GpuConverter::registerTarget(uint32_t id, const SurfaceLayers& L, std::string& error) {
    auto t = std::make_unique<Target>();
    t->w = L.y.width;
    t->h = L.y.height;
    t->uvW = L.uv.width;
    t->uvH = L.uv.height;
    t->imgY = importDmabuf(dpy_, L.y.drmFormat, L.y.width, L.y.height, L.y.modifier, 1, &L.y.fd, &L.y.offset, &L.y.pitch, nullptr);
    t->imgUv = importDmabuf(dpy_, L.uv.drmFormat, L.uv.width, L.uv.height, L.uv.modifier, 1, &L.uv.fd, &L.uv.offset, &L.uv.pitch, nullptr);
    if (!t->imgY || !t->imgUv) {
        error = "GPU driver cannot render into encoder surfaces (layer formats " + fourccToString(L.y.drmFormat) + "/" +
                fourccToString(L.uv.drmFormat) + ")";
        if (t->imgY) pDestroyImage(dpy_, t->imgY);
        if (t->imgUv) pDestroyImage(dpy_, t->imgUv);
        return false;
    }
    auto attach = [&](EGLImage img, GLuint& tex, GLuint& fbo) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        pImageTargetTexture(GL_TEXTURE_2D, img);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (st != GL_FRAMEBUFFER_COMPLETE) LS_DEBUG("gpu: encoder surface layer not renderable: fbo status 0x%x", st);
        return st == GL_FRAMEBUFFER_COMPLETE;
    };

    bool ok = attach(t->imgY, t->texY, t->fboY) && attach(t->imgUv, t->texUv, t->fboUv);
    // 16-bit render targets (R16 / GR1616) are optional in GLES. Where the driver refuses them and the surface
    // is uncompressed (linear or plain tiling, no DCC/CCS metadata that depends on the format), alias the same
    // memory as 8-bit channels (R16 -> GR88, GR1616 -> ABGR8888: identical little-endian byte layout) and write
    // each 16-bit code as its low and high byte. Exact and zero-copy.
    auto alias = [](uint32_t f) -> uint32_t {
        if (f == DRM_FORMAT_R16) return DRM_FORMAT_GR88;
        if (f == DRM_FORMAT_GR1616) return DRM_FORMAT_ABGR8888;
        return f;
    };
    auto compressed = [](uint64_t mod) {
        if (mod == DRM_FORMAT_MOD_LINEAR || mod == DRM_FORMAT_MOD_INVALID) return false;
        if ((mod >> 56) == DRM_FORMAT_MOD_VENDOR_AMD) return ((mod >> 13) & 1) != 0;  // AMD_FMT_MOD_DCC bit
        return true;  // other vendors: unknown, assume compressed
    };
    if (!ok && alias(L.y.drmFormat) != L.y.drmFormat && !compressed(L.y.modifier) && !compressed(L.uv.modifier)) {
        glDeleteFramebuffers(1, &t->fboY);
        glDeleteFramebuffers(1, &t->fboUv);
        glDeleteTextures(1, &t->texY);
        glDeleteTextures(1, &t->texUv);
        t->fboY = t->fboUv = t->texY = t->texUv = 0;
        if (t->imgY) pDestroyImage(dpy_, t->imgY);
        if (t->imgUv) pDestroyImage(dpy_, t->imgUv);
        uint32_t fy = alias(L.y.drmFormat), fuv = alias(L.uv.drmFormat);
        t->imgY = importDmabuf(dpy_, fy, L.y.width, L.y.height, L.y.modifier, 1, &L.y.fd, &L.y.offset, &L.y.pitch, nullptr);
        t->imgUv = importDmabuf(dpy_, fuv, L.uv.width, L.uv.height, L.uv.modifier, 1, &L.uv.fd, &L.uv.offset, &L.uv.pitch, nullptr);
        t->packed = true;
        ok = t->imgY && t->imgUv && attach(t->imgY, t->texY, t->fboY) && attach(t->imgUv, t->texUv, t->fboUv);
        if (ok) LS_INFO("gpu: 16-bit render targets unsupported; writing 10-bit planes through 8-bit aliases");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!ok) {
        error = "encoder surface is not renderable on this GPU (" + fourccToString(L.y.drmFormat) + ")";
        targets_[id] = std::move(t);
        // clean up through the normal path
        auto& tt = targets_[id];
        glDeleteFramebuffers(1, &tt->fboY);
        glDeleteFramebuffers(1, &tt->fboUv);
        glDeleteTextures(1, &tt->texY);
        glDeleteTextures(1, &tt->texUv);
        pDestroyImage(dpy_, tt->imgY);
        pDestroyImage(dpy_, tt->imgUv);
        targets_.erase(id);
        return false;
    }
    targets_[id] = std::move(t);
    return true;
}

bool GpuConverter::convert(const KmsFrame& frame, const OutputInfo& out, uint32_t targetId, const ConvertParams& p,
                           std::string& error) {
    auto tit = targets_.find(targetId);
    if (tit == targets_.end()) {
        error = "unknown encoder surface";
        return false;
    }
    Target& T = *tit->second;
    ++frameCounter_;

    // Composite target at output resolution, RGBA16F: holds HDR/linear values from plane pipelines losslessly.
    if (compW_ != p.outWidth || compH_ != p.outHeight) {
        if (!compTex_) glGenTextures(1, &compTex_);
        if (!compFbo_) glGenFramebuffers(1, &compFbo_);
        glBindTexture(GL_TEXTURE_2D, compTex_);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, static_cast<GLsizei>(p.outWidth), static_cast<GLsizei>(p.outHeight));
        // glTexStorage is immutable: on a size change recreate the texture.
        if (glGetError() != GL_NO_ERROR) {
            glDeleteTextures(1, &compTex_);
            glGenTextures(1, &compTex_);
            glBindTexture(GL_TEXTURE_2D, compTex_);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, static_cast<GLsizei>(p.outWidth), static_cast<GLsizei>(p.outHeight));
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, compFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, compTex_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            error = "RGBA16F render target unsupported";
            return false;
        }
        compW_ = p.outWidth;
        compH_ = p.outHeight;
    }

    // ---- LUT upload: CRTC LUTs and plane 1D LUTs share one RGB32F texture, one row each. -------------------
    struct Row { const float* data; uint32_t size; };
    std::vector<Row> rows;
    const float* lutBase = nullptr;
    void* lutMap = MAP_FAILED;
    int lutFd = frame.fd(out.lut_fd_index);
    if (lutFd >= 0 && out.lut_bytes > 0) {
        lutMap = mmap(nullptr, out.lut_bytes, PROT_READ, MAP_PRIVATE, lutFd, 0);
        if (lutMap != MAP_FAILED) lutBase = static_cast<const float*>(lutMap);
    }
    auto lutAt = [&](uint32_t offset, uint32_t entries) -> const float* {
        if (!lutBase || entries == 0 || offset + entries * 12ull > out.lut_bytes) return nullptr;
        return lutBase + offset / sizeof(float);
    };
    int degammaRow = -1, gammaRow = -1;
    // A GAMMA_LUT with no DEGAMMA_LUT and no plane colour pipeline is a correction curve on an already-encoded
    // signal (night light, calibration): it is part of the monitor, not of the content, unless asked for.
    bool anyPlaneOps = false;
    for (uint32_t i = 0; i < out.num_planes; ++i) anyPlaneOps |= out.planes[i].num_color_ops > 0;
    bool useGamma = out.gamma_size > 0 && (out.degamma_size > 0 || anyPlaneOps || p.applyCalibrationLut);
    if (const float* d = lutAt(out.degamma_offset, out.degamma_size)) {
        degammaRow = static_cast<int>(rows.size());
        rows.push_back({d, out.degamma_size});
    }
    if (useGamma) {
        if (const float* d = lutAt(out.gamma_offset, out.gamma_size)) {
            gammaRow = static_cast<int>(rows.size());
            rows.push_back({d, out.gamma_size});
        }
    }
    int planeLutRow[kMaxPlanes][kMaxColorOps];
    for (uint32_t i = 0; i < out.num_planes; ++i)
        for (uint32_t k = 0; k < out.planes[i].num_color_ops; ++k) {
            planeLutRow[i][k] = -1;
            const ColorOp& op = out.planes[i].color_ops[k];
            if (op.type == kColorOpLut1D)
                if (const float* d = lutAt(op.data_offset, op.lut_size)) {
                    planeLutRow[i][k] = static_cast<int>(rows.size());
                    rows.push_back({d, op.lut_size});
                }
        }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, lutTex_);
    if (!rows.empty()) {
        uint32_t w = 0;
        for (auto& r : rows) w = std::max(w, r.size);
        std::vector<float> buf(static_cast<size_t>(w) * rows.size() * 3, 0.0f);
        for (size_t r = 0; r < rows.size(); ++r) std::memcpy(&buf[r * w * 3], rows[r].data, rows[r].size * 12);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, static_cast<GLsizei>(w), static_cast<GLsizei>(rows.size()), 0, GL_RGB, GL_FLOAT, buf.data());
    } else {
        const float zero[3] = {0, 0, 0};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB32F, 1, 1, 0, GL_RGB, GL_FLOAT, zero);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    // ---- Direct path? One opaque, unrotated, full-screen plane without colour ops, plus at most a cursor. ------
    const PlaneInfo* base = nullptr;
    const PlaneInfo* cursor = nullptr;
    bool direct = true;
    for (uint32_t i = 0; i < out.num_planes && direct; ++i) {
        const PlaneInfo& pl = out.planes[i];
        if (pl.crtc_w == 0 || pl.crtc_h == 0) continue;
        if (pl.type == kCursor) {
            if (cursor || pl.num_color_ops || (pl.rotation & ~DRM_MODE_ROTATE_0)) direct = false;
            cursor = &pl;
        } else {
            if (base) direct = false;
            base = &pl;
        }
    }
    if (direct && base) {
        direct = base->crtc_x == 0 && base->crtc_y == 0 && base->crtc_w == out.mode_w && base->crtc_h == out.mode_h &&
                 base->src_x == 0 && base->src_y == 0 && (base->src_w >> 16) == base->width && (base->src_h >> 16) == base->height &&
                 base->rotation == DRM_MODE_ROTATE_0 && base->alpha == 0xffff && base->num_color_ops == 0 &&
                 // Bottom plane over black: premultiplied or no-blend colour is shown as is; coverage needs rgb*a.
                 !(base->blend == kCoverage && !isOpaqueFormat(base->fourcc));
    } else {
        direct = false;
    }
    Import* baseIm = direct ? importPlane(frame, *base) : nullptr;
    Import* curIm = (direct && cursor && p.includeCursor) ? importPlane(frame, *cursor) : nullptr;
    if (direct && !baseIm) direct = false;
    if (direct) {
        if (lutMap != MAP_FAILED) munmap(lutMap, out.lut_bytes);
        lutMap = MAP_FAILED;
    }

    // ---- Composite planes (general path). --------------------------------------------------------------------
    int drawn = direct ? 1 : 0;
    if (!direct) {
    glBindVertexArray(vao_);
    glBindFramebuffer(GL_FRAMEBUFFER, compFbo_);
    glViewport(0, 0, static_cast<GLsizei>(p.outWidth), static_cast<GLsizei>(p.outHeight));
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(compositeProg_);
    GLuint P = compositeProg_;
    glUniform1i(glGetUniformLocation(P, "uTex"), 0);
    glUniform1i(glGetUniformLocation(P, "uLut"), 1);
    glUniform1i(glGetUniformLocation(P, "uLut3d"), 2);
    glUniform2f(glGetUniformLocation(P, "uViewport"), static_cast<float>(p.outWidth), static_cast<float>(p.outHeight));
    const float sx = static_cast<float>(p.outWidth) / static_cast<float>(out.mode_w ? out.mode_w : p.outWidth);
    const float sy = static_cast<float>(p.outHeight) / static_cast<float>(out.mode_h ? out.mode_h : p.outHeight);
    for (uint32_t i = 0; i < out.num_planes; ++i) {
        const PlaneInfo& pl = out.planes[i];
        if (pl.type == kCursor && !p.includeCursor) continue;
        if (pl.crtc_w == 0 || pl.crtc_h == 0 || pl.src_w == 0 || pl.src_h == 0) continue;
        Import* im = importPlane(frame, pl);
        if (!im) continue;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, im->tex);
        glUniform4f(glGetUniformLocation(P, "uDst"), pl.crtc_x * sx, pl.crtc_y * sy, (pl.crtc_x + static_cast<int64_t>(pl.crtc_w)) * sx,
                    (pl.crtc_y + static_cast<int64_t>(pl.crtc_h)) * sy);
        // Source corners in texture space, then reflection and rotation (DRM rotation is counter-clockwise).
        float u0 = (pl.src_x / 65536.0f) / pl.width, v0 = (pl.src_y / 65536.0f) / pl.height;
        float u1 = ((pl.src_x + static_cast<float>(pl.src_w)) / 65536.0f) / pl.width;
        float v1 = ((pl.src_y + static_cast<float>(pl.src_h)) / 65536.0f) / pl.height;
        if (pl.rotation & DRM_MODE_REFLECT_X) std::swap(u0, u1);
        if (pl.rotation & DRM_MODE_REFLECT_Y) std::swap(v0, v1);
        float c[4][2] = {{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};  // TL TR BL BR of the source
        int order[4] = {0, 1, 2, 3};
        if (pl.rotation & DRM_MODE_ROTATE_90) { int o[4] = {1, 3, 0, 2}; std::memcpy(order, o, sizeof o); }
        else if (pl.rotation & DRM_MODE_ROTATE_180) { int o[4] = {3, 2, 1, 0}; std::memcpy(order, o, sizeof o); }
        else if (pl.rotation & DRM_MODE_ROTATE_270) { int o[4] = {2, 0, 3, 1}; std::memcpy(order, o, sizeof o); }
        float src[8];
        for (int k = 0; k < 4; ++k) {
            src[k * 2] = c[order[k]][0];
            src[k * 2 + 1] = c[order[k]][1];
        }
        glUniform2fv(glGetUniformLocation(P, "uSrc"), 4, src);
        glUniform1f(glGetUniformLocation(P, "uAlpha"), pl.alpha / 65535.0f);
        glUniform1i(glGetUniformLocation(P, "uBlend"), pl.blend);
        glUniform1i(glGetUniformLocation(P, "uOpaque"), isOpaqueFormat(pl.fourcc) ? 1 : 0);

        // Plane colour pipeline.
        int types[8] = {}, curves[8] = {}, lutRows[8] = {}, lutSizes[8] = {};
        float muls[8] = {};
        float mats[24 * 4] = {};
        int nops = 0;
        bool unsupported = false;
        for (uint32_t k = 0; k < pl.num_color_ops && k < 8; ++k) {
            const ColorOp& op = pl.color_ops[k];
            types[nops] = op.type;
            curves[nops] = op.curve;
            if (op.type == kColorOpUnknown || (op.type == kColorOpCurve1D && op.curve == kCurveUnknown)) unsupported = true;
            if (op.type == kColorOpLut1D) {
                lutRows[nops] = planeLutRow[i][k];
                lutSizes[nops] = static_cast<int>(op.lut_size);
                if (lutRows[nops] < 0) unsupported = true;
            }
            if (op.type == kColorOpLut3D) {
                const float* d = lutAt(op.data_offset, op.lut_size * op.lut_size * op.lut_size);
                if (!d) {
                    unsupported = true;
                } else {
                    glActiveTexture(GL_TEXTURE2);
                    glBindTexture(GL_TEXTURE_3D, lut3dTex_[i]);
                    GLsizei n = static_cast<GLsizei>(op.lut_size);
                    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGB32F, n, n, n, 0, GL_RGB, GL_FLOAT, d);
                    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    lutSizes[nops] = static_cast<int>(op.lut_size);
                }
            }
            if (op.type == kColorOpCtm3x4)
                for (int m = 0; m < 12; ++m) mats[nops * 12 + m] = static_cast<float>(s3132ToDouble(static_cast<uint64_t>(op.matrix[m])));
            if (op.type == kColorOpMultiplier) muls[nops] = static_cast<float>(s3132ToDouble(op.multiplier));
            ++nops;
        }
        if (unsupported) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                LS_WARN("gpu: a plane uses a colour operation Lightstop cannot reproduce; colours may differ from the screen");
            }
        }
        glUniform1i(glGetUniformLocation(P, "uNumOps"), nops);
        glUniform1iv(glGetUniformLocation(P, "uOpType"), 8, types);
        glUniform1iv(glGetUniformLocation(P, "uOpCurve"), 8, curves);
        glUniform1iv(glGetUniformLocation(P, "uOpLutRow"), 8, lutRows);
        glUniform1iv(glGetUniformLocation(P, "uOpLutSize"), 8, lutSizes);
        glUniform1fv(glGetUniformLocation(P, "uOpMul"), 8, muls);
        glUniform4fv(glGetUniformLocation(P, "uOpMat"), 24, mats);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        ++drawn;
    }
    glDisable(GL_BLEND);
    if (lutMap != MAP_FAILED) munmap(lutMap, out.lut_bytes);
    }  // general path

    // ---- Colour conversion into the encoder surface. ----------------------------------------------------------
    GLuint C = convertYProg_;
    glUseProgram(C);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, compTex_);
    glUniform1i(glGetUniformLocation(C, "uComp"), 0);
    glUniform1i(glGetUniformLocation(C, "uLut"), 1);
    glUniform1i(glGetUniformLocation(C, "uPrimary"), 4);
    glUniform1i(glGetUniformLocation(C, "uCursor"), 5);
    glUniform1i(glGetUniformLocation(C, "uDirect"), direct ? 1 : 0);
    glBindVertexArray(vao_);
    if (direct) {
        glActiveTexture(GL_TEXTURE4);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, baseIm->tex);
        glUniform2f(glGetUniformLocation(C, "uOutSize"), static_cast<float>(p.outWidth), static_cast<float>(p.outHeight));
        glUniform2f(glGetUniformLocation(C, "uModeScale"), static_cast<float>(out.mode_w) / p.outWidth, static_cast<float>(out.mode_h) / p.outHeight);
        glUniform1i(glGetUniformLocation(C, "uHasCursor"), curIm ? 1 : 0);
        if (curIm) {
            glActiveTexture(GL_TEXTURE5);
            glBindTexture(GL_TEXTURE_EXTERNAL_OES, curIm->tex);
            glUniform4f(glGetUniformLocation(C, "uCurRect"), static_cast<float>(cursor->crtc_x), static_cast<float>(cursor->crtc_y),
                        static_cast<float>(cursor->crtc_w), static_cast<float>(cursor->crtc_h));
            glUniform4f(glGetUniformLocation(C, "uCurUv"), (cursor->src_x / 65536.0f) / cursor->width, (cursor->src_y / 65536.0f) / cursor->height,
                        (cursor->src_w / 65536.0f) / cursor->width, (cursor->src_h / 65536.0f) / cursor->height);
            glUniform1i(glGetUniformLocation(C, "uCurBlend"), isOpaqueFormat(cursor->fourcc) ? 2 : cursor->blend);
            glUniform1f(glGetUniformLocation(C, "uCurAlpha"), cursor->alpha / 65535.0f);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    glUniform1i(glGetUniformLocation(C, "uDegammaRow"), degammaRow);
    glUniform1i(glGetUniformLocation(C, "uDegammaSize"), degammaRow >= 0 ? static_cast<int>(out.degamma_size) : 0);
    glUniform1i(glGetUniformLocation(C, "uGammaRow"), gammaRow);
    glUniform1i(glGetUniformLocation(C, "uGammaSize"), gammaRow >= 0 ? static_cast<int>(out.gamma_size) : 0);
    glUniform1i(glGetUniformLocation(C, "uHasCtm"), out.has_ctm ? 1 : 0);
    if (out.has_ctm) {
        float m[9];
        // DRM CTM is row-major; GLSL mat3 is column-major: transpose on upload.
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) m[c * 3 + r] = static_cast<float>(s3132ToDouble(static_cast<uint64_t>(out.ctm[r * 3 + c])));
        glUniformMatrix3fv(glGetUniformLocation(C, "uCtm"), 1, GL_FALSE, m);
    }
    auto tf = [](Transfer t) { return t == Transfer::Pq ? 1 : t == Transfer::Hlg ? 2 : 0; };
    glUniform1i(glGetUniformLocation(C, "uSrcTf"), tf(p.srcTransfer));
    glUniform1i(glGetUniformLocation(C, "uOutTf"), tf(p.outTransfer));
    glUniform1f(glGetUniformLocation(C, "uSdrWhite"), p.sdrWhiteNits);
    glUniform1f(glGetUniformLocation(C, "uPeak"), p.srcPeakNits);
    glUniform1i(glGetUniformLocation(C, "uTenBit"), p.outTenBit ? 1 : 0);
    glUniform1i(glGetUniformLocation(C, "uPacked"), T.packed ? 1 : 0);

    glBindFramebuffer(GL_FRAMEBUFFER, T.fboY);
    glViewport(0, 0, static_cast<GLsizei>(T.w), static_cast<GLsizei>(T.h));
    glUniform1i(glGetUniformLocation(C, "uPassUv"), 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, T.fboUv);
    glViewport(0, 0, static_cast<GLsizei>(T.uvW), static_cast<GLsizei>(T.uvH));
    glUniform1i(glGetUniformLocation(C, "uPassUv"), 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    // The encoder runs in another GPU context: the surface must be complete before it is submitted.
    glFinish();
    GLenum e = glGetError();
    if (e != GL_NO_ERROR) {
        error = "GL error 0x" + std::to_string(e) + " during conversion";
        return false;
    }
    if (drawn == 0 && out.num_planes > 0) {  // no planes at all is a deliberate black frame
        error = "no plane of the output could be imported";
        return false;
    }
    if ((frameCounter_ & 63) == 0) evictImports();
    return true;
}

}  // namespace ls
