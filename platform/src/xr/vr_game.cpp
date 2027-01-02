// Presents the game in the headset.
//
// Frames with a 3D camera (gameplay) are rendered per eye through the VR rig
// (vr_rig.h): the world becomes a diorama in front of the player, and the
// HUD (the draws between the HUD markers) is rendered once into its own
// target and shown on a panel in front of the player.  Frames without a
// camera (logos, menus, movies) are shown on a virtual screen.
#include <GLES3/gl32.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <array>
#include <mutex>
#include <string>

#include "../gx/gl_renderer.h"
#include "../gx/gpu.h"
#include "port/port.h"
#include "port/vr_camera_flags.h"
#include "vr_renderer.h"
#include "port/vr_save_window.h"
#include "vr_rig.h"
#include "vr_vacuum_mesh.h"

std::atomic<uint64_t> gPresentedFrames{0};

namespace {

// sRGB-encoded game colors -> linear, so the sRGB swapchain stores them as is.
const char* kCommon = R"(
vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)); }
)";

const char* kBlitVs = R"(#version 320 es
out vec2 vUv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vUv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// The composite of the diorama into the eye image.  Its first %s is the
// common code, the second defines sourceColor(): the diorama's colour at the
// pixel (kBlitPlain, kBlitCas1, kBlitCasScaled).
const char* kBlitFs = R"(#version 320 es
precision mediump float;
uniform sampler2D uTex;
uniform highp sampler2D uDepth;
uniform sampler2D uSky;
uniform float uBrightness;
uniform float uVignette;  // 0 = off .. 1 = strong
uniform float uTabletop;  // 1 = premultiplied coverage over passthrough
uniform float uSkyTint;    // opacity of the world's sky over passthrough
uniform vec4 uWipe;       // closed (0..1), kind (0 fade, 1 ring), ring centre uv
uniform vec4 uWipeColor;  // linear colour, w = width / height of the eye
in vec2 vUv;
out vec4 oColor;
%s
%s
void main() {
    vec2 d = vUv * 2.0 - 1.0;
    float edge = smoothstep(0.35, 1.05, length(d));
    float v = 1.0 - uVignette * edge;
    vec4 source = texture(uTex, vUv);
    vec3 sourceRgb = sourceColor();
    vec3 c = toLinear(sourceRgb) * v;
    highp float sceneDepth = texture(uDepth, vUv).r;
    // Some of Galaxy's opaque EFB passes deliberately leave alpha at zero
    // and later clear/reuse depth, even though their colour is part of the
    // final picture.  Colour is therefore a third coverage source. Good Egg
    // also leaves its saturated blue EFB fill after those passes; it is not
    // geometry and must remain passthrough.
    float colorCoverage = step(1.0 / 1024.0, max(sourceRgb.r, max(sourceRgb.g, sourceRgb.b)));
    float blueFill = smoothstep(0.12, 0.22, sourceRgb.b - max(sourceRgb.r, sourceRgb.g))
                   * (1.0 - smoothstep(0.03, 0.10, abs(sourceRgb.r - sourceRgb.g)));
    float coverage = uTabletop > 0.5
        ? max(max(source.a, 1.0 - step(0.9995, sceneDepth)), colorCoverage)
        : 1.0;
    if (uTabletop > 0.5) coverage *= 1.0 - blueFill;
    float sceneCoverage = coverage;
    float tintMask = 1.0;
    if (uWipe.y < 0.5) {
        if (uTabletop > 0.5) {
            coverage *= 1.0 - uWipe.x;
            tintMask *= 1.0 - uWipe.x;
        }
        else c = mix(c, uWipeColor.rgb, uWipe.x);
    } else {
        // A ring closing on its centre (radius in units of the eye's height;
        // 1.6 clears the view from any centre on it).
        float r = (1.0 - uWipe.x) * 1.6;
        float inside = 1.0 - smoothstep(r - 0.015, r, length((vUv - uWipe.zw) * vec2(uWipeColor.w, 1.0)));
        if (uTabletop > 0.5) {
            coverage *= inside;
            tintMask *= inside;
        }
        else c = mix(uWipeColor.rgb, c, inside);
    }
    if (uTabletop > 0.5) {
        float a = coverage * uBrightness;
        vec4 sky = texture(uSky, vUv);
        float skyCoverage = max(sky.a, step(1.0 / 1024.0, max(sky.r, max(sky.g, sky.b))));
        float skyA = (1.0 - sceneCoverage) * skyCoverage * uSkyTint * uBrightness * tintMask;
        oColor = vec4(c * a + toLinear(sky.rgb) * skyA, a + skyA);
    } else {
        oColor = vec4(c * uBrightness, 1.0);
    }
}
)";

const char* kBlitPlain = R"(
vec3 sourceColor() { return texture(uTex, vUv).rgb; }
)";

// AMD FidelityFX CAS (contrast adaptive sharpening), after CasFilter in
// ffx_cas.h (https://github.com/GPUOpen-Effects/FidelityFX-CAS):
//   Copyright (c) 2017-2019 Advanced Micro Devices, Inc. All rights reserved.
//   Permission is hereby granted, free of charge, to any person obtaining a
//   copy of this software and associated documentation files (the
//   "Software"), to deal in the Software without restriction, including
//   without limitation the rights to use, copy, modify, merge, publish,
//   distribute, sublicense, and/or sell copies of the Software, and to
//   permit persons to whom the Software is furnished to do so, subject to
//   the following conditions: The above copyright notice and this
//   permission notice shall be included in all copies or substantial
//   portions of the Software.  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT
//   WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO
//   THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
//   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
//   LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
//   CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH
//   THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
// A cross-shaped sharpening filter whose strength follows the local
// contrast, so flat areas and strong edges are sharpened less (no
// ringing); the weights come from the green channel, as ffx_cas.h's fast
// path uses them for all three.  Runs on the game's sRGB-encoded colours.
//   uCasPeak: -1 / mix(8, 5, sharpness)
//   uCasScale: diorama pixels per eye image pixel (the scaled variant)
// kBlitCas1: diorama and eye image the same size (Super Resolution).
const char* kBlitCas1 = R"(
uniform float uCasPeak;
vec3 casLoad(ivec2 p) { return texelFetch(uTex, clamp(p, ivec2(0), textureSize(uTex, 0) - 1), 0).rgb; }
vec3 sourceColor() {
    ivec2 sp = ivec2(gl_FragCoord.xy);
    vec3 a = casLoad(sp + ivec2(-1, -1));
    vec3 b = casLoad(sp + ivec2(0, -1));
    vec3 c = casLoad(sp + ivec2(1, -1));
    vec3 d = casLoad(sp + ivec2(-1, 0));
    vec3 e = casLoad(sp);
    vec3 f = casLoad(sp + ivec2(1, 0));
    vec3 g = casLoad(sp + ivec2(-1, 1));
    vec3 h = casLoad(sp + ivec2(0, 1));
    vec3 i = casLoad(sp + ivec2(1, 1));
    // Soft minimum and maximum: the cross plus the whole 3x3 (twice the size).
    float mn = min(min(min(d.g, e.g), min(f.g, b.g)), h.g);
    float mx = max(max(max(d.g, e.g), max(f.g, b.g)), h.g);
    mn += min(min(min(mn, a.g), min(c.g, g.g)), i.g);
    mx += max(max(max(mx, a.g), max(c.g, g.g)), i.g);
    // Distance to the signal's limits over the maximum, shaped.
    float amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, 1e-4), 0.0, 1.0));
    float w = amp * uCasPeak;
    return clamp((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w), 0.0, 1.0);
}
)";

// The scaled variant: the sharpened results at the four diorama pixels
// around the eye pixel, blended bilinearly with less weight where the local
// contrast is high (keeps edges thin).
const char* kBlitCasScaled = R"(
uniform float uCasPeak;
uniform highp vec2 uCasScale;
vec3 casLoad(ivec2 p) { return texelFetch(uTex, clamp(p, ivec2(0), textureSize(uTex, 0) - 1), 0).rgb; }
vec3 sourceColor() {
    highp vec2 pp = gl_FragCoord.xy * uCasScale - 0.5;
    highp vec2 fp = floor(pp);
    pp -= fp;
    ivec2 sp = ivec2(fp);
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    vec3 b = casLoad(sp + ivec2(0, -1));
    vec3 c = casLoad(sp + ivec2(1, -1));
    vec3 e = casLoad(sp + ivec2(-1, 0));
    vec3 f = casLoad(sp);
    vec3 g = casLoad(sp + ivec2(1, 0));
    vec3 h = casLoad(sp + ivec2(2, 0));
    vec3 i = casLoad(sp + ivec2(-1, 1));
    vec3 j = casLoad(sp + ivec2(0, 1));
    vec3 k = casLoad(sp + ivec2(1, 1));
    vec3 l = casLoad(sp + ivec2(2, 1));
    vec3 n = casLoad(sp + ivec2(0, 2));
    vec3 o = casLoad(sp + ivec2(1, 2));
    float mnf = min(min(min(b.g, e.g), min(f.g, g.g)), j.g);
    float mxf = max(max(max(b.g, e.g), max(f.g, g.g)), j.g);
    float mng = min(min(min(c.g, f.g), min(g.g, h.g)), k.g);
    float mxg = max(max(max(c.g, f.g), max(g.g, h.g)), k.g);
    float mnj = min(min(min(f.g, i.g), min(j.g, k.g)), n.g);
    float mxj = max(max(max(f.g, i.g), max(j.g, k.g)), n.g);
    float mnk = min(min(min(g.g, j.g), min(k.g, l.g)), o.g);
    float mxk = max(max(max(g.g, j.g), max(k.g, l.g)), o.g);
    float wf = sqrt(clamp(min(mnf, 1.0 - mxf) / max(mxf, 1e-4), 0.0, 1.0)) * uCasPeak;
    float wg = sqrt(clamp(min(mng, 1.0 - mxg) / max(mxg, 1e-4), 0.0, 1.0)) * uCasPeak;
    float wj = sqrt(clamp(min(mnj, 1.0 - mxj) / max(mxj, 1e-4), 0.0, 1.0)) * uCasPeak;
    float wk = sqrt(clamp(min(mnk, 1.0 - mxk) / max(mxk, 1e-4), 0.0, 1.0)) * uCasPeak;
    float s = (1.0 - pp.x) * (1.0 - pp.y) / (1.0 / 32.0 + mxf - mnf);
    float t = pp.x * (1.0 - pp.y) / (1.0 / 32.0 + mxg - mng);
    float u = (1.0 - pp.x) * pp.y / (1.0 / 32.0 + mxj - mnj);
    float v = pp.x * pp.y / (1.0 / 32.0 + mxk - mnk);
    float qbe = wf * s, qch = wg * t, qin = wj * u, qlo = wk * v;
    float qf = wg * t + wj * u + s;
    float qg = wf * s + wk * v + t;
    float qj = wf * s + wk * v + u;
    float qk = wg * t + wj * u + v;
    vec3 sum = (b + e) * qbe + (c + h) * qch + (i + n) * qin + (l + o) * qlo + f * qf + g * qg + j * qj + k * qk;
    return clamp(sum / (2.0 * (qbe + qch + qin + qlo) + qf + qg + qj + qk), 0.0, 1.0);
}
)";

// A one-pixel summary of the current world's palette. Unlike the visible
// sky-background option, this samples the already-rendered scene as well as
// the sky, so a lava planet reads warm even when its outer sky is black.
// Saturated pixels count more than neutral ones; blue EFB clear colour is
// rejected with the same test used by the tabletop compositor.
const char* kTintSampleFs = R"(#version 320 es
precision highp float;
uniform sampler2D uScene;
uniform sampler2D uDepth;
uniform sampler2D uSky;
out vec4 oColor;
void main() {
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            vec2 uv = (vec2(x, y) + 0.5) / 8.0;
            vec4 scene = texture(uScene, uv);
            vec3 sky = texture(uSky, uv).rgb;
            float depth = texture(uDepth, uv).r;
            float signal = max(scene.r, max(scene.g, scene.b));
            float blueFill = smoothstep(0.12, 0.22, scene.b - max(scene.r, scene.g))
                           * (1.0 - smoothstep(0.03, 0.10, abs(scene.r - scene.g)));
            float coverage = max(max(scene.a, 1.0 - step(0.9995, depth)), step(1.0 / 1024.0, signal));
            coverage *= 1.0 - blueFill;
            vec3 c = mix(sky, scene.rgb, coverage);
            float hi = max(c.r, max(c.g, c.b));
            float lo = min(c.r, min(c.g, c.b));
            float saturation = hi - lo;
            float weight = 0.02 + hi * (0.10 + 3.5 * saturation * saturation);
            sum += c * weight;
            total += weight;
        }
    }
    oColor = vec4(sum / max(total, 1e-4), 1.0);
}
)";

const char* kQuadVs = R"(#version 320 es
uniform mat4 uMvp;
uniform vec4 uUvRect;
out vec2 vUv;
void main() {
    vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    vec4 rect = uUvRect;
    if (rect.z <= rect.x || rect.w <= rect.y) rect = vec4(0.0, 0.0, 1.0, 1.0);
    vUv = mix(rect.xy, rect.zw, p);
    gl_Position = uMvp * vec4(p - 0.5, 0.0, 1.0);
}
)";

// Premultiplied texture: color is scaled by coverage, so decode after
// un-premultiplying.
const char* kQuadFs = R"(#version 320 es
precision mediump float;
uniform sampler2D uTex;
uniform float uOpaque;
uniform float uBrightness;
uniform float uAlpha;
in vec2 vUv;
out vec4 oColor;
%s
void main() {
    vec4 c = texture(uTex, vUv);
    float a = mix(c.a, 1.0, uOpaque);
    vec3 straight = a > 0.0 ? c.rgb / max(a, 1e-4) : vec3(0.0);
    a *= uAlpha;
    oColor = vec4(toLinear(clamp(straight, 0.0, 1.0)) * a * uBrightness, a);
}
)";

// A UI layer's image (sRGB texture: sampling gives linear, premultiplied
// colour) composited the way the runtime does, for the headless simulator.
const char* kLayerFs = R"(#version 320 es
precision mediump float;
uniform sampler2D uTex;
uniform vec2 uUvScale;  // the part of the image used
in vec2 vUv;
out vec4 oColor;
%s
void main() { oColor = texture(uTex, vUv * uUvScale); }
)";

const char* kLaserVs = R"(#version 320 es
uniform mat4 uMvp;
uniform vec3 uCorners[4];
out vec2 vUv;
void main() {
    vUv = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    gl_Position = uMvp * vec4(uCorners[gl_VertexID], 1.0);
}
)";

// uShape 0: beam (fades along its length), 1: round reticle, 2: the skip
// indicator (uRing: fill 0..1, spinner head in turns or < 0 for none, flash
// 0..1).
const char* kLaserFs = R"(#version 320 es
precision mediump float;
uniform vec4 uColor;
uniform int uShape;
uniform vec3 uRing;
in vec2 vUv;
out vec4 oColor;
%s
// Right-pointing triangle: back edge at x = -w, apex at x = w, half-height h.
float triangle(vec2 p, float w, float h) {
    vec2 n = vec2(h, 2.0 * w) / length(vec2(h, 2.0 * w));
    return max(-w - p.x, dot(vec2(p.x - w, abs(p.y)), n));
}
void main() {
    if (uShape == 2) {
        // Premultiplied layers: a dark disc, the ring (a dim track, filled
        // clockwise from the top), a fast-forward glyph.
        vec2 q = vUv * 2.0 - 1.0;
        float r = length(q);
        float px = fwidth(r);
        vec4 c = vec4(0.0, 0.0, 0.0, 0.5 * (1.0 - smoothstep(1.0 - px, 1.0, r)));
        float band = smoothstep(0.7 - px, 0.7, r) * (1.0 - smoothstep(0.9 - px, 0.9, r));
        float turn = fract(atan(q.x, q.y) / 6.2831853 + 1.0);
        float lit;
        if (uRing.y < 0.0) {
            lit = uRing.x >= 1.0 ? 1.0 : uRing.x <= 0.0 ? 0.0 : smoothstep(turn - 0.008, turn + 0.008, uRing.x);
        } else {
            lit = max(0.0, 1.0 - fract(uRing.y - turn) / 0.45);  // a head and its fading tail
        }
        vec3 ringColor = mix(mix(vec3(0.85), vec3(1.0, 0.82, 0.25), lit), vec3(1.0), uRing.z);
        float ringA = band * mix(0.3, 1.0, max(lit, uRing.z));
        c = vec4(ringColor * ringA, ringA) + c * (1.0 - ringA);
        float g = min(triangle(q - vec2(-0.16, 0.0), 0.17, 0.32), triangle(q - vec2(0.16, 0.0), 0.17, 0.32));
        float glyphA = 0.95 * (1.0 - smoothstep(-px, px, g));
        c = vec4(vec3(glyphA), glyphA) + c * (1.0 - glyphA);
        c *= uColor.a;
        oColor = vec4(toLinear(c.rgb / max(c.a, 1e-4)) * c.a, c.a);
        return;
    }
    float a;
    if (uShape == 0) {
        a = (1.0 - abs(vUv.x * 2.0 - 1.0)) * mix(0.9, 0.15, vUv.y);
    } else {
        float d = length(vUv * 2.0 - 1.0);
        a = smoothstep(1.0, 0.7, d) * (0.55 + 0.45 * smoothstep(0.5, 0.8, d));
    }
    a *= uColor.a;
    oColor = vec4(toLinear(uColor.rgb) * a, a);
}
)";

// SpaceWarp motion vectors (see renderMotion): this frame's normalized
// device coordinates minus the last frame's, for the point seen at each
// pixel.  Full-screen: the point comes from the scene's depth (or a fixed
// depth); w carries a tag for debug views (0 world, 1 player, 0.5 fixed in
// the room).
const char* kMotionFs = R"(#version 320 es
precision highp float;
uniform highp sampler2D uDepth;
uniform mat4 uCurToPrev;       // this frame's NDC -> the last frame's clip space
uniform float uDepthOverride;  // >= 0: this depth everywhere
uniform float uMaxDepth;
uniform float uTag;
in vec2 vUv;
layout(location = 0) out vec4 oMotion;
void main() {
    float d = uDepthOverride >= 0.0 ? uDepthOverride : texture(uDepth, vUv).r;
    d = min(d, uMaxDepth);
    vec4 cur = vec4(vUv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);
    vec4 prev = uCurToPrev * cur;
    oMotion = vec4(prev.w > 1e-6 ? cur.xyz - prev.xyz / prev.w : vec3(0.0), uTag);
    gl_FragDepth = d;
}
)";

// A panel's motion vectors (with kQuadVs), where its texture is opaque
// enough (uAlphaMin < 0: everywhere); depth from the panel itself.
const char* kMotionQuadFs = R"(#version 320 es
precision highp float;
uniform sampler2D uTex;
uniform float uAlphaMin;
uniform mat4 uCurToPrev;
uniform vec2 uInvSize;  // 1 / motion image size
uniform float uTag;
in vec2 vUv;
layout(location = 0) out vec4 oMotion;
void main() {
    if (uAlphaMin >= 0.0 && texture(uTex, vUv).a < uAlphaMin) discard;
    vec4 cur = vec4(gl_FragCoord.xy * uInvSize * 2.0 - 1.0, gl_FragCoord.z * 2.0 - 1.0, 1.0);
    vec4 prev = uCurToPrev * cur;
    oMotion = vec4(prev.w > 1e-6 ? cur.xyz - prev.xyz / prev.w : vec3(0.0), uTag);
}
)";

GLuint sQuadProgram, sLaserProgram, sLayerProgram, sTintSampleProgram, sVao;
GLint sLayerTex, sLayerMvp, sLayerUvScale;
GLint sTintSampleScene, sTintSampleDepth, sTintSampleSky;
// Composite programs: plain, CAS at 1:1, CAS scaling.
struct BlitProgram {
    GLuint program = 0;
    GLint tex, depth, sky, brightness, vignette, tabletop, skyTint, wipe, wipeColor, casPeak, casScale;
};
enum { kBlitPlainProgram, kBlitCas1Program, kBlitCasScaledProgram };
BlitProgram sBlit[3];
GLint sLaserMvp, sLaserCorners, sLaserColor, sLaserShape, sLaserRing;
GLuint sMotionProgram, sMotionQuadProgram, sMotionFbo;
GLint sMotionDepth, sMotionMatrix, sMotionDepthOverride, sMotionMaxDepth, sMotionTag;
GLint sMotionQuadTex, sMotionQuadMvp, sMotionQuadAlphaMin, sMotionQuadMatrix, sMotionQuadInvSize, sMotionQuadTag;

// Pointer ray from the last input update (stage space).
std::atomic<int> sPointerInWorld{0};
bool sAimValid = false;
xm::Vec3 sAimUp{0, 1, 0};
bool sStarBitVacuum = false;
bool sVacuumGrip = false, sVacuumHeld = false, sVacuumHipValid = false;
int64_t sLastAimAt = 0;
xm::Vec3 sVacuumHip{}, sVacuumFacing{0, 0, -1};
std::atomic<int> sVacuumCollectionMode{0};
std::atomic<float> sVacuumModelRadius{0.0f};
float sVacuumSpin = 0.0f, sVacuumGlow = 0.0f;
constexpr int kVacuumDisplayCapacity = PORT_VR_VACUUM_CAPACITY;
std::mutex sVacuumBitsLock;
struct VacuumStoredBit {
    std::array<unsigned char, 3> color{};
    unsigned serial = 0;

    uint32_t rgb() const { return (uint32_t(color[0]) << 16) | (uint32_t(color[1]) << 8) | color[2]; }
};
std::array<VacuumStoredBit, kVacuumDisplayCapacity> sVacuumBits{};
unsigned sVacuumBitSerial = 0;
int sVacuumBitCount = 0;
struct VacuumChamberBit {
    VacuumStoredBit stored;
    xm::Vec3 position{}, velocity{};
};
std::array<VacuumChamberBit, kVacuumDisplayCapacity> sVacuumFrameBits{};
int sVacuumFrameBitCount = 0;
bool sAimOnPanel = false;  // the ray is on one of the VR layer's own panels (settings, setup)
xm::Vec3 sAimOrigin{0, 0, 0}, sAimDir{0, 0, -1};
// Screen wipe reported by the game (see port_vr_wipe).
std::mutex sWipeLock;
int sWipeKind = 0;
float sWipeClosed = 0.0f;
unsigned int sWipeRgb = 0;
uint64_t sWipeFrame = 0;  // game frame that drew the wipe
std::atomic<int> sDioramaShown{0};
float sWipeDim = 0.0f;  // how far the current eye's wipe has closed (panel, laser)
std::atomic<bool> sSaveWindowVisible{false};

// The wipe on the frame being shown: it holds while no newer frame arrives
// (the game draws nothing while it loads behind a closed wipe).
void currentWipe(int* kind, float* closed, unsigned int* rgb) {
    uint64_t shown = gpu::renderer().frameNumber();
    std::lock_guard<std::mutex> lock(sWipeLock);
    bool fresh = shown <= sWipeFrame;
    *kind = sWipeKind;
    *closed = fresh ? sWipeClosed : 0.0f;
    *rgb = sWipeRgb;
}

// Pointer touches reported by the game (see port_vr_pointer_touched).
std::atomic<int64_t> sTouchPulseAt{0};  // start of the latest pulse
std::atomic<int64_t> sTouchTaken{0};    // pulse last handed to takePointerTouch
std::atomic<uint64_t> sLastTouchId{0};
std::atomic<int64_t> sLastTouchSeen{0};
float sAimLength = 1.0f;
// How far the pointer reaches into the world (game units), reported by the
// game each frame (see port_vr_pointer_reach).
std::atomic<float> sReachWorld{0.0f};
std::atomic<int64_t> sReachAt{0};
GLint sQuadTex, sQuadMvp, sQuadUvRect, sQuadOpaque, sQuadBrightness, sQuadAlpha;

// Fade through black when the presentation changes (virtual screen <->
// diorama) or the rig jumps, so the world never switches under the player.
const float kFadeHalf = 0.2f;  // seconds out, then the same back in
float sFade = 0.0f;            // 0 = fully visible, 1 = black
float sVignette = 0.0f;        // current comfort vignette strength
bool sFadingOut = false;
bool sShownVrMode = false;     // presentation currently on screen

// Hold-A-to-skip indicator (cutscene_skip.cpp): a ring at the lower right of
// the view that fills while A is held, spins while a cutscene is
// fast-forwarded (the view dimmed to black meanwhile), and pops once the
// skip is done.
float sSkipFill = 0.0f;   // shown fill: drains back when A is let go early
float sSkipAlpha = 0.0f;
float sSkipPop = -1.0f;   // 0..1 while popping after a skip, < 0 otherwise
float sSkipSpin = 0.0f;   // spinner head, turns
float sSkipDim = 0.0f;    // view darkened while fast-forwarding
bool sSkipForwarding = false;
unsigned sSkipsSeen = 0;

// Brightness of what is drawn over the view (panels, laser).
float overlayBrightness() { return (1.0f - sFade) * (1.0f - sWipeDim) * (1.0f - sSkipDim); }

// A save window can be open while a story sequence holds its wipe closed.
// Keep the dialog HUD and its pointer legible during that interval.
float hudBrightness() { return sSaveWindowVisible.load() ? 1.0f : overlayBrightness(); }

gpu::EfbTarget sEye[2], sSky[2], sSkyTint, sTintProbe, sHud, sFlat;
bool sVrMode = false;
vr::RigState sRig;
vr::RigParams sRigParams;
vr::RigParams sSavedDioramaRigParams;
std::atomic<bool> sGalaxyQuestVr{false};
bool sGalaxyQuestHoldGravityView = true;
bool sAutomaticCameraFade = false;
std::atomic<bool> sMissionIntroFade{false};
bool sVerticalOrbit = false;
std::atomic<bool> sLiveDialogue{false};

vr::RigParams& dioramaSettingsRig() { return sGalaxyQuestVr.load() ? sSavedDioramaRigParams : sRigParams; }
// The live anchor is moved by the grip gestures. Keep the configured home
// placement separately so RECENTER can return to it.
float sDioramaHomeHeight = 0.8f;
float sDioramaHomeDistance = 1.2f;
bool sKeepDioramaViewOnNewLevel = false;
// PETARI_CUTTEST: a much wider cutaway, to see it in captures.
bool sCutawayTest = false;
// Comfort settings (see vr::loadSettings).
bool sCutawayOn = true;
float sVignetteStrength = 1.0f;
float sResolution = 1.6f;     // largest eye size, relative to the headset's recommended one
float sRefreshRate = 120.0f;  // requested display refresh rate, Hz
bool sHighClocks = true;      // ask for Meta's SustainedHigh CPU/GPU levels
bool sSpaceWarp = true;       // Application SpaceWarp at 120 Hz
bool sSuperRes = true;        // Meta Quest Super Resolution (eye at render size)
bool sSharpen = false;        // AMD FidelityFX CAS in the composite
float sSharpness = 0.5f;      // its strength, 0..1
float sMinScale = 0.7f;       // tabletop default: keep water-heavy worlds smooth
float sViewMargin = 0.0f;     // extra field of view drawn round each eye's in the diorama, as a share of it (view_margin)
bool sGiantScreen = false;    // this fork opens gameplay as the tabletop diorama
bool sStereoScreen = true;    // stereo rendering for 3D game frames on the virtual screen
std::atomic<bool> sImmersiveCutscenes{true};  // game scene reads this setting on its update thread
float sStereoDepth = 1.75f;   // how far before the farthest things Mario is drawn, in eye distances (stereo_depth)
float sStereoFar = 0.95f;     // the farthest things' distance apart on the screen, in eye distances (stereo_far)
float sStereoSize = 0.8f;     // each picture's size relative to the screen's single one (stereo_resolution)
float sSkipHold = 1.0f;       // seconds A is held to skip a cutscene (skip_hold)
bool sInvertCamera = true;    // the right stick's turns swapped (invert_camera)
bool sLeftHandedMotion = false;  // move the Wii Remote motion role to the left hand
float sSpinShakeStrength = 1.0f;  // controller speed needed to spin, relative to the original 2.5 m/s
// The right stick turns the diorama smoothly instead of in steps
// (smooth_turn), at up to sSmoothTurnSpeed deg/s (smooth_turn_speed); a
// step is sSnapTurnAngle degrees (snap_turn_angle).
bool sSmoothTurn = false;
float sSmoothTurnSpeed = 60.0f;
float sSnapTurnAngle = 45.0f;
// The stick's push for the smooth turn, -1..1 (positive: the view goes round
// Mario to the right), from the input thread.
std::atomic<float> sSmoothTurnPush{0.0f};
float sVerticalOrbitPush = 0.0f;
// How far the view is pitched up, degrees, on the giant screen and in the
// diorama (screen_tilt, diorama_tilt; xr_app.cpp tilts the app's space).
float sScreenTilt = 0.0f, sDioramaTilt = 0.0f;
float sHandHudNarrativeHold = 0.0f;  // let opening captions finish after the game's scripted-camera hint ends
constexpr float kHandHudNarrativeTail = 4.0f;
// The real room behind the diorama and the virtual screens: the eye images
// are see-through where nothing is drawn, over the headset's passthrough
// layer (xr_app.cpp).
bool sPassthrough = true;        // tabletop fork: the room is on by default
bool sPassthroughScreen = true;  // keep the room around virtual-screen scenes when the main switch is off
bool sPassAvailable = false;     // the headset can show its passthrough
float sPassAmount = 0.0f;        // how far the room is faded in, 0..1
std::atomic<bool> sSpatialAudio{true};
std::atomic<float> sSpatialAudioMinVolume{0.15f};
std::atomic<bool> sVrHands{true};
std::atomic<bool> sHandHud{true};
std::atomic<bool> sPassthroughSky{false};
std::atomic<float> sPassthroughSkyStrength{0.20f};
std::atomic<bool> sPassthroughTint{true};  // tint the real room from the world's palette by default
std::atomic<float> sPassthroughTintStrength{0.78f};
std::atomic<float> sPassthroughTintR{0.55f}, sPassthroughTintG{0.62f}, sPassthroughTintB{0.90f};
uint64_t sPassthroughTintSampleFrame = 0;
// 0: original, 1: adaptive, 2: reduced.  Adaptive starts untouched and
// moves in 25% steps only after sustained GPU pressure/headroom.
std::atomic<int> sParticleQuality{1};
std::atomic<float> sParticleEmissionScale{1.0f};
int sParticleBusySamples = 0, sParticleHeadroomSamples = 0;
float sSwapchainScale = 0.0f;    // the eye swapchains' size, fixed when they are made
float sRefreshRates[8];          // the display's refresh rates (xr_app.cpp)
int sRefreshRateCount = 0;
bool sFlatFresh = false;      // the virtual screen's picture was drawn since its layer last took it
bool sUiLayers = false;       // the panels with text go out as compositor layers (vr::setUiLayers)
bool sHudFresh = false;       // eye 0 drew the HUD since the HUD layer last took it
int sHudDraws = 0;            // draws in that HUD
float sCutAmount = 0.0f;  // cutaway grown in (1) while the player is hidden
xm::Mat4 sStageFromView = xm::Mat4::identity();
uint64_t sLastFrame = 0;
std::string sSettingsPath;  // petari_vr.ini

// Room-space manipulation shared with the other Galatea tabletop builds.
// One grip drags the anchor; two grips drag, turn and scale it.
struct TabletopGestureState {
    uint32_t mask = 0;
    xm::Vec3 startHands[2];
    xm::Vec3 lastHands[2];
    xm::Vec3 rotationLine{1, 0, 0};
    xm::Vec3 anchor;
    float scale = 0.002f;
    bool playerValid = false;
    xm::Vec3 playerStage{0, 0, 0};
    xm::Vec3 expectedPlayerStage{0, 0, 0};
    bool pivotValid = false;
    xm::Vec3 pivotWorld{0, 0, 0};
    xm::Vec3 pivotStage{0, 0, 0};
    float turnDegrees = 0.0f;
};
TabletopGestureState sTabletopGesture;
float sGestureTurnBy = 0.0f;
std::mutex sGestureRotationLock;
xm::Quat sGestureRotation{0, 0, 0, 1};
bool sGesturePivotValid = false;
xm::Vec3 sGesturePivotWorld{0, 0, 0};
std::mutex sTabletopPlayerLock;
bool sTabletopPlayerValid = false;
xm::Vec3 sTabletopPlayerStage{0, 0, 0};
xm::Vec3 sTabletopPlayerWorld{0, 0, 0};
std::atomic<int> sRecenterDiorama{0};
std::atomic<bool> sAlignMarioDiorama{false};
uint64_t sRecenterAfterFrame = 0;
bool sRecenterIsNewLevel = false;
bool sRecenterKeepZoom = false;
uint64_t sGalaxyQuestFrameAfterLevelChange = 0;
bool sHasDioramaPose = false;
enum RecenterRequest : int { kRecenterManual = 1, kRecenterNewLevel = 2, kRecenterSameLevelWarp = 3, kRecenterKeepZoom = 4 };

void setGalaxyQuestVr(bool enabled) {
    if (enabled == sGalaxyQuestVr.load()) return;
    if (enabled) {
        sSavedDioramaRigParams = sRigParams;
        sRigParams = vr::RigParams{};
        sRigParams.anchor = {0.0f, -0.8f, -1.5f};
        sRigParams.scale = 1.0f / 500.0f;
        sRigParams.staticWorld = false;
    } else {
        sRigParams = sSavedDioramaRigParams;
    }
    sRig = {};
    sHasDioramaPose = false;
    sRecenterDiorama.store(0);
    sRecenterAfterFrame = 0;
    sRecenterIsNewLevel = false;
    sRecenterKeepZoom = false;
    sGalaxyQuestFrameAfterLevelChange = 0;
    sAlignMarioDiorama.store(false);
    sTabletopGesture = {};
    sGestureTurnBy = 0.0f;
    {
        std::lock_guard<std::mutex> lock(sGestureRotationLock);
        sGestureRotation = {0, 0, 0, 1};
        sGesturePivotValid = false;
    }
    sGalaxyQuestVr.store(enabled);
    port_input_set_camera_inverted(enabled || sInvertCamera);
}

xm::Quat multiply(xm::Quat a, xm::Quat b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

// The shortest stage-space rotation taking unit a to unit b.
xm::Quat rotationBetween(xm::Vec3 a, xm::Vec3 b) {
    xm::Vec3 c = xm::cross(a, b);
    float d = fminf(1.0f, fmaxf(-1.0f, xm::dot(a, b)));
    if (d < -0.9999f) {
        xm::Vec3 axis = xm::normalize(xm::cross(fabsf(a.x) < 0.9f ? xm::Vec3{1, 0, 0} : xm::Vec3{0, 1, 0}, a));
        return {axis.x, axis.y, axis.z, 0.0f};
    }
    float w = 1.0f + d;
    float n = sqrtf(w * w + xm::dot(c, c));
    return n > 1e-6f ? xm::Quat{c.x / n, c.y / n, c.z / n, w / n} : xm::Quat{0, 0, 0, 1};
}

// Panels in stage space (the app's space: its origin is the head's position
// when the session started, facing where it faced; see xr_app.cpp).
// The virtual screen (menus, cutscenes): 3.2 m wide 2.6 m away.  The giant
// screen (gameplay from the game's camera): 5.33 m wide (3 m tall),
// screen_distance away; at the default 4.5 m it spans 61 deg, a big TV seen
// from the couch (at 66 deg and 4.6 m the picture filled the view, and
// every swing of the game camera moved most of what the player saw).
float sScreenDistance = 4.5f;
std::string sGamePath;  // game_path
bool giantScreenActive() { return !sGalaxyQuestVr.load() && sGiantScreen; }
xm::Vec3 screenCenter() { return giantScreenActive() ? xm::Vec3{0.0f, 0.0f, -sScreenDistance} : xm::Vec3{0.0f, 0.0f, -2.6f}; }
float screenWidth() { return giantScreenActive() ? 5.33f : 3.2f; }
const xm::Vec3 kHudCenter{0.0f, -0.08f, -1.0f};
const float kHudWidth = 1.45f;
xm::Vec3 sPauseHudCenter = kHudCenter;
xm::Vec3 sPauseHudRight{1, 0, 0}, sPauseHudUp{0, 1, 0}, sPauseHudNormal{0, 0, 1};
xm::Quat sPauseHudOrientation{0, 0, 0, 1};
bool sPausePoseActive = false;
bool sPauseMenuWasOpen = false;

struct HandPose {
    bool valid = false;
    xm::Vec3 position{0, 0, 0};
    xm::Quat orientation{0, 0, 0, 1};
    float grip = 0.0f;
};
std::mutex sHandPoseLock;
HandPose sHandPose[2];

xm::Vec3 hudCenter() { return sPausePoseActive ? sPauseHudCenter : kHudCenter; }
xm::Quat hudOrientation() { return sPausePoseActive ? sPauseHudOrientation : xm::Quat{0, 0, 0, 1}; }

// ---------------------------------------------------------------------------
// The giant screen in stereoscopic 3D (stereo_screen).  The game frame is
// replayed twice from the game's own camera, once for each eye, with the 3D
// draws shifted sideways by their depth (gpu::EyeView::flatStereo): as from
// two cameras a little apart whose frustums meet at the "convergence" depth.
// What is that far from the camera looks to be on the screen itself, what is
// farther lies behind it as through a window, and what is nearer comes out
// in front.  Each eye is shown its own picture (two layers, or the eye
// images' own panels).
//
// Depth: how far apart the two pictures draw a point, in distances between
// the player's eyes (taken from the two eye poses), is
//     stereo_far - stereo_depth * (Mario's depth / the point's depth)
// positive: behind the screen, negative: before it.  The farthest things
// (the sky) get stereo_far, 0.95: the lines of sight to them are almost
// parallel, as to things at infinity, and more would make the eyes turn
// outwards.  That is as far behind the screen as anything can look, and it
// is little: under a degree between the screen 4.5 m away and infinity.
// With the whole scene behind the screen (stereo_depth about 0.5) the 3D was
// barely there.  So the scene comes out of the screen instead: stereo_depth
// (1.75, the settings panel's "3D depth") is how far before the farthest
// things Mario is drawn.  At 1.75 he stands two metres before the screen and
// the ground before him nearer still: a model of the world reaching out of
// the screen, several times the depth.  The convergence that gives is stereo_depth / stereo_far times
// Mario's depth (or that of what the camera looks at, if nearer); it follows
// the camera smoothly, and jumps when the camera does.  Nothing is drawn more
// than kStereoNear eye distances apart before the screen (2.5: 1.3 m from the
// player with the screen 4.5 m away), whatever comes right up to the camera.
// The HUD (the draws between the HUD markers: counters, text, menus, the
// pointer's cursor) would look wrong on the screen itself, behind the scene
// it covers.  It floats before the screen as a whole, where the ground
// half as far as Mario is drawn (stereo_far - 2 * stereo_depth, when that is
// before the screen).  Everything else drawn flat stays on the screen.
// The pointer's cursor is part of the HUD, but floating there it stopped
// short of the scene it points into (the eyes on what it pointed at saw it
// double).  While it points into the scene it is drawn as far apart as the
// point under it (port_vr_pointer_depth: the game's own ray through the
// cursor against the map), so it lies on what it points at; on menus it
// stays with the HUD.
// Cost: the GPU's time for a frame goes mostly with the pixels drawn, so the
// two pictures are smaller than the single one (stereo_resolution, 0.8:
// 1638x922 for 2048x1152, still about a texel for each display pixel with
// the screen 4.5 m away).  They go into the lower left part of the layers'
// images as they are, and the compositor does the one scaling to the display.
// ---------------------------------------------------------------------------
const float kStereoNear = 2.5f;  // the nearest things' distance apart before the screen, in eye distances
gpu::EfbTarget sFlatPair[2];    // the left and the right eye's picture
bool sFlatRightFresh = false;   // the right one was drawn since its layer last took it
bool sStereoFrame = false;      // the game frame on show is rendered as a stereo pair
bool sStereoShown = false;      // the picture last finished for the screen is a stereo pair
// The screen's 3D pictures (the giant screen's gameplay, a flight on the
// virtual screen) follow the GPU's load as the diorama's eyes do: they are
// drawn smaller while it cannot keep up (the screen's render scale, see
// updateScale).  A smaller single picture goes into sFlatPair[0] and is
// shown through the layer's image rectangle, as a pair's pictures are; menus
// and movies keep the full size (sFlat).
bool sScaledFrame = false;      // the game frame on show is drawn as one smaller picture
bool sScaledShown = false;      // the picture last finished for the screen is one
int sPictureW = 0, sPictureH = 0;  // the size of the pictures last finished in sFlatPair
float sConvergence = 0.0f;      // game units, following the camera
float sStereoShift = 0.0f;      // the farthest things' shift for one eye, in half screen widths
float sStereoHudShift = 0.0f;   // the HUD's, the other way
float sPointerParallax = -1.0f; // the pointer cursor's shift on the scene, in shifts of the farthest things
bool sPointerOnHud = false;     // the pointer is on menus: its cursor goes with the HUD
// The depth of the point under the game's pointer cursor (see
// port_vr_pointer_depth).
std::atomic<float> sPointerDepth{0.0f};
std::atomic<int64_t> sPointerDepthAt{0};

// Once per frame of a stereo pair: the convergence for the frame's camera,
// and the shifts for the distance between the player's eyes.
void updateStereo(const vr::FrameInfo& frame, const gpu::CameraInfo& cam, float dt) {
    auto depth = [&cam](const float* p) { return -(cam.view[8] * p[0] + cam.view[9] * p[1] + cam.view[10] * p[2] + cam.view[11]); };
    float d = depth(cam.watch);
    if (cam.flags & PORT_GX_CAMERA_PLAYER) {
        float player = depth(cam.player);
        if (player > 50.0f) d = d > 50.0f ? fminf(d, player) : player;
    }
    if (!(d > 50.0f)) d = 1500.0f;  // nothing in front of the camera to go by
    float target = fminf(6000.0f, fmaxf(150.0f, d * sStereoDepth / sStereoFar));
    if (!sStereoShown || sConvergence <= 0.0f || target > 2.0f * sConvergence || target < 0.5f * sConvergence) {
        sConvergence = target;  // the first frame, or a cut
    } else {
        sConvergence += (target - sConvergence) * (1.0f - powf(0.5f, dt / 0.4f));
    }
    float ipd = xm::length(frame.eyes[1].position - frame.eyes[0].position);
    ipd = ipd > 0.045f && ipd < 0.08f ? ipd : 0.063f;
    sStereoShift = sStereoFar * ipd / screenWidth();
    sStereoHudShift = fminf(kStereoNear, fmaxf(0.0f, 2.0f * sStereoDepth - sStereoFar)) * ipd / screenWidth();
    // The cursor follows the depth under it quickly, but not in jumps as it
    // crosses an edge.
    float under = port_host_time_ns() - sPointerDepthAt.load() < 250000000 ? sPointerDepth.load() : 0.0f;
    float parallax = under > 1.0f ? fminf(kStereoNear / sStereoFar, fmaxf(-1.0f, sConvergence / under - 1.0f)) : -1.0f;
    sPointerParallax += (parallax - sPointerParallax) * (1.0f - powf(0.5f, dt / 0.05f));
    sPointerOnHud = (cam.flags & PORT_GX_CAMERA_POINTER_UI) != 0;
}

GLuint compile(GLenum type, const char* fmt, bool withCommon) {
    char src[8192];
    if (withCommon) {
        snprintf(src, sizeof(src), fmt, kCommon);
    } else {
        snprintf(src, sizeof(src), "%s", fmt);
    }
    GLuint s = glCreateShader(type);
    const char* p = src;
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        port_fatal("vr shader compile failed: %s", log);
    }
    return s;
}

GLuint link(const char* vs, const char* fs) {
    GLuint p = glCreateProgram();
    glAttachShader(p, compile(GL_VERTEX_SHADER, vs, false));
    glAttachShader(p, compile(GL_FRAGMENT_SHADER, fs, true));
    glLinkProgram(p);
    return p;
}

// kBlitFs with `source` as its sourceColor() (the common code goes in when
// compile() formats it).
BlitProgram linkBlit(const char* source) {
    char fs[8192];
    snprintf(fs, sizeof(fs), kBlitFs, "%s", source);
    BlitProgram b;
    b.program = link(kBlitVs, fs);
    b.tex = glGetUniformLocation(b.program, "uTex");
    b.depth = glGetUniformLocation(b.program, "uDepth");
    b.sky = glGetUniformLocation(b.program, "uSky");
    b.brightness = glGetUniformLocation(b.program, "uBrightness");
    b.vignette = glGetUniformLocation(b.program, "uVignette");
    b.tabletop = glGetUniformLocation(b.program, "uTabletop");
    b.skyTint = glGetUniformLocation(b.program, "uSkyTint");
    b.wipe = glGetUniformLocation(b.program, "uWipe");
    b.wipeColor = glGetUniformLocation(b.program, "uWipeColor");
    b.casPeak = glGetUniformLocation(b.program, "uCasPeak");
    b.casScale = glGetUniformLocation(b.program, "uCasScale");
    return b;
}

void ensureTarget(gpu::EfbTarget& t, int w, int h) {
    if (t.width != w || t.height != h) {
        if (t.fbo) gpu::renderer().destroyTarget(t);
        t = gpu::renderer().createTarget(w, h);
    }
}

// A panel of the given width (height from the texture aspect) at `center`,
// facing +Z.
xm::Mat4 panelModel(xm::Vec3 center, float width, float aspect, xm::Quat orientation = {0, 0, 0, 1}) {
    xm::Mat4 m = xm::poseMatrix(orientation, center);
    xm::Mat4 s = xm::Mat4::identity();
    s.at(0, 0) = width;
    s.at(1, 1) = width / aspect;
    return m * s;
}

void drawQuadUv(GLuint texture, const xm::Mat4& mvp, bool opaque, float alpha, float u0, float v0, float u1, float v1,
                float brightness = overlayBrightness()) {
    glUseProgram(sQuadProgram);
    glUniformMatrix4fv(sQuadMvp, 1, GL_FALSE, mvp.m);
    glUniform4f(sQuadUvRect, u0, v0, u1, v1);
    glUniform1f(sQuadOpaque, opaque ? 1.0f : 0.0f);
    glUniform1f(sQuadBrightness, brightness);
    glUniform1f(sQuadAlpha, alpha);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindSampler(0, 0);
    glUniform1i(sQuadTex, 0);
    if (opaque) {
        glDisable(GL_BLEND);
    } else {
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    glBindVertexArray(sVao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
}

void drawQuad(GLuint texture, const xm::Mat4& mvp, bool opaque, float alpha, float brightness = overlayBrightness()) {
    drawQuadUv(texture, mvp, opaque, alpha, 0.0f, 0.0f, 1.0f, 1.0f, brightness);
}

void drawPanel(const gpu::EfbTarget& tex, const xm::Mat4& mvp, bool opaque) { drawQuad(tex.color, mvp, opaque, 1.0f); }

bool handHudBaseAvailable() {
    if (sSaveWindowVisible.load() || sGalaxyQuestVr.load() || !sHandHud.load() || !sVrMode || vr::settingsShown() || sPausePoseActive) return false;
    if (gpu::renderer().camera().flags & PORT_GX_CAMERA_POINTER_UI) return false;
    return true;
}

bool handHudNarrative() {
    if (!handHudBaseAvailable()) return false;
    const uint32_t flags = gpu::renderer().camera().flags;
    // Keep actual conversations on the stable panel in front of the player.
    if ((flags & PORT_GX_CAMERA_TEXT_UI) || (!(flags & PORT_GX_CAMERA_SCRIPTED) && sHandHudNarrativeHold <= 0.0f)) return false;
    std::lock_guard<std::mutex> lock(sHandPoseLock);
    return sHandPose[0].valid;
}

bool handHudGameplay() {
    if (!handHudBaseAvailable()) return false;
    const uint32_t flags = gpu::renderer().camera().flags;
    if (flags & (PORT_GX_CAMERA_TEXT_UI | PORT_GX_CAMERA_SCRIPTED)) return false;
    std::lock_guard<std::mutex> lock(sHandPoseLock);
    // Do not make half the counters disappear if one controller goes to
    // sleep: the normal HUD returns until both hands are tracked again.
    return sHandPose[0].valid && sHandPose[1].valid;
}

bool handHudOnHands() {
    return handHudGameplay() || handHudNarrative();
}

void drawHandHud(const vr::FrameInfo& frame, const xm::Mat4& viewProj) {
    if (!handHudOnHands() || !sHud.color) return;
    bool narrative = handHudNarrative();
    HandPose hands[2];
    {
        std::lock_guard<std::mutex> lock(sHandPoseLock);
        hands[0] = sHandPose[0];
        hands[1] = sHandPose[1];
    }
    xm::Vec3 head = (frame.eyes[0].position + frame.eyes[1].position) * 0.5f;
    constexpr float width = 0.17f;
    constexpr float aspect = 800.0f / 405.0f;
    // Bias the split right so counters around the HUD's middle stay together
    // on the left-hand card instead of being cut between both hands.
    constexpr float split = 0.56f;
    for (int h = 0; h < 2; h++) {
        if (narrative && h != 0) continue;
        if (!hands[h].valid) continue;
        xm::Vec3 handRight = xm::rotate(hands[h].orientation, {1, 0, 0});
        xm::Vec3 center = hands[h].position + handRight * (h == 0 ? -0.025f : 0.025f);
        xm::Vec3 normal = head - center;
        if (xm::length(normal) < 0.05f) continue;
        normal = xm::normalize(normal);
        xm::Vec3 up{0, 1, 0};
        xm::Vec3 right = xm::cross(up, normal);
        if (xm::length(right) < 0.01f) right = handRight - normal * xm::dot(handRight, normal);
        if (xm::length(right) < 0.01f) continue;
        right = xm::normalize(right);
        up = xm::normalize(xm::cross(normal, right));
        xm::Mat4 basis = xm::Mat4::identity();
        const xm::Vec3 axes[3] = {right, up, normal};
        for (int c = 0; c < 3; c++) {
            basis.at(0, c) = axes[c].x;
            basis.at(1, c) = axes[c].y;
            basis.at(2, c) = axes[c].z;
        }
        xm::Quat orientation = xm::quatFromMatrix(basis);
        if (narrative) {
            // On a scripted 3D story scene, keep the whole card together on
            // the left palm. Conversations still use the steady world panel.
            drawQuad(sHud.color, viewProj * panelModel(center + xm::Vec3{0, 0.10f, 0}, width, aspect, orientation), false, 1.0f);
            continue;
        }
        float u0 = h == 0 ? 0.0f : split;
        float u1 = h == 0 ? split : 1.0f;
        // Keep only the four corners: counters at the top and the star-bit /
        // contextual indicators at the bottom. The middle band with character
        // dialogue remains on the full HUD panel.
        drawQuadUv(sHud.color, viewProj * panelModel(center + xm::Vec3{0, 0.145f, 0}, width, aspect, orientation), false, 1.0f, u0, 0.55f, u1,
                   1.0f);
        drawQuadUv(sHud.color, viewProj * panelModel(center + xm::Vec3{0, 0.050f, 0}, width, aspect, orientation), false, 1.0f, u0, 0.0f, u1,
                   0.45f);
    }
}

// Distance along the ray to the plane of a panel facing +Z (1 m if parallel
// or behind).
float panelDistance(xm::Vec3 o, xm::Vec3 d, xm::Vec3 center, xm::Vec3 normal = {0, 0, 1}) {
    float dn = xm::dot(d, normal);
    if (fabsf(dn) < 1e-4f) return 1.0f;
    float t = xm::dot(center - o, normal) / dn;
    return t > 0.0f ? t : 1.0f;
}

// Freeze the pause UI in front of where the player is looking when it opens.
// It is intentionally not head-locked: the player can look around it, and a
// later open takes a new pose if they have walked elsewhere in the room.
void capturePausePose(const vr::FrameInfo& frame) {
    xm::Vec3 head = (frame.eyes[0].position + frame.eyes[1].position) * 0.5f;
    xm::Vec3 forward = xm::rotate(frame.eyes[0].orientation, {0, 0, -1}) + xm::rotate(frame.eyes[1].orientation, {0, 0, -1});
    forward.y = 0.0f;
    if (xm::length(forward) < 0.05f) forward = {0, 0, -1};
    forward = xm::normalize(forward);
    xm::Vec3 up{0, 1, 0};
    xm::Vec3 right = xm::normalize(xm::cross(forward, up));
    xm::Vec3 normal = forward * -1.0f;

    sPauseHudCenter = head + forward * 1.0f - up * 0.08f;
    sPauseHudRight = right;
    sPauseHudUp = up;
    sPauseHudNormal = normal;
    xm::Mat4 basis = xm::Mat4::identity();
    xm::Vec3 axes[3] = {right, up, normal};
    for (int c = 0; c < 3; c++) {
        basis.at(0, c) = axes[c].x;
        basis.at(1, c) = axes[c].y;
        basis.at(2, c) = axes[c].z;
    }
    sPauseHudOrientation = xm::quatFromMatrix(basis);

    // Match the established layout: the VR panel sits at the menu's right,
    // a little nearer, and turns inward to face the captured head position.
    xm::Vec3 settingsCenter = sPauseHudCenter + right * 0.60f - up * 0.04f + normal * 0.12f;
    xm::Vec3 settingsNormal = xm::normalize(head - settingsCenter);
    xm::Vec3 settingsRight = xm::normalize(xm::cross(up, settingsNormal));
    xm::Vec3 settingsUp = xm::normalize(xm::cross(settingsNormal, settingsRight));
    vr::settingsSetPose(settingsCenter, settingsRight, settingsUp, settingsNormal);
    sPausePoseActive = true;
    port_log("vr: pause menu placed from head %.2f %.2f %.2f toward %.2f %.2f %.2f; centre %.2f %.2f %.2f", head.x, head.y, head.z,
             forward.x, forward.y, forward.z, sPauseHudCenter.x, sPauseHudCenter.y, sPauseHudCenter.z);
}

// The model's intake is 140.7 mm forward of its grip.
constexpr float kVacuumScale = 0.94f;
constexpr float kVacuumMouth = 0.1407f * kVacuumScale;
constexpr float kVacuumChamberRadius = 0.035f;
constexpr float kVacuumBitRadius = 0.0115f;
const xm::Vec3 kVacuumChamberOffset{0, 0.129f, -0.032f};

void updateVacuumChamber(float dt, const vr::FrameInfo& frame) {
    std::array<VacuumStoredBit, kVacuumDisplayCapacity> collected;
    {
        std::lock_guard<std::mutex> lock(sVacuumBitsLock);
        collected = sVacuumBits;
        sVacuumFrameBitCount = sVacuumBitCount;
    }
    if (dt <= 0.0f) return;
    const bool held = sVacuumHeld && sAimValid && xm::length(xm::cross(sAimDir, sAimUp)) > 0.01f;
    const xm::Vec3 forward = held ? sAimDir : xm::Vec3{0, -1, 0};
    const xm::Vec3 right = xm::normalize(xm::cross(forward, held ? sAimUp : sVacuumFacing));
    const xm::Vec3 up = xm::cross(right, forward);
    const xm::Vec3 center = held ? sAimOrigin + (up * (kVacuumChamberOffset.y - 0.073f) -
                                               forward * kVacuumChamberOffset.z) * kVacuumScale : sVacuumHip;
    static xm::Vec3 lastCenter{}, lastVelocity{}, lastForward{}, lastUp{};
    static bool tracked = false;
    static float tapCooldown = 0.0f, tapMotionTime = 0.0f;
    tapCooldown = fmaxf(0.0f, tapCooldown - dt);
    tapMotionTime = held ? fmaxf(0.0f, tapMotionTime - dt) : 0.0f;
    float impact = 0.0f;
    xm::Vec3 acceleration{0, -9.8f, 0};
    if (held && tracked && dt < 0.05f) {
        const xm::Vec3 velocity = (center - lastCenter) * (1.0f / dt);
        if (xm::length(velocity) > 0.09f ||
            fmaxf(xm::length(forward - lastForward), xm::length(up - lastUp)) > 0.45f * dt) {
            tapMotionTime = 0.12f;  // the bits may strike just after the hand stops
        }
        xm::Vec3 handAcceleration = (velocity - lastVelocity) * (1.0f / dt);
        float magnitude = xm::length(handAcceleration);
        if (magnitude > 22.0f) handAcceleration = handAcceleration * (22.0f / magnitude);
        acceleration = acceleration - handAcceleration;
        lastVelocity = velocity;
    } else {
        lastVelocity = {};
    }
    tracked = held;
    lastCenter = center;
    lastForward = forward;
    lastUp = up;
    const xm::Vec3 gravity{xm::dot(acceleration, right), xm::dot(acceleration, up), -xm::dot(acceleration, forward)};
    const float step = fminf(dt, 0.02f) * 0.5f;
    for (int i = 0; i < sVacuumFrameBitCount; ++i) {
        auto& bit = sVacuumFrameBits[i];
        if (bit.stored.serial != collected[i].serial) {
            bit = {collected[i], {0.004f * (i % 5 - 2), 0.012f, -0.020f}, {0, 0.10f, 0.24f}};
        }
    }
    const float wallRadius = kVacuumChamberRadius - kVacuumBitRadius;
    const float spacing = 1.95f * kVacuumBitRadius;
    for (int iteration = 0; iteration < 2; ++iteration) {
        for (int i = 0; i < sVacuumFrameBitCount; ++i) {
            auto& bit = sVacuumFrameBits[i];
            bit.velocity = (bit.velocity + gravity * step) * 0.96f;
            bit.position = bit.position + bit.velocity * step;
            for (int j = 0; j < i; ++j) {
                auto& other = sVacuumFrameBits[j];
                const xm::Vec3 delta = bit.position - other.position;
                const float distance = xm::length(delta);
                if (distance >= spacing || distance < 0.00001f) continue;
                const xm::Vec3 n = delta * (1.0f / distance);
                const xm::Vec3 separation = n * ((spacing - distance) * 0.5f);
                bit.position = bit.position + separation;
                other.position = other.position - separation;
                const float approach = xm::dot(bit.velocity - other.velocity, n);
                if (approach < 0.0f) {
                    impact = fmaxf(impact, -approach * 0.68f);
                    bit.velocity = bit.velocity - n * (0.6f * approach);
                    other.velocity = other.velocity + n * (0.6f * approach);
                }
            }
        }
        for (int i = 0; i < sVacuumFrameBitCount; ++i) {
            auto& bit = sVacuumFrameBits[i];
            const float distance = xm::length(bit.position);
            if (distance <= wallRadius) continue;
            const xm::Vec3 normal = bit.position * (1.0f / distance);
            bit.position = normal * wallRadius;
            const float outward = fmaxf(0.0f, xm::dot(bit.velocity, normal));
            impact = fmaxf(impact, outward);
            bit.velocity = (bit.velocity - normal * (1.25f * outward)) * 0.86f;
        }
    }
    if (tapMotionTime > 0.0f && tapCooldown == 0.0f && impact > 0.026f) {
        const xm::Vec3 head = (frame.eyes[0].position + frame.eyes[1].position) * 0.5f;
        const xm::Vec3 headRight = xm::rotate(frame.eyes[0].orientation, {1, 0, 0});
        const float pan = fmaxf(-1.0f, fminf(1.0f, xm::dot(center - head, headRight) / 0.45f));
        const float strength = fminf(1.0f, 0.28f + (impact - 0.026f) * 1.7f);
        port_audio_vacuum_tap(strength, pan);
        tapCooldown = 0.060f;
    }
}

GLuint uploadVacuumGlass(GLsizei& count) {
    std::vector<vacuum_mesh::Vertex> vertices;
    constexpr int rings = 8, sides = 16;
    auto sphere = [](int ring, int side) {
        const float a = ring * 3.14159265f / rings, b = side * 6.2831853f / sides;
        return xm::Vec3{sinf(a) * cosf(b), cosf(a), sinf(a) * sinf(b)};
    };
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < sides; ++s) {
            xm::Vec3 a = sphere(r, s), b = sphere(r + 1, s);
            xm::Vec3 c = sphere(r, s + 1), d = sphere(r + 1, s + 1);
            for (xm::Vec3 p : {a, c, b, b, c, d}) {
                vertices.push_back({{(int16_t)lroundf(p.x * 10000), (int16_t)lroundf(p.y * 10000), (int16_t)lroundf(p.z * 10000)},
                                    {255, 255, 255, 255}});
            }
        }
    }
    GLuint vao, buffer;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(vertices[0]), vertices.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_SHORT, GL_FALSE, sizeof(vacuum_mesh::Vertex), nullptr);
    glVertexAttribPointer(1, 3, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(vacuum_mesh::Vertex),
                          reinterpret_cast<void*>(offsetof(vacuum_mesh::Vertex, color)));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    count = (GLsizei)vertices.size();
    return vao;
}

bool drawStarBitVacuum(const vr::EyeInfo& eye, GLuint fbo, const vr::Extent& viewport, xm::Vec3 origin, xm::Vec3 forward, xm::Vec3 up) {
    const xm::Mat4 viewProj = eye.proj * eye.view;
    const int width = eye.width, height = eye.height;
    static GLuint program = 0, vao = 0, depth = 0, glassVao = 0;
    static GLsizei glassVertices = 0;
    static GLint mvp = -1, modelMatrix = -1, tint = -1, eyePosition = -1, reflection = -1;
    static int depthWidth = 0, depthHeight = 0;
    if (!program) {
        program = link(R"(#version 320 es
layout(location=0) in vec3 aPosition;
layout(location=1) in vec3 aColor;
uniform mat4 uMvp;
uniform mat4 uModel;
out vec3 vColor;
out vec3 vStagePosition;
out vec3 vGlassNormal;
void main() {
    vec3 vPosition = aPosition * 0.0001;
    gl_Position = uMvp * vec4(vPosition, 1.0);
    vStagePosition = (uModel * vec4(vPosition, 1.0)).xyz;
    vGlassNormal = mat3(uModel) * vPosition;
    vColor = aColor;
})", R"(#version 320 es
precision highp float;
in vec3 vColor;
in vec3 vStagePosition;
in vec3 vGlassNormal;
uniform vec4 uTint;
uniform vec3 uEyePosition;
uniform float uReflection;
out vec4 color;

void main() {
    vec3 base = vColor * uTint.rgb;
    vec3 view = normalize(uEyePosition - vStagePosition);
    // A broad overhead highlight and a cooler reflection from the side.
    vec3 overhead = vec3(-0.36, 0.87, 0.34);
    vec3 side = vec3(0.89, 0.39, -0.23);
    if (uTint.a < 1.0) {
        vec3 normal = normalize(vGlassNormal);
        float rim = 1.0 - clamp(dot(normal, view), 0.0, 1.0);
        vec3 reflected = reflect(-view, normal);
        float glint = smoothstep(0.81, 0.98, dot(reflected, overhead));
        float sheen = (0.22 * rim * rim + 0.12 * glint * rim) * uReflection;
        float alpha = uTint.a * mix(0.20, 1.0, rim * rim);
        color = vec4(base * alpha + vec3(0.70, 0.83, 0.97) * sheen, alpha + (1.0 - alpha) * sheen);
    } else {
        vec3 gradient = cross(dFdx(vStagePosition), dFdy(vStagePosition));
        vec3 normal = gradient * inversesqrt(max(dot(gradient, gradient), 1e-24));
        if (dot(normal, view) < 0.0) normal = -normal;
        vec3 reflected = reflect(-view, normal);
        float warm = smoothstep(0.72, 0.99, dot(reflected, overhead));
        float cool = smoothstep(0.78, 1.0, dot(reflected, side));
        vec3 shine = warm * vec3(0.42, 0.35, 0.23) + cool * vec3(0.13, 0.19, 0.27);
        color = vec4(base + (1.0 - clamp(base, 0.0, 1.0)) * shine * uReflection, 1.0);
    }
}
)");
        mvp = glGetUniformLocation(program, "uMvp");
        modelMatrix = glGetUniformLocation(program, "uModel");
        tint = glGetUniformLocation(program, "uTint");
        eyePosition = glGetUniformLocation(program, "uEyePosition");
        reflection = glGetUniformLocation(program, "uReflection");
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        GLuint vertexBuffer, indexBuffer;
        glGenBuffers(1, &vertexBuffer);
        glGenBuffers(1, &indexBuffer);
        glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(vacuum_mesh::kVertices), vacuum_mesh::kVertices, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 3, GL_SHORT, GL_FALSE, sizeof(vacuum_mesh::Vertex), nullptr);
        glVertexAttribPointer(1, 3, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(vacuum_mesh::Vertex),
                              reinterpret_cast<void*>(offsetof(vacuum_mesh::Vertex, color)));
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(vacuum_mesh::kIndices), vacuum_mesh::kIndices, GL_STATIC_DRAW);
        glGenRenderbuffers(1, &depth);
        glassVao = uploadVacuumGlass(glassVertices);
    }
    // The eye composite normally has only a color attachment. Reuse one
    // depth buffer for the collector's self-occlusion in both eyes.
    if (width != depthWidth || height != depthHeight) {
        glBindRenderbuffer(GL_RENDERBUFFER, depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, width, height);
        depthWidth = width;
        depthHeight = height;
    }
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        return false;
    }
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glClearDepthf(1.0f);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_BLEND);
    glUseProgram(program);
    glUniform3f(eyePosition, eye.position.x, eye.position.y, eye.position.z);
    glBindVertexArray(vao);
    xm::Vec3 right = xm::normalize(xm::cross(forward, up));
    up = xm::cross(right, forward);
    xm::Mat4 pose = xm::Mat4::identity();
    xm::Vec3 axes[] = {right * kVacuumScale, up * kVacuumScale, forward * -kVacuumScale, origin};
    for (int i = 0; i < 4; ++i) {
        pose.at(0, i) = axes[i].x;
        pose.at(1, i) = axes[i].y;
        pose.at(2, i) = axes[i].z;
    }
    auto drawPart = [&](vacuum_mesh::Part part, const xm::Mat4& model, float light, float reflectivity) {
        xm::Mat4 transform = viewProj * model;
        glUniformMatrix4fv(mvp, 1, GL_FALSE, transform.m);
        glUniformMatrix4fv(modelMatrix, 1, GL_FALSE, model.m);
        glUniform4f(tint, light, light, light, 1.0f);
        glUniform1f(reflection, reflectivity);
        glDrawElements(GL_TRIANGLES, part.count, GL_UNSIGNED_SHORT,
                       reinterpret_cast<void*>(part.first * sizeof(uint16_t)));
    };
    const float brightness = hudBrightness();
    drawPart(vacuum_mesh::kBody, pose, brightness, brightness);
    xm::Mat4 fanPose = pose * xm::poseMatrix({0, 0, sinf(sVacuumSpin * 0.5f), cosf(sVacuumSpin * 0.5f)}, {0, 0.073f, -0.0737f});
    drawPart(vacuum_mesh::kFan, fanPose, brightness, 0.65f * brightness);
    drawPart(vacuum_mesh::kRing, pose, brightness * (0.16f + 1.1f * sVacuumGlow), 0.0f);
    xm::Mat4 chamber = pose * xm::translation(kVacuumChamberOffset);
    const float modelRadius = sVacuumModelRadius.load();
    if (sVacuumFrameBitCount > 0 && modelRadius > 0.0f) {
        const float size = kVacuumBitRadius / modelRadius;
        const xm::Mat4 token = chamber * xm::scale(size);
        gpu::EyeView bitEye{};
        vr::toRowMajor(eye.view * token, bitEye.view);
        vr::toRowMajor(eye.proj, bitEye.proj);
        gpu::EfbTarget target{fbo, 0, 0, viewport.width, viewport.height};
        // Each color shares one recorded material and geometry across its instances.
        std::array<bool, kVacuumDisplayCapacity> drawn{};
        for (int i = 0; i < sVacuumFrameBitCount; ++i) {
            if (drawn[i]) continue;
            const uint32_t rgb = sVacuumFrameBits[i].stored.rgb();
            float offsets[3 * kVacuumDisplayCapacity];
            int count = 0;
            for (int j = i; j < sVacuumFrameBitCount; ++j) {
                const auto& bit = sVacuumFrameBits[j];
                if (bit.stored.rgb() != rgb) continue;
                const auto offset = bit.position * (1.0f / size);
                offsets[count * 3 + 0] = offset.x;
                offsets[count * 3 + 1] = offset.y;
                offsets[count * 3 + 2] = offset.z;
                drawn[j] = true;
                ++count;
            }
            gpu::renderer().renderVacuumBits(target, bitEye, rgb, offsets, count);
        }
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glUseProgram(program);
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquation(GL_FUNC_ADD);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glDepthMask(GL_FALSE);
    const xm::Mat4 glass = chamber * xm::scale(kVacuumChamberRadius);
    const xm::Mat4 glassMvp = viewProj * glass;
    glBindVertexArray(glassVao);
    glUniformMatrix4fv(mvp, 1, GL_FALSE, glassMvp.m);
    glUniformMatrix4fv(modelMatrix, 1, GL_FALSE, glass.m);
    glUniform4f(tint, 0.52f * brightness, 0.82f * brightness, brightness, 0.30f);
    glUniform1f(reflection, brightness);
    glDrawArrays(GL_TRIANGLES, 0, glassVertices);
    glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    return true;
}

// Beam from the pointing hand to where it points, plus a reticle there.
void drawLaser(const vr::EyeInfo& eye, const xm::Mat4& viewProj, bool vacuumDrawn) {
    const float brightness = sVrMode ? hudBrightness() : overlayBrightness();
    const bool vacuumGameplay = sVrMode && sVacuumCollectionMode.load() != 0 && !sAimOnPanel;
    const bool recentAim = vacuumGameplay && sLastAimAt && port_host_time_ns() - sLastAimAt < 80000000;
    if ((!sAimValid && !recentAim) || brightness <= 0.0f) return;
    // On the giant screen the game's own cursor shows where the controller
    // points, as on a TV: no beam from the controller to it.  The VR layer's
    // own panels have no cursor, so the beam stays for those.  Nor on any
    // screen in 3D, where the cursor lies in the scene's depth and a beam
    // would end on the screen's plane.
    if ((giantScreenActive() || sStereoShown) && !sVrMode && !sAimOnPanel && !vr::setupActive()) return;
    const float beamStart = vacuumDrawn ? kVacuumMouth : 0.0f;
    const float aimLength = vacuumGameplay ? fmaxf(sAimLength, kVacuumMouth + 0.03f) : sAimLength;
    xm::Vec3 p0 = sAimOrigin + sAimDir * beamStart, p1 = sAimOrigin + sAimDir * aimLength;
    xm::Vec3 toEye = xm::normalize(eye.position - (p0 + p1) * 0.5f);
    xm::Vec3 across = xm::normalize(xm::cross(sAimDir, toEye));
    // A little wider at the far end, so a beam reaching metres into the
    // world stays visible there.
    xm::Vec3 side = across * 0.0012f, side1 = across * (0.0012f + 0.0008f * sAimLength);
    glUseProgram(sLaserProgram);
    glUniformMatrix4fv(sLaserMvp, 1, GL_FALSE, viewProj.m);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glBindVertexArray(sVao);
    // Beam: corners ordered for a strip (x across, y along).
    float beam[12] = {p0.x - side.x, p0.y - side.y, p0.z - side.z, p0.x + side.x, p0.y + side.y, p0.z + side.z,
                      p1.x - side1.x, p1.y - side1.y, p1.z - side1.z, p1.x + side1.x, p1.y + side1.y, p1.z + side1.z};
    glUniform3fv(sLaserCorners, 4, beam);
    glUniform4f(sLaserColor, 0.75f, 0.9f, 1.0f, 0.8f * brightness);
    glUniform1i(sLaserShape, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    // Reticle facing the eye, sized to stay readable with distance; it swells
    // and brightens for a moment when the pointer touches a new target.
    float pulse = 1.0f - (float)(port_host_time_ns() - sTouchPulseAt.load()) / 250000000.0f;
    pulse = pulse > 0.0f ? pulse : 0.0f;
    float r = (0.008f + 0.01f * aimLength) * (1.0f + 0.6f * pulse);
    xm::Vec3 n = xm::normalize(eye.position - p1);
    xm::Vec3 u = xm::normalize(xm::cross(fabsf(n.y) < 0.9f ? xm::Vec3{0, 1, 0} : xm::Vec3{1, 0, 0}, n));
    xm::Vec3 v = xm::cross(n, u);
    u = u * r;
    v = v * r;
    float ret[12] = {p1.x - u.x - v.x, p1.y - u.y - v.y, p1.z - u.z - v.z, p1.x + u.x - v.x, p1.y + u.y - v.y, p1.z + u.z - v.z,
                     p1.x - u.x + v.x, p1.y - u.y + v.y, p1.z - u.z + v.z, p1.x + u.x + v.x, p1.y + u.y + v.y, p1.z + u.z + v.z};
    glUniform3fv(sLaserCorners, 4, ret);
    glUniform4f(sLaserColor, 1.0f, 0.95f + 0.05f * pulse, 0.55f + 0.45f * pulse, 0.95f * brightness);
    glUniform1i(sLaserShape, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
}

void updateSkipIndicator(float dt) {
    float progress;
    int forwarding;
    unsigned skips;
    port_skip_indicator(&progress, &forwarding, &skips);
    bool skipped = skips != sSkipsSeen;
    sSkipsSeen = skips;
    if (forwarding) {
        sSkipFill = 1.0f;
        sSkipAlpha = 1.0f;
        sSkipPop = -1.0f;
        sSkipSpin = fmodf(sSkipSpin + dt * 1.2f, 1.0f);
    } else if (sSkipForwarding || skipped) {
        sSkipPop = 0.0f;  // done: the full ring pops away
        sSkipFill = 0.0f;
        sSkipAlpha = 0.0f;
    } else {
        // Shown from a fifth of the hold on, so a tap (advancing a text box)
        // does not flash it; full when the skip happens.
        float fill = fminf(1.0f, fmaxf(0.0f, (progress - 0.2f) / 0.8f));
        sSkipFill = fill >= sSkipFill ? fill : fmaxf(fill, sSkipFill - dt * 2.5f);
        float alpha = progress > 0.2f ? 1.0f : 0.0f;
        sSkipAlpha = alpha > sSkipAlpha ? fminf(alpha, sSkipAlpha + dt / 0.12f) : fmaxf(alpha, sSkipAlpha - dt / 0.25f);
    }
    sSkipForwarding = forwarding;
    if (sSkipPop >= 0.0f) {
        sSkipPop += dt / 0.35f;
        if (sSkipPop >= 1.0f) sSkipPop = -1.0f;
    }
    sSkipDim = forwarding ? fminf(1.0f, sSkipDim + dt / 0.25f) : fmaxf(0.0f, sSkipDim - dt / 0.4f);
}

// Head-locked: 0.9 m ahead, a little right of and below the centre of view.
void drawSkipIndicator(const vr::FrameInfo& frame, const xm::Mat4& viewProj) {
    bool popping = sSkipPop >= 0.0f;
    float alpha = popping ? 1.0f - sSkipPop : sSkipAlpha;
    if (alpha <= 0.0f) return;
    xm::Quat q = frame.eyes[0].orientation;
    xm::Vec3 head = (frame.eyes[0].position + frame.eyes[1].position) * 0.5f;
    xm::Vec3 c = head + xm::rotate(q, xm::Vec3{0.22f, -0.18f, -0.9f});
    float half = 0.5f * 0.085f * (popping ? 1.0f + 0.4f * sSkipPop : 0.8f + 0.2f * sSkipAlpha);
    xm::Vec3 u = xm::rotate(q, xm::Vec3{half, 0.0f, 0.0f});
    xm::Vec3 v = xm::rotate(q, xm::Vec3{0.0f, half, 0.0f});
    float quad[12] = {c.x - u.x - v.x, c.y - u.y - v.y, c.z - u.z - v.z, c.x + u.x - v.x, c.y + u.y - v.y, c.z + u.z - v.z,
                      c.x - u.x + v.x, c.y - u.y + v.y, c.z - u.z + v.z, c.x + u.x + v.x, c.y + u.y + v.y, c.z + u.z + v.z};
    glUseProgram(sLaserProgram);
    glUniformMatrix4fv(sLaserMvp, 1, GL_FALSE, viewProj.m);
    glUniform3fv(sLaserCorners, 4, quad);
    glUniform4f(sLaserColor, 1.0f, 1.0f, 1.0f, alpha);
    glUniform1i(sLaserShape, 2);
    glUniform3f(sLaserRing, popping ? 1.0f : sSkipFill, sSkipForwarding ? sSkipSpin : -1.0f, popping ? 1.0f - sSkipPop : 0.0f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glBindVertexArray(sVao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
}

// Ray (stage space) against a panel; returns the Wii pointer position
// (-1..1, x right, y down) if it hits.
bool rayPanel(xm::Vec3 o, xm::Vec3 d, xm::Vec3 center, xm::Vec3 right, xm::Vec3 up, xm::Vec3 normal, float width, float aspect, float* px,
              float* py) {
    float dn = xm::dot(d, normal);
    if (fabsf(dn) < 1e-4f) return false;
    float t = xm::dot(center - o, normal) / dn;
    if (t <= 0.0f) return false;
    xm::Vec3 hit = o + d * t - center;
    float height = width / aspect;
    *px = xm::dot(hit, right) / (width * 0.5f);
    *py = -xm::dot(hit, up) / (height * 0.5f);
    return *px > -1.3f && *px < 1.3f && *py > -1.3f && *py < 1.3f;
}

bool rayPanel(xm::Vec3 o, xm::Vec3 d, xm::Vec3 center, float width, float aspect, float* px, float* py) {
    return rayPanel(o, d, center, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, width, aspect, px, py);
}


// Headset view for the game's object culling (see port_vr_cull_view) and the
// diorama's axes for Mario's movement (port_vr_move_axes), in world space.
std::mutex sCullLock;
bool sCullValid = false;
float sCullMtx[12], sAudioListenerMtx[12], sCullTanX = 1.0f, sCullTanY = 1.0f;
float sMainView[12];          // the game's main camera this frame (port_vr_main_view)
bool sMainViewValid = false;
xm::Vec3 sMoveRight{1, 0, 0}, sMoveUp{0, 1, 0}, sMoveForward{0, 0, -1};

void publishCullView(const vr::FrameInfo& frame, const gpu::CameraInfo& cam) {
    // Centre eye in stage space.
    const vr::EyeInfo& e0 = frame.eyes[0];
    const vr::EyeInfo& e1 = frame.eyes[1];
    xm::Vec3 pos = (e0.position + e1.position) * 0.5f;
    xm::Quat q = e0.orientation;
    xm::Vec3 left = vr::stageDirToWorld(sRig, xm::rotate(q, {-1, 0, 0}));
    xm::Vec3 up = vr::stageDirToWorld(sRig, xm::rotate(q, {0, 1, 0}));
    xm::Vec3 fwd = vr::stageDirToWorld(sRig, xm::rotate(q, {0, 0, -1}));
    xm::Vec3 p = vr::stageToWorld(sRig, sRigParams, pos);
    {
        static bool hadStaticPlayer = false;
        static xm::Vec3 lastStaticPlayer{0, 0, 0};
        std::lock_guard<std::mutex> playerLock(sTabletopPlayerLock);
        sTabletopPlayerValid = (cam.flags & PORT_GX_CAMERA_PLAYER) != 0;
        if (sTabletopPlayerValid) {
            sTabletopPlayerWorld = {cam.player[0], cam.player[1], cam.player[2]};
            sTabletopPlayerStage = vr::worldToStage(sRig, sRigParams, sTabletopPlayerWorld);
        }
        if (sRigParams.staticWorld && sTabletopPlayerValid) {
            // Pipes and same-scene zone warps can move Mario without creating
            // a new GameScene. Treat a jump as a new tabletop placement so
            // the fixed model never leaves him kilometres away in game space.
            if (hadStaticPlayer && xm::length(sTabletopPlayerWorld - lastStaticPlayer) > sRigParams.snapDistance) {
                sRecenterDiorama.store(kRecenterSameLevelWarp);
                port_log("tabletop: static Mario warped; automatic recenter requested");
            }
            lastStaticPlayer = sTabletopPlayerWorld;
            hadStaticPlayer = true;
        } else {
            hadStaticPlayer = false;
        }
    }
    std::lock_guard<std::mutex> lock(sCullLock);
    float m[12] = {left.x, up.x, fwd.x, p.x, left.y, up.y, fwd.y, p.y, left.z, up.z, fwd.z, p.z};
    memcpy(sCullMtx, m, sizeof(m));
    // Galaxy's 3-D mixer takes the same world-to-view matrix as its game
    // camera. Build one from the headset pose in the miniature's world so
    // every existing positional sound is automatically head-relative.
    xm::Vec3 right = left * -1.0f;
    xm::Vec3 back = fwd * -1.0f;
    float audio[12] = {right.x, right.y, right.z, -xm::dot(right, p), up.x, up.y, up.z, -xm::dot(up, p),
                       back.x,  back.y,  back.z,  -xm::dot(back, p)};
    memcpy(sAudioListenerMtx, audio, sizeof(audio));
    if (sGalaxyQuestVr.load()) {
        // GalaxyQuest 0.1.12 uses the recentered play space, independent of
        // head turns, for the stick's directions in the moving VR scene.
        sMoveRight = xm::normalize(xm::cross(sRig.forward, sRig.up));
        sMoveUp = sRig.up;
        sMoveForward = sRig.forward;
    } else if (sRigParams.staticWorld) {
        // These are the actual screen axes in game world space. Galaxy's own
        // movement code projects them onto Mario's curved ground and handles
        // the underside. Projecting them here as well (Test 8) lost the screen
        // orientation exactly where Mario was upside down.
        sMoveRight = xm::normalize(left * -1.0f);
        sMoveUp = xm::normalize(up);
        sMoveForward = xm::normalize(fwd);
        static bool wasUnder = false;
        xm::Vec3 playerUp{cam.playerUp[0], cam.playerUp[1], cam.playerUp[2]};
        bool under = (cam.flags & PORT_GX_CAMERA_PLAYER) && xm::length(playerUp) > 0.5f && xm::dot(xm::normalize(playerUp), sRig.up) < -0.25f;
        if (under != wasUnder) {
            port_log("tabletop: Mario %s; stick uses headset screen axes", under ? "on the underside" : "back on the near side");
            wasUnder = under;
        }
    } else {
        // Preserve the moving diorama's established headset-relative controls
        // exactly: flatten head forward against the displayed world up.
        xm::Vec3 moveUp = sRig.up;
        xm::Vec3 moveForward = fwd - moveUp * xm::dot(fwd, moveUp);
        float moveLength = xm::length(moveForward);
        if (moveLength < 0.001f) {
            moveForward = vr::stageDirToWorld(sRig, {0, 0, -1});
            moveForward = moveForward - moveUp * xm::dot(moveForward, moveUp);
            moveLength = xm::length(moveForward);
        }
        sMoveForward = moveForward * (1.0f / moveLength);
        sMoveRight = xm::normalize(xm::cross(sMoveForward, moveUp));
        sMoveUp = moveUp;
    }
    // Both eyes' field of view plus a margin for head motion before the next
    // game frame is shown.
    sCullTanX = frame.cullTanX * 1.35f;
    sCullTanY = frame.cullTanY * 1.35f;
    sCullValid = true;
}

extern "C" uint64_t port_gx_recording_frame(void);

// Aim ray in game world space (see port_vr_pointer_ray).
std::mutex sRayLock;
bool sRayValid = false;
float sRayWorld[6];
xm::Vec3 sVacuumIntakeWorld{};
float sVacuumArrivalRadius = 0.0f;
bool sVacuumIntakeValid = false;

}  // namespace

extern "C" int port_vr_pointer_in_world(void) { return sPointerInWorld.load(); }

extern "C" void port_vr_wipe(int kind, float closed, unsigned int rgb) {
    std::lock_guard<std::mutex> lock(sWipeLock);
    closed = closed < 0.0f ? 0.0f : closed > 1.0f ? 1.0f : closed;
    uint64_t frame = port_gx_recording_frame();
    // Two in one frame (a fade over the cinema frame's black): the more
    // closed one shows.
    if (frame == sWipeFrame && closed < sWipeClosed) {
        return;
    }
    sWipeKind = kind;
    sWipeClosed = closed;
    sWipeRgb = rgb;
    sWipeFrame = frame;
}

extern "C" int port_vr_diorama(void) { return sDioramaShown.load(); }
extern "C" void port_vr_save_window(int visible) { sSaveWindowVisible.store(visible != 0); }
extern "C" int port_vr_immersive_cutscenes(void) { return (sGalaxyQuestVr.load() || sImmersiveCutscenes.load()) ? 1 : 0; }
extern "C" int port_vr_live_dialogue(void) { return sLiveDialogue.load() && sDioramaShown.load(); }
extern "C" int port_vr_mission_intro_fade(void) { return sMissionIntroFade.load(); }

extern "C" float port_vr_particle_emission_scale(void) {
    if (!sDioramaShown.load()) return 1.0f;
    int quality = sParticleQuality.load();
    if (quality == 0) return 1.0f;
    if (quality == 2) return 0.5f;
    return sParticleEmissionScale.load();
}
extern "C" void port_vr_diorama_new_level(void) {
    sRecenterDiorama.store(kRecenterNewLevel);
    std::lock_guard<std::mutex> lock(sVacuumBitsLock);
    sVacuumBitCount = 0;
}

namespace {
std::atomic<const void*> sTransitHost{nullptr};
std::atomic<bool> sTransitIsRabbitPipe{false};
}  // namespace

extern "C" void port_vr_transit_begin(const void* host) {
    sTransitIsRabbitPipe.store(false);
    sTransitHost.store(host);
}

extern "C" void port_vr_rabbit_pipe_begin(const void* host) {
    sTransitIsRabbitPipe.store(true);
    sTransitHost.store(host);
}

extern "C" int port_vr_is_rabbit_pipe(const void* host) {
    return host && host == sTransitHost.load() && sTransitIsRabbitPipe.load();
}

extern "C" void port_vr_transit_end(const void* host) {
    const void* expected = host;
    sTransitHost.compare_exchange_strong(expected, nullptr);
}

extern "C" const void* port_vr_transit_host(void) { return sTransitHost.load(); }

extern "C" void port_vr_pointer_touched(unsigned long long id) {
    int64_t now = port_host_time_ns();
    if (id != sLastTouchId.load() || now - sLastTouchSeen.load() > 200000000) {
        sTouchPulseAt.store(now);  // a new target, or back after a gap
    }
    sLastTouchId.store(id);
    sLastTouchSeen.store(now);
}

extern "C" int port_vr_star_bit_collection_mode(void) { return sVacuumCollectionMode.load(); }

extern "C" void port_vr_star_bit_stored(unsigned char red, unsigned char green, unsigned char blue) {
    std::lock_guard<std::mutex> lock(sVacuumBitsLock);
    if (sVacuumBitCount == kVacuumDisplayCapacity) return;
    sVacuumBits[sVacuumBitCount++] = {{red, green, blue}, ++sVacuumBitSerial};
}

extern "C" int port_vr_star_bit_spent(unsigned char* color) {
    if (sVacuumCollectionMode.load() == 0) return 0;

    std::lock_guard<std::mutex> lock(sVacuumBitsLock);
    if (sVacuumBitCount == 0) return 0;
    const auto& stored = sVacuumBits[--sVacuumBitCount].color;
    std::copy(stored.begin(), stored.end(), color);
    return 1;
}

extern "C" int port_vr_vacuum_colors(uint32_t* colors, int capacity) {
    if (sVacuumCollectionMode.load() == 0) return 0;

    std::lock_guard<std::mutex> lock(sVacuumBitsLock);
    int count = 0;
    for (int i = 0; i < sVacuumBitCount && count < capacity; ++i) {
        const uint32_t rgb = sVacuumBits[i].rgb();
        if (std::find(colors, colors + count, rgb) == colors + count) colors[count++] = rgb;
    }
    return count;
}

extern "C" void port_vr_vacuum_model_radius(float radius) {
    sVacuumModelRadius.store(radius);
}

extern "C" int port_vr_star_bit_intake(float* position, float* arrivalRadius) {
    std::lock_guard<std::mutex> lock(sRayLock);
    if (!sVacuumIntakeValid) return 0;
    position[0] = sVacuumIntakeWorld.x;
    position[1] = sVacuumIntakeWorld.y;
    position[2] = sVacuumIntakeWorld.z;
    if (arrivalRadius) *arrivalRadius = sVacuumArrivalRadius;
    return 1;
}

extern "C" void port_vr_pointer_depth(float depth) {
    sPointerDepth.store(depth);
    sPointerDepthAt.store(port_host_time_ns());
}

extern "C" void port_vr_pointer_reach(float distance) {
    sReachWorld.store(distance);
    sReachAt.store(port_host_time_ns());
}

extern "C" int port_vr_pointer_ray(float* origin, float* dir) {
    std::lock_guard<std::mutex> lock(sRayLock);
    if (!sRayValid || !sPointerInWorld.load()) return 0;
    memcpy(origin, sRayWorld, 3 * sizeof(float));
    memcpy(dir, sRayWorld + 3, 3 * sizeof(float));
    return 1;
}

extern "C" int port_vr_cull_view(float* cameraMtx, float* tanHalfX, float* tanHalfY) {
    std::lock_guard<std::mutex> lock(sCullLock);
    if (!sCullValid) return 0;
    memcpy(cameraMtx, sCullMtx, sizeof(sCullMtx));
    *tanHalfX = sCullTanX;
    *tanHalfY = sCullTanY;
    return 1;
}

extern "C" int port_vr_hand_matrix(int hand, float* mtx, float* grip) {
    if (hand < 0 || hand >= 2 || !mtx || !grip || sGalaxyQuestVr.load() || !sVrHands.load() || !sDioramaShown.load() || !sRig.valid ||
        sRigParams.scale <= 0.0f) {
        return 0;
    }
    HandPose pose;
    {
        std::lock_guard<std::mutex> lock(sHandPoseLock);
        pose = sHandPose[hand];
    }
    if (!pose.valid) return 0;

    // The Galaxy glove mesh extends along model +Z, so place that axis along
    // the controller's aim and calibrate the remaining axes below.
    xm::Vec3 forwardStage = xm::rotate(pose.orientation, {0, 0, -1});
    xm::Vec3 upStage = xm::rotate(pose.orientation, {0, 1, 0});
    xm::Vec3 rightStage = xm::rotate(pose.orientation, {1, 0, 0});
    xm::Vec3 backwardStage = forwardStage * -1.0f;
    xm::Vec3 positionWorld = vr::stageToWorld(sRig, sRigParams, pose.position + backwardStage * 0.05f);
    xm::Vec3 forwardWorld = vr::stageDirToWorld(sRig, forwardStage);
    xm::Vec3 upWorld = vr::stageDirToWorld(sRig, upStage);
    xm::Vec3 rightWorld = vr::stageDirToWorld(sRig, rightStage);
    // Roll about the pointing axis as seen by the player looking along
    // the fingers: counterclockwise on the left, clockwise on the right.
    xm::Vec3 modelX = upWorld * -1.0f;
    xm::Vec3 modelY = rightWorld * -1.0f;
    xm::Vec3 modelZ = forwardWorld;
    // The mesh measures 38.93 units from cuff to fingertips. 0.0053 m per
    // unit makes it 20.6 cm overall and about 18.1 cm wrist-to-tip, matching
    // an adult hand. It remains physically constant at every diorama zoom.
    float scale = 0.0053f / sRigParams.scale;
    const xm::Vec3 columns[3] = {modelX * scale, modelY * scale, modelZ * scale};
    for (int r = 0; r < 3; r++) {
        mtx[r * 4 + 0] = (&columns[0].x)[r];
        mtx[r * 4 + 1] = (&columns[1].x)[r];
        mtx[r * 4 + 2] = (&columns[2].x)[r];
        mtx[r * 4 + 3] = (&positionWorld.x)[r];
    }
    *grip = pose.grip;
    return 1;
}

extern "C" int port_vr_audio_listener(float* viewMtx, float* minVolume) {
    std::lock_guard<std::mutex> lock(sCullLock);
    if (!sCullValid || !sSpatialAudio.load()) return 0;
    memcpy(viewMtx, sAudioListenerMtx, sizeof(sAudioListenerMtx));
    *minVolume = sSpatialAudioMinVolume.load();
    return 1;
}

// The OpenXR thread uses this colour to update the headset's native
// passthrough LUT. Keep it separate from passthrough_sky: that option draws
// the original sky behind the diorama, while this one leaves the real room
// visible and only borrows the current world's palette.
extern "C" int port_vr_passthrough_tint(float* rgb, float* strength) {
    if (sGalaxyQuestVr.load() || !sPassthroughTint.load() || !sDioramaShown.load()) return 0;
    rgb[0] = sPassthroughTintR.load();
    rgb[1] = sPassthroughTintG.load();
    rgb[2] = sPassthroughTintB.load();
    *strength = sPassthroughTintStrength.load();
    return 1;
}

extern "C" void port_vr_main_view(const float* viewMtx) {
    std::lock_guard<std::mutex> lock(sCullLock);
    memcpy(sMainView, viewMtx, sizeof(sMainView));
    sMainViewValid = true;
}

extern "C" int port_vr_billboard_rot(const float* viewMtx, const float* mtx, float* rot) {
    float h[12];
    {
        std::lock_guard<std::mutex> lock(sCullLock);
        if (!sCullValid || !sMainViewValid) return 0;
        // Only what the main camera draws stands in the diorama: the HUD's
        // particles (an identity view), its 3D models and the mirror's
        // camera keep facing their own camera.
        for (int i = 0; i < 12; i++) {
            if (fabsf(viewMtx[i] - sMainView[i]) > ((i & 3) == 3 ? 0.5f : 1e-4f)) return 0;
        }
        memcpy(h, sCullMtx, sizeof(h));
    }
    // The eye and the headset's right axis in the game camera's view space
    // (the rows of its rotation, without any scale, and its translation).
    xm::Vec3 rows[3];
    for (int r = 0; r < 3; r++) rows[r] = xm::normalize({viewMtx[r * 4], viewMtx[r * 4 + 1], viewMtx[r * 4 + 2]});
    xm::Vec3 eyeW{h[3], h[7], h[11]}, rightW{-h[0], -h[4], -h[8]};
    xm::Vec3 eye{xm::dot(rows[0], eyeW) + viewMtx[3], xm::dot(rows[1], eyeW) + viewMtx[7], xm::dot(rows[2], eyeW) + viewMtx[11]};
    xm::Vec3 headRight{xm::dot(rows[0], rightW), xm::dot(rows[1], rightW), xm::dot(rows[2], rightW)};
    // Facing the eye from where the billboard stands (so turning the head
    // alone moves nothing), upright as it was to the game camera (its view
    // space's up), so the head's tilt does not roll it either.
    xm::Vec3 back = xm::Vec3{eye.x - mtx[3], eye.y - mtx[7], eye.z - mtx[11]};
    if (xm::length(back) < 1e-3f) return 0;
    back = xm::normalize(back);
    xm::Vec3 right = xm::cross(xm::Vec3{0.0f, 1.0f, 0.0f}, back);
    if (xm::length(right) < 1e-3f) right = headRight - back * xm::dot(headRight, back);  // seen from straight above or below
    if (xm::length(right) < 1e-3f) return 0;
    right = xm::normalize(right);
    xm::Vec3 up = xm::cross(back, right);
    const xm::Vec3 cols[3] = {right, up, back};
    for (int c = 0; c < 3; c++) {
        rot[0 * 3 + c] = cols[c].x;
        rot[1 * 3 + c] = cols[c].y;
        rot[2 * 3 + c] = cols[c].z;
    }
    return 1;
}

extern "C" int port_vr_move_axes(float* right, float* up, float* forward) {
    std::lock_guard<std::mutex> lock(sCullLock);
    if (!sCullValid) return 0;
    const xm::Vec3* v[3] = {&sMoveRight, &sMoveUp, &sMoveForward};
    float* out[3] = {right, up, forward};
    for (int i = 0; i < 3; i++) {
        out[i][0] = v[i]->x;
        out[i][1] = v[i]->y;
        out[i][2] = v[i]->z;
    }
    return 1;
}


namespace {

// Every numeric setting of petari_vr.ini (vr::Setting): the file's loader
// and the settings panel both go through this table.  The defaults are the
// values the variables start with (taken before the file is read).
#define FLAG(v) [] { return v ? 1.0f : 0.0f; }, [](float x) { v = x != 0.0f; }
#define NUMBER(v) [] { return v; }, [](float x) { v = x; }
vr::Setting sSettings[] = {
    {"galaxyquest_vr", 0.0f, 1.0f, 0.0f, [] { return sGalaxyQuestVr.load() ? 1.0f : 0.0f; },
     [](float x) { setGalaxyQuestVr(x != 0.0f); }},
    {"diorama_scale", 0.05f, 20.0f, 0.0f, [] { return dioramaSettingsRig().scale * 500.0f; },
     [](float x) { dioramaSettingsRig().scale = x / 500.0f; }},
    {"diorama_height", -3.0f, 3.0f, 0.0f, [] { return sDioramaHomeHeight; },
     [](float x) {
         sDioramaHomeHeight = x;
         dioramaSettingsRig().anchor.y = -x;
     }},
    {"diorama_distance", 0.2f, 20.0f, 0.0f, [] { return sDioramaHomeDistance; },
     [](float x) {
         sDioramaHomeDistance = x;
         dioramaSettingsRig().anchor.z = -x;
     }},
    {"keep_diorama_view", 0.0f, 1.0f, 0.0f, FLAG(sKeepDioramaViewOnNewLevel)},
    {"follow_smoothing", 0.0f, 10.0f, 0.0f, NUMBER(dioramaSettingsRig().posHalfLife)},
    {"keep_gravity_heading", 0.0f, 1.0f, 0.0f, FLAG(sGalaxyQuestHoldGravityView)},
    {"automatic_camera_fade", 0.0f, 1.0f, 0.0f, FLAG(sAutomaticCameraFade)},
    {"mission_intro_fade", 0.0f, 1.0f, 0.0f, FLAG(sMissionIntroFade)},
    {"vertical_camera_orbit", 0.0f, 1.0f, 0.0f, FLAG(sVerticalOrbit)},
    {"live_dialogue", 0.0f, 1.0f, 0.0f, FLAG(sLiveDialogue)},
    {"turn_smoothing", 0.0f, 10.0f, 0.0f, NUMBER(dioramaSettingsRig().rotHalfLife)},
    {"vignette", 0.0f, 1.0f, 0.0f, NUMBER(sVignetteStrength)},
    {"cutaway", 0.0f, 1.0f, 0.0f, FLAG(sCutawayOn)},
    {"turn_with_camera", 0.0f, 1.0f, 0.0f, FLAG(dioramaSettingsRig().turnWithCamera)},
    {"static_diorama", 0.0f, 1.0f, 0.0f, FLAG(dioramaSettingsRig().staticWorld)},
    {"diorama_tilt", -45.0f, 90.0f, 0.0f, NUMBER(sDioramaTilt)},
    {"skip_hold", 0.0f, 10.0f, 0.0f, [] { return sSkipHold; },
     [](float x) {
         sSkipHold = x;
         port_skip_set_hold_seconds(x);
     }},
    {"immersive_cutscenes", 0.0f, 1.0f, 0.0f,
     [] { return sImmersiveCutscenes.load() ? 1.0f : 0.0f; }, [](float x) { sImmersiveCutscenes.store(x != 0.0f); }},
    {"invert_camera", 0.0f, 1.0f, 0.0f, [] { return sInvertCamera ? 1.0f : 0.0f; },
     [](float x) {
         sInvertCamera = x != 0.0f;
         port_input_set_camera_inverted(vr::invertCamera());
     }},
    {"left_handed_motion", 0.0f, 1.0f, 0.0f, FLAG(sLeftHandedMotion)},
    {"spin_shake_strength", 0.2f, 1.6f, 0.0f, NUMBER(sSpinShakeStrength)},
    {"smooth_turn", 0.0f, 1.0f, 0.0f, FLAG(sSmoothTurn)},
    {"smooth_turn_speed", 15.0f, 360.0f, 0.0f, NUMBER(sSmoothTurnSpeed)},
    {"snap_turn_angle", 10.0f, 90.0f, 0.0f, NUMBER(sSnapTurnAngle)},
    {"resolution", 0.5f, 2.0f, 0.0f, NUMBER(sResolution)},
    {"min_resolution", 0.5f, 1.25f, 0.0f, NUMBER(sMinScale)},
    {"view_margin", 0.0f, 0.3f, 0.0f, NUMBER(sViewMargin)},
    {"refresh_rate", 60.0f, 144.0f, 0.0f, NUMBER(sRefreshRate)},
    {"high_clocks", 0.0f, 1.0f, 0.0f, FLAG(sHighClocks)},
    {"space_warp", 0.0f, 1.0f, 0.0f, FLAG(sSpaceWarp)},
    {"super_resolution", 0.0f, 1.0f, 0.0f, FLAG(sSuperRes)},
    {"sharpening", 0.0f, 1.0f, 0.0f, FLAG(sSharpen)},
    {"sharpening_strength", 0.0f, 1.0f, 0.0f, NUMBER(sSharpness)},
    {"giant_screen", 0.0f, 1.0f, 0.0f, FLAG(sGiantScreen)},
    {"screen_distance", 1.0f, 20.0f, 0.0f, NUMBER(sScreenDistance)},
    {"screen_tilt", -45.0f, 90.0f, 0.0f, NUMBER(sScreenTilt)},
    {"passthrough", 0.0f, 1.0f, 0.0f, FLAG(sPassthrough)},
    {"passthrough_screen", 0.0f, 1.0f, 1.0f, FLAG(sPassthroughScreen)},
    {"spatial_audio", 0.0f, 1.0f, 1.0f, [] { return sSpatialAudio.load() ? 1.0f : 0.0f; }, [](float x) { sSpatialAudio.store(x != 0.0f); }},
    {"spatial_audio_min_volume", 0.0f, 0.75f, 0.15f, [] { return sSpatialAudioMinVolume.load(); },
     [](float x) { sSpatialAudioMinVolume.store(x); }},
    {"vr_hands", 0.0f, 1.0f, 1.0f, [] { return sVrHands.load() ? 1.0f : 0.0f; }, [](float x) { sVrHands.store(x != 0.0f); }},
    {"hand_hud", 0.0f, 1.0f, 1.0f, [] { return sHandHud.load() ? 1.0f : 0.0f; }, [](float x) { sHandHud.store(x != 0.0f); }},
    {"star_bit_vacuum", 0.0f, 1.0f, 0.0f, FLAG(sStarBitVacuum)},
    {"passthrough_sky", 0.0f, 1.0f, 0.0f, [] { return sPassthroughSky.load() ? 1.0f : 0.0f; },
     [](float x) { sPassthroughSky.store(x != 0.0f); }},
    {"passthrough_sky_strength", 0.0f, 0.6f, 0.20f, [] { return sPassthroughSkyStrength.load(); },
     [](float x) { sPassthroughSkyStrength.store(x); }},
    {"passthrough_tint", 0.0f, 1.0f, 0.0f, [] { return sPassthroughTint.load() ? 1.0f : 0.0f; },
     [](float x) { sPassthroughTint.store(x != 0.0f); }},
    {"passthrough_tint_strength", 0.0f, 1.0f, 0.78f, [] { return sPassthroughTintStrength.load(); },
     [](float x) { sPassthroughTintStrength.store(x); }},
    {"particle_quality", 0.0f, 2.0f, 0.0f, [] { return (float)sParticleQuality.load(); },
     [](float x) {
         int quality = (int)lroundf(x);
         sParticleQuality.store(quality);
         sParticleEmissionScale.store(quality == 2 ? 0.5f : 1.0f);
         sParticleBusySamples = sParticleHeadroomSamples = 0;
         port_log("vr: effect quality %s", quality == 0 ? "original" : quality == 1 ? "adaptive" : "reduced");
     }},
    {"stereo_screen", 0.0f, 1.0f, 0.0f, FLAG(sStereoScreen)},
    {"stereo_depth", 0.25f, 3.0f, 0.0f, NUMBER(sStereoDepth)},
    {"stereo_far", 0.5f, 1.0f, 0.0f, NUMBER(sStereoFar)},
    {"stereo_resolution", 0.5f, 1.0f, 0.0f, NUMBER(sStereoSize)},
};
#undef FLAG
#undef NUMBER

void takeDefaults() {
    static bool sTaken = false;
    if (sTaken) return;
    sTaken = true;
    for (vr::Setting& setting : sSettings) {
        setting.def = setting.get();
    }
}

}  // namespace

namespace vr {

bool updateStarBitVacuum(int hand, float grip, bool pointerMenu) {
    const auto& renderer = gpu::renderer();
    constexpr uint32_t nonGameplay = PORT_GX_CAMERA_SCRIPTED | PORT_GX_CAMERA_POINTER_UI | PORT_GX_CAMERA_TEXT_UI;
    const bool gameplay = sStarBitVacuum && sVrMode && renderer.hasFrame() && sRig.valid &&
                          (renderer.camera().flags & PORT_GX_CAMERA_PLAYER) && !(renderer.camera().flags & nonGameplay) &&
                          !pointerMenu && !settingsMenuOpen() && !settingsShown() && !setupActive() && !sSaveWindowVisible.load();
    const bool previouslyGripped = sVacuumGrip;
    sVacuumGrip = grip > (previouslyGripped ? 0.55f : 0.75f);
    HandPose palm;
    {
        std::lock_guard<std::mutex> lock(sHandPoseLock);
        palm = sHandPose[hand];
    }
    if (!gameplay || !palm.valid || !sVacuumGrip) {
        sVacuumHeld = false;
    } else if (!previouslyGripped && sVacuumHipValid && xm::length(palm.position - sVacuumHip) < 0.14f) {
        sVacuumHeld = true;
    }
    if (!sVacuumHeld) {
        sVacuumCollectionMode.store(gameplay ? 1 : 0);
        std::lock_guard<std::mutex> lock(sRayLock);
        sVacuumIntakeValid = false;
    }
    return sVacuumHeld;
}

const Setting* findSetting(const char* key) {
    takeDefaults();
    for (const Setting& setting : sSettings) {
        if (!strcmp(setting.key, key)) return &setting;
    }
    return nullptr;
}

void loadSettings(const char* path) {
    takeDefaults();
    sSettingsPath = path;
    FILE* f = fopen(path, "r");
    if (!f) {
        return;
    }
    char line[1280];
    while (fgets(line, sizeof(line), f)) {
        char key[64];
        float value;
        char text[1024];
        if (sscanf(line, " game_path = %1023[^\r\n]", text) == 1) {
            sGamePath = text;
            while (!sGamePath.empty() && sGamePath.back() == ' ') sGamePath.pop_back();
            port_log("%s: game_path = %s", path, sGamePath.c_str());
            continue;
        }
        if (sscanf(line, " language = %31[A-Za-z]", text) == 1) {
            port_language_set(text);
            port_log("%s: language = %s", path, text);
            continue;
        }
        if (line[0] == '#' || sscanf(line, " %63[a-z_] = %f", key, &value) != 2) {
            continue;
        }
        const Setting* setting = findSetting(key);
        if (!setting) {
            port_log("%s: unknown setting %s", path, key);
            continue;
        }
        float taken = fminf(setting->max, fmaxf(setting->min, value));
        setting->set(taken);
        if (taken != value) {
            port_log("%s: %s = %g (%g is outside %g to %g)", path, key, taken, value, setting->min, setting->max);
        } else {
            port_log("%s: %s = %g", path, key, value);
        }
    }
    fclose(f);
}

const std::string& gamePath() { return sGamePath; }
void setAimLength(float metres) {
    sAimLength = metres;
    sAimOnPanel = true;
}
void drawOverlayQuad(GLuint texture, const xm::Mat4& mvp, float alpha) { drawQuad(texture, mvp, false, alpha); }
// Fixed once the swapchains are made from it (the resolution setting may
// change in play; the dynamic resolution's range follows it at once).
float swapchainScale() {
    if (sSwapchainScale <= 0.0f) sSwapchainScale = fminf(sResolution, 1.25f);
    return sSwapchainScale;
}
float refreshRate() { return sRefreshRate; }
void setRefreshRates(const float* rates, int count) {
    sRefreshRateCount = count < 8 ? count : 8;
    for (int i = 0; i < sRefreshRateCount; i++) sRefreshRates[i] = rates[i];
}
int refreshRates(float* rates, int max) {
    int n = sRefreshRateCount < max ? sRefreshRateCount : max;
    for (int i = 0; i < n; i++) rates[i] = sRefreshRates[i];
    return n;
}
bool invertCamera() { return sGalaxyQuestVr.load() || sInvertCamera; }
bool leftHandedMotion() { return !sGalaxyQuestVr.load() && sLeftHandedMotion; }
void recenterDiorama() {
    port_log("tabletop: RECENTER requested");
    sRecenterDiorama.store(kRecenterManual);
}
void recenterDioramaAfterSpaceChange() {
    if (sVrMode && !sGalaxyQuestVr.load()) {
        if (sRigParams.staticWorld) {
            recenterDiorama();
        } else {
            port_log("tabletop: RECENTER requested, preserving zoom");
            sRecenterDiorama.store(kRecenterKeepZoom);
        }
    }
}
void alignMarioDiorama() { sAlignMarioDiorama.store(true); }
float spinShakeSpeed() { return 2.5f * sSpinShakeStrength; }
float viewTilt() { return sGalaxyQuestVr.load() ? 0.0f : (sGiantScreen ? sScreenTilt : sDioramaTilt); }
bool passthroughWanted() { return !sGalaxyQuestVr.load() && sPassthrough; }
float passthroughShown() { return sPassAmount; }
bool passthroughAvailable() { return sPassAvailable; }
void setPassthroughAvailable(bool available) { sPassAvailable = available; }
bool tabletopActive() { return sVrMode && passthroughWanted() && sPassAvailable; }
bool passthroughOffDioramaGripActive() { return sVrMode && !sGalaxyQuestVr.load() && !sPassthrough; }
void setHandPose(int hand, bool valid, xm::Vec3 position, xm::Quat orientation, float grip) {
    if (hand < 0 || hand >= 2) return;
    std::lock_guard<std::mutex> lock(sHandPoseLock);
    sHandPose[hand].valid = valid;
    sHandPose[hand].position = position;
    sHandPose[hand].orientation = orientation;
    sHandPose[hand].grip = grip;
}
void updateTabletopGesture(uint32_t mask, const xm::Vec3 hands[2]) {
    if (!tabletopActive() && !passthroughOffDioramaGripActive()) mask = 0;
    if (mask != sTabletopGesture.mask) {
        if (sTabletopGesture.mask && !mask) {
            float pivotErrorCm = -1.0f;
            if (sTabletopGesture.playerValid) {
                std::lock_guard<std::mutex> lock(sTabletopPlayerLock);
                if (sTabletopPlayerValid) pivotErrorCm = xm::length(sTabletopPlayerStage - sTabletopGesture.expectedPlayerStage) * 100.0f;
            }
            port_log("tabletop: placed at %.2f %.2f %.2f, size %.2fx, 3D turn %.1f deg, pivot error %.3f cm", sRigParams.anchor.x,
                     sRigParams.anchor.y, sRigParams.anchor.z, sRigParams.scale * 500.0f, sTabletopGesture.turnDegrees, pivotErrorCm);
        }
        sTabletopGesture.mask = mask;
        sTabletopGesture.anchor = sRigParams.anchor;
        sTabletopGesture.scale = sRigParams.scale;
        sTabletopGesture.turnDegrees = 0.0f;
        {
            std::lock_guard<std::mutex> lock(sTabletopPlayerLock);
            sTabletopGesture.playerValid = sRigParams.staticWorld && sTabletopPlayerValid;
            if (sTabletopGesture.playerValid) {
                sTabletopGesture.playerStage = sTabletopPlayerStage;
                sTabletopGesture.expectedPlayerStage = sTabletopPlayerStage;
            }
            sTabletopGesture.pivotValid = sTabletopGesture.playerValid && mask == 3;
            if (sTabletopGesture.pivotValid) {
                sTabletopGesture.pivotWorld = sTabletopPlayerWorld;
                sTabletopGesture.pivotStage = sTabletopPlayerStage;
            }
        }
        for (int h = 0; h < 2; h++) {
            sTabletopGesture.startHands[h] = hands[h];
            sTabletopGesture.lastHands[h] = hands[h];
        }
        xm::Vec3 line = hands[1] - hands[0];
        if (mask == 3 && xm::length(line) > 0.04f) sTabletopGesture.rotationLine = xm::normalize(line);
        return;
    }
    if (mask == 0) return;

    // Rig anchors are already expressed in room metres. Keep hand movement
    // close to 1:1; the larger multipliers used by model-space tabletop
    // ports made this rig jump several metres from an ordinary grip motion.
    constexpr float kDrag = 1.0f;
    constexpr float kDepthDrag = 1.35f;
    auto moved = [&](xm::Vec3 start, xm::Vec3 now) {
        return xm::Vec3{(now.x - start.x) * kDrag, (now.y - start.y) * kDrag, (now.z - start.z) * kDepthDrag};
    };
    if (mask == 1 || mask == 2) {
        int h = mask == 1 ? 0 : 1;
        xm::Vec3 drag = moved(sTabletopGesture.startHands[h], hands[h]);
        sRigParams.anchor = sTabletopGesture.anchor + drag;
        if (sTabletopGesture.playerValid) {
            std::lock_guard<std::mutex> lock(sTabletopPlayerLock);
            sTabletopPlayerStage = sTabletopGesture.playerStage + drag;
            sTabletopGesture.expectedPlayerStage = sTabletopPlayerStage;
        }
    } else if (mask == 3) {
        xm::Vec3 startCenter = (sTabletopGesture.startHands[0] + sTabletopGesture.startHands[1]) * 0.5f;
        xm::Vec3 nowCenter = (hands[0] + hands[1]) * 0.5f;
        xm::Vec3 effectiveCenter = startCenter + moved(startCenter, nowCenter);
        xm::Vec3 before = sTabletopGesture.lastHands[1] - sTabletopGesture.lastHands[0];
        xm::Vec3 after = hands[1] - hands[0];
        float lb = xm::length(before), la = xm::length(after);
        if (sRigParams.staticWorld) {
            // Static mode treats the miniature as a physical object. Work
            // incrementally so every resize and 3-D turn can stay centred on
            // Mario even after he has walked away from the latched rig pivot.
            xm::Vec3 lastCenter = (sTabletopGesture.lastHands[0] + sTabletopGesture.lastHands[1]) * 0.5f;
            xm::Vec3 drag = moved(lastCenter, nowCenter);
            float oldScale = sRigParams.scale;
            float worldSize = oldScale * 500.0f;
            if (lb > 0.02f) worldSize *= la / lb;
            worldSize = fminf(3.0f, fmaxf(0.1f, worldSize));
            float newScale = worldSize / 500.0f;
            xm::Vec3 playerStage{};
            bool playerValid = false;
            {
                std::lock_guard<std::mutex> lock(sTabletopPlayerLock);
                playerValid = sTabletopPlayerValid;
                playerStage = sTabletopPlayerStage;
            }
            xm::Vec3 scalePivot = sTabletopGesture.pivotValid ? sTabletopGesture.pivotStage : playerStage;
            if ((sTabletopGesture.pivotValid || playerValid) && oldScale > 1e-8f) {
                float ratio = newScale / oldScale;
                sRigParams.anchor = scalePivot + (sRigParams.anchor - scalePivot) * ratio + drag;
                if (playerValid) {
                    std::lock_guard<std::mutex> lock(sTabletopPlayerLock);
                    sTabletopPlayerStage = scalePivot + (playerStage - scalePivot) * ratio + drag;
                    sTabletopGesture.expectedPlayerStage = sTabletopPlayerStage;
                }
                if (sTabletopGesture.pivotValid) sTabletopGesture.pivotStage = scalePivot + drag;
            } else {
                sRigParams.anchor = sRigParams.anchor + drag;
            }
            sRigParams.scale = newScale;
            if (lb > 0.04f && la > 0.04f) {
                // Follow only the hand-to-hand line. Wrist tracking supplied
                // a second axis in Test 9, but it became singular and could
                // flip the world. Small changes accumulate past the dead zone;
                // large changes are caught up at at most 3 degrees a refresh.
                xm::Vec3 targetLine = after * (1.0f / la);
                xm::Quat q = rotationBetween(sTabletopGesture.rotationLine, targetLine);
                float angle = 2.0f * acosf(fminf(1.0f, fabsf(q.w)));
                constexpr float kTurnDeadZone = 0.006f;   // 0.34 deg
                constexpr float kTurnMaxStep = 0.05236f;  // 3 deg per refresh
                if (angle > kTurnDeadZone) {
                    float step = fminf(angle, kTurnMaxStep);
                    if (angle > kTurnMaxStep) {
                        xm::Vec3 axis = xm::normalize({q.x, q.y, q.z});
                        float half = step * 0.5f;
                        q = {axis.x * sinf(half), axis.y * sinf(half), axis.z * sinf(half), cosf(half)};
                    }
                    sTabletopGesture.rotationLine = xm::normalize(xm::rotate(q, sTabletopGesture.rotationLine));
                    sTabletopGesture.turnDegrees += step * 57.2957795f;
                    std::lock_guard<std::mutex> lock(sGestureRotationLock);
                    sGestureRotation = multiply(q, sGestureRotation);
                    sGesturePivotValid = sTabletopGesture.pivotValid;
                    sGesturePivotWorld = sTabletopGesture.pivotWorld;
                }
            }
        } else {
            float startDistance = xm::length(sTabletopGesture.startHands[1] - sTabletopGesture.startHands[0]);
            float nowDistance = xm::length(hands[1] - hands[0]);
            if (startDistance > 0.02f) {
                float worldSize = sTabletopGesture.scale * 500.0f * (nowDistance / startDistance);
                worldSize = fminf(3.0f, fmaxf(0.1f, worldSize));
                sRigParams.scale = worldSize / 500.0f;
            }
            // The established moving-diorama gesture remains yaw-only and
            // otherwise byte-for-byte equivalent to its previous behaviour.
            sRigParams.anchor = sTabletopGesture.anchor + (effectiveCenter - startCenter);
            before.y = 0.0f;
            after.y = 0.0f;
            lb = xm::length(before), la = xm::length(after);
            if (lb > 0.04f && la > 0.04f) {
                before = before * (1.0f / lb);
                after = after * (1.0f / la);
                sGestureTurnBy -= atan2f(xm::cross(before, after).y, xm::dot(before, after));
            }
        }
    }
    // The static rig's anchor is the old centre of the level, not Mario.
    // Clamping it broke the Mario-centred scale compensation whenever that
    // invisible point reached -0.25 m. Bound Mario's visible point instead.
    if (sRigParams.staticWorld) {
        std::lock_guard<std::mutex> lock(sTabletopPlayerLock);
        if (sTabletopPlayerValid) {
            xm::Vec3 was = sTabletopPlayerStage;
            xm::Vec3 bounded{fminf(4.0f, fmaxf(-4.0f, sTabletopPlayerStage.x)),
                             fminf(2.0f, fmaxf(-3.0f, sTabletopPlayerStage.y)),
                             fminf(-0.25f, fmaxf(-12.0f, sTabletopPlayerStage.z))};
            sRigParams.anchor = sRigParams.anchor + (bounded - sTabletopPlayerStage);
            sTabletopPlayerStage = bounded;
            if (sTabletopGesture.playerValid) sTabletopGesture.expectedPlayerStage = sTabletopGesture.expectedPlayerStage + (bounded - was);
            if (sTabletopGesture.pivotValid) sTabletopGesture.pivotStage = sTabletopGesture.pivotStage + (bounded - was);
        } else {
            sRigParams.anchor.x = fminf(4.0f, fmaxf(-4.0f, sRigParams.anchor.x));
            sRigParams.anchor.y = fminf(2.0f, fmaxf(-3.0f, sRigParams.anchor.y));
            sRigParams.anchor.z = fminf(-0.25f, fmaxf(-12.0f, sRigParams.anchor.z));
        }
    } else {
        // Preserve the moving diorama's established bounds and behaviour.
        sRigParams.anchor.x = fminf(4.0f, fmaxf(-4.0f, sRigParams.anchor.x));
        sRigParams.anchor.y = fminf(2.0f, fmaxf(-3.0f, sRigParams.anchor.y));
        sRigParams.anchor.z = fminf(-0.25f, fmaxf(-12.0f, sRigParams.anchor.z));
    }
    for (int h = 0; h < 2; h++) sTabletopGesture.lastHands[h] = hands[h];
}
bool highClocks() { return sHighClocks; }
bool spaceWarp() { return sSpaceWarp; }
// Only the diorama fills the eyes' images: a screen is a layer of its own,
// which the headset places afresh on every refresh.
float viewMargin() { return sShownVrMode ? sViewMargin : 0.0f; }
bool superResolution() { return sSuperRes; }
static float snapTurnStep() {
    return (sGalaxyQuestVr.load() ? 45.0f : sSnapTurnAngle) * 0.017453293f;
}
bool snapTurn(int dir) {
    if (!sVrMode || !sRig.valid || sRigParams.turnWithCamera || dir == 0) return false;
    sRig.pendingTurn += (dir > 0 ? 1.0f : -1.0f) * snapTurnStep();
    port_log("vr: snap turn %s", dir > 0 ? "right" : "left");
    return true;
}
bool smoothTurning() { return sSmoothTurn && sVrMode && sRig.valid && !sRigParams.turnWithCamera; }
bool smoothTurnOn() { return sSmoothTurn; }
float smoothTurnSpeed() { return sSmoothTurnSpeed * 0.017453293f; }
void setSmoothTurn(float push) { sSmoothTurnPush.store(push > 1.0f ? 1.0f : push < -1.0f ? -1.0f : push); }
bool verticalOrbitActive() {
    const auto& renderer = gpu::renderer();
    constexpr uint32_t blocked = PORT_GX_CAMERA_SCRIPTED | PORT_GX_CAMERA_POINTER_UI | PORT_GX_CAMERA_TEXT_UI;
    return sVerticalOrbit && sVrMode && sRig.valid && !sRigParams.staticWorld && renderer.hasFrame() &&
           (renderer.camera().flags & PORT_GX_CAMERA_PLAYER) && !(renderer.camera().flags & blocked) &&
           !settingsMenuOpen() && !settingsShown() && !setupActive() && !sSaveWindowVisible.load();
}
void setVerticalOrbit(float push) { sVerticalOrbitPush = push; }
void snapVerticalOrbit(int dir) {
    if ((dir > 0 && sRig.pitch < kMaxOrbitPitch) || (dir < 0 && sRig.pitch > -kMaxOrbitPitch)) {
        sRig.pendingPitchTurn += (dir > 0 ? 1.0f : -1.0f) * snapTurnStep();
    }
}

// ---------------------------------------------------------------------------
// Dynamic resolution.  The game renders each eye into a target of the
// current scale (reallocated when the scale changes, which is rare), and the
// composite scales it to the swapchain, which has a fixed size (the
// resolution setting, at most 1.25: about the display's own resolution in
// the middle of the view).  A target exactly the size rendered matters on
// this tiled GPU: every render pass loads and stores its whole target.
// The scale goes down as soon as the frame loop misses refreshes in the
// diorama (the ground truth: the runtime holds the loop back when a
// refresh's GPU work, the compositor's included, overruns the refresh), or
// when an eye's GPU time, measured with timer queries, comes close to the
// refresh.  It goes back up a step at a time once the eyes have had
// headroom for a while, but not for 20 s to a scale that missed refreshes.
// The timer misses part of a frame's work (the last resolve), so its limits
// are fractions of the refresh.
// ---------------------------------------------------------------------------
namespace {

const float kScaleStep = 0.05f;
float sScale = 1.0f;  // current scale, relative to the recommended eye size
// The same for the screen's 3D picture, relative to its full size
// (2048x1152; each picture of a stereo pair is stereo_resolution times that).
float sScreenScale = 1.0f;
// Which of the two the frame on show is drawn at, and so which one the
// GPU's load moves: the diorama's eyes, the screen's 3D picture, or neither
// (menus, movies).
enum { kNoScale, kEyeScale, kScreenScale };
int sScaled = kNoScale;
float& activeScale() { return sScaled == kScreenScale ? sScreenScale : sScale; }
// Their limits.  The eyes: min_resolution to resolution.  The screen's
// picture: 1 is all there is to show, and its lowest is three quarters of
// min_resolution (0.525 at the default 0.7: 1075 pixels across, where the
// display has about 1500 for the giant screen 4.5 m away).
float scaleMin() { return sScaled == kScreenScale ? fminf(1.0f, fmaxf(0.5f, 0.75f * sMinScale)) : sMinScale; }
float scaleMax() { return sScaled == kScreenScale ? 1.0f : sResolution; }

const GLenum kTimeElapsed = 0x88BF;  // GL_TIME_ELAPSED_EXT
const GLenum kGpuDisjoint = 0x8FBB;  // GL_GPU_DISJOINT_EXT
struct EyeTimer {
    GLuint query = 0;
    bool pending = false;
    bool diorama = false;  // timed an eye of the diorama (the scale applies there)
    float scale = 0.0f;
};
EyeTimer sTimers[8];
int sTimerNext = 0;
int sTimerActive = -1;
bool sTimersOk = false;

// Results at the current scale since it was last changed (or last judged
// too slow): how many, and how many went over the limit.
int sTimedEyes = 0, sSlowEyes = 0;
float sWorstMs = 0.0f, sSecondMs = 0.0f;  // the two slowest
double sChangedAt = 0.0, sLastBusyAt = 0.0, sNow = 0.0;
// Frames that missed refreshes in the diorama (noteMissedRefreshes), counted
// while they come less than a second apart: one hitch (a shader compile) may
// miss two refreshes at once, an overloaded GPU keeps missing them.
int sMissed = 0;
double sLastMissAt = -1e9;
float sCeiling = 9.0f;  // lowest scale that recently missed refreshes, minus a step
double sCeilingUntil = 0.0;
// For the log.
float sLogWorstMs = 0.0f, sLogSumMs = 0.0f;
int sLogCount = 0, sLogChanges = 0, sLogMissed = 0;
float sLogMinScale = 9.0f, sLogMaxScale = 0.0f;
float sLogScreenMin = 9.0f, sLogScreenMax = 0.0f;
double sLogAt = 0.0;
float sBudgetMs = 0.0f;

void initTimers() {
    const char* ext = (const char*)glGetString(GL_EXTENSIONS);
    sTimersOk = ext && strstr(ext, "GL_EXT_disjoint_timer_query");
    if (sTimersOk) {
        for (EyeTimer& t : sTimers) glGenQueries(1, &t.query);
    }
    port_log("vr: dynamic resolution %.2f-%.2f%s", sMinScale, sResolution, sTimersOk ? "" : " unavailable (no GPU timer queries): fixed 1.0");
}

// Moves to scale `s` (within the limits).  The results so far are judged
// either way, so the minimum scale does not keep deciding to go lower.
void setScale(float s) {
    s = fminf(scaleMax(), fmaxf(scaleMin(), s));
    sTimedEyes = 0;
    sSlowEyes = 0;
    sWorstMs = sSecondMs = 0.0f;
    sMissed = 0;
    sChangedAt = sNow;
    float& scale = activeScale();
    if (fabsf(s - scale) < 0.001f) return;
    scale = s;
    sLogChanges++;
}

// Limits, as fractions of an eye's budget: going over `kSlow` (on two eyes
// since the last judgement: a single hitch such as a texture upload does not
// count) lowers the scale towards `kTarget`; staying under `kBusy` for 1.5 s
// raises it a step.  The timer queries miss part of an eye's work, hence
// the low fractions; the runtime's counters (kSlowM...) measure all of it.
const float kSlow = 0.8f, kTarget = 0.68f, kBusy = 0.58f;
const float kSlowM = 0.92f, kTargetM = 0.82f, kBusyM = 0.72f;

// The runtime's counters (vr::notePerformance): when the last new sample
// came, the last app GPU time (a repeat is no new sample) and an eye's
// budget with the compositor's share of each refresh taken off.
double sMetricsAt = -1.0;
float sLastAppGpuMs = -1.0f, sMetricBudgetMs = 0.0f;
float sLogAppGpuSum = 0.0f, sLogAppGpuMax = 0.0f, sLogCompGpuSum = 0.0f, sLogUtilSum = 0.0f, sLogUtilMax = 0.0f;
int sLogAppGpuCount = 0, sLogCompGpuCount = 0, sLogUtilCount = 0;

// The runtime refreshes its counters about once a second.
bool metricsActive() { return sMetricsAt >= 0.0 && sNow - sMetricsAt < 2.5; }

void takeEyeTime(float ms, const EyeTimer& t) {
    if (!t.diorama || fabsf(t.scale - sScale) > 0.001f) return;  // other presentation, or rendered before the last change
    if (metricsActive()) {
        // Judged by the runtime's counters instead; the timer only logs.
        sLogWorstMs = fmaxf(sLogWorstMs, ms);
        sLogSumMs += ms;
        sLogCount++;
        return;
    }
    sTimedEyes++;
    if (ms > sWorstMs) {
        sSecondMs = sWorstMs;
        sWorstMs = ms;
    } else if (ms > sSecondMs) {
        sSecondMs = ms;
    }
    if (ms > kSlow * sBudgetMs) sSlowEyes++;
    if (ms >= kBusy * sBudgetMs) sLastBusyAt = sNow;
    sLogWorstMs = fmaxf(sLogWorstMs, ms);
    sLogSumMs += ms;
    sLogCount++;
}

void pollTimers() {
    GLint disjoint = 0;
    glGetIntegerv(kGpuDisjoint, &disjoint);  // reading it also clears it
    for (EyeTimer& t : sTimers) {
        if (!t.pending) continue;
        GLuint available = 0;
        glGetQueryObjectuiv(t.query, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) continue;
        GLuint ns = 0;
        glGetQueryObjectuiv(t.query, GL_QUERY_RESULT, &ns);
        t.pending = false;
        if (!disjoint) takeEyeTime(ns / 1e6f, t);
    }
}

void beginEyeTimer(bool diorama) {
    if (!sTimersOk) return;
    EyeTimer& t = sTimers[sTimerNext];
    if (t.pending) {
        t.pending = false;  // never read: 8 eyes old, the GPU is far behind or the result was lost
    }
    glBeginQuery(kTimeElapsed, t.query);
    t.diorama = diorama;
    t.scale = sScale;
    sTimerActive = sTimerNext;
    sTimerNext = (sTimerNext + 1) % 8;
}

void endEyeTimer() {
    if (sTimerActive < 0) return;
    glEndQuery(kTimeElapsed);
    sTimers[sTimerActive].pending = true;
    sTimerActive = -1;
}

// Debug: PETARI_FIXED_SCALE="<t>:<scale>;..." holds the render scale from t
// seconds after boot (PETARI_T0_MS) on, to time the eyes at each scale; 0
// when not set or not yet due.
float fixedScale() {
    static const char* spec = gpu::debugEnv("PETARI_FIXED_SCALE");
    static const char* t0 = gpu::debugEnv("PETARI_T0_MS");
    if (!spec) return 0.0f;
    double now = (port_host_time_ns() / 1000000 - (t0 ? atoll(t0) : 0)) / 1000.0;
    float scale = 0.0f;
    for (const char* p = spec; p && *p; p = strchr(p, ';') ? strchr(p, ';') + 1 : nullptr) {
        float t, v;
        if (sscanf(p, "%f:%f", &t, &v) == 2 && now >= t) scale = fminf(2.0f, fmaxf(0.5f, v));
    }
    return scale;
}

// Once per game frame, before it is rendered; `scaled` is what the frame is
// drawn at (kEyeScale, kScreenScale or kNoScale).
void updateScale(const vr::FrameInfo& frame, int scaled) {
    sNow = frame.time;
    sBudgetMs = frame.eyeBudgetMs;
    if (scaled != sScaled) {
        // Another presentation: it has its own scale, judged afresh.
        sScaled = scaled;
        if (sParticleQuality.load() == 1 && scaled != kEyeScale) {
            sParticleEmissionScale.store(1.0f);
            sParticleBusySamples = sParticleHeadroomSamples = 0;
        }
        sTimedEyes = sSlowEyes = sMissed = 0;
        sWorstMs = sSecondMs = 0.0f;
        sChangedAt = sNow;
        sCeiling = 9.0f;
    }
    float& scale = activeScale();
    scale = fminf(scale, scaleMax());
    float fixed = fminf(fixedScale(), scaleMax());
    if (sScaled == kNoScale) {
        if (sTimersOk) pollTimers();
    } else if (fixed > 0.0f) {
        if (fabsf(fixed - scale) > 0.001f) {
            scale = fixed;
            sChangedAt = sNow;
            sLogChanges++;
            port_log("vr: %s held at %.2f (PETARI_FIXED_SCALE)", sScaled == kScreenScale ? "screen picture scale" : "render scale", scale);
        }
        if (sTimersOk) pollTimers();
    } else if (!metricsActive() && (sScaled == kScreenScale || !sTimersOk || sBudgetMs <= 0.0f)) {
        // Nothing to go by (the screen's picture is judged by the runtime's
        // counters only: the timers time an eye, and one eye draws it all).
        scale = fminf(fmaxf(1.0f, scaleMin()), scaleMax());
    } else {
        if (sTimersOk) pollTimers();
        float target = metricsActive() ? kTargetM * sMetricBudgetMs : kTarget * sBudgetMs;
        if (scale < scaleMin() - 0.001f) {
            setScale(scaleMin());  // the minimum was raised
        } else if (sMissed >= 2) {
            // The loop fell behind at this scale: down two steps, and leave
            // this scale alone for a while.
            sCeiling = scale - kScaleStep;
            sCeilingUntil = sNow + 20.0;
            setScale(scale - 2.0f * kScaleStep);
        } else if (sSlowEyes >= 2) {
            // Down at once, by about the pixel share the eyes are over (the
            // second slowest: the slowest may be a one-off).
            float s = floorf(scale * sqrtf(target / sSecondMs) / kScaleStep + 0.001f) * kScaleStep;
            setScale(fminf(s, scale - kScaleStep));
        } else if (sTimedEyes >= 24 && sNow - fmax(sChangedAt, fmax(sLastBusyAt, sLastMissAt)) > 1.5 &&
                   (scale + kScaleStep <= sCeiling + 0.001f || sNow > sCeilingUntil)) {
            setScale(scale + kScaleStep);  // headroom for a while: up a step
        }
    }
    sLogMinScale = fminf(sLogMinScale, sScale);
    sLogMaxScale = fmaxf(sLogMaxScale, sScale);
    if (sScaled == kScreenScale) {
        sLogScreenMin = fminf(sLogScreenMin, sScreenScale);
        sLogScreenMax = fmaxf(sLogScreenMax, sScreenScale);
    }
    if (sNow - sLogAt >= 10.0) {
        if (sLogAt > 0.0 && sLogCount > 0) {
            port_log("vr: render scale %.2f-%.2f (now %.2f, %d changes); eye GPU %.1f ms avg %.1f max of %.1f; %d refreshes missed", sLogMinScale,
                     sLogMaxScale, sScale, sLogChanges, sLogSumMs / sLogCount, sLogWorstMs, sBudgetMs, sLogMissed);
        }
        if (sLogAt > 0.0 && sLogScreenMax > 0.0f) {
            port_log("vr: screen picture scale %.2f-%.2f (now %.2f, %d changes; lowest %.2f); %d refreshes missed", sLogScreenMin, sLogScreenMax,
                     sScreenScale, sLogChanges, fminf(1.0f, fmaxf(0.5f, 0.75f * sMinScale)), sLogMissed);
        }
        sLogScreenMin = 9.0f;
        sLogScreenMax = 0.0f;
        if (sLogAt > 0.0 && (sLogAppGpuCount > 0 || sLogUtilCount > 0)) {
            port_log("vr: runtime counters: app GPU %.1f ms a frame avg %.1f max (%d samples; %.1f ms an eye allowed), compositor GPU %.1f ms a refresh, "
                     "GPU %.0f%% busy avg %.0f%% max",
                     sLogAppGpuCount ? sLogAppGpuSum / sLogAppGpuCount : -1.0f, sLogAppGpuMax, sLogAppGpuCount, sMetricBudgetMs,
                     sLogCompGpuCount ? sLogCompGpuSum / sLogCompGpuCount : -1.0f, sLogUtilCount ? sLogUtilSum / sLogUtilCount : -1.0f, sLogUtilMax);
        }
        sLogAppGpuSum = sLogAppGpuMax = sLogCompGpuSum = sLogUtilSum = sLogUtilMax = 0.0f;
        sLogAppGpuCount = sLogCompGpuCount = sLogUtilCount = 0;
        sLogAt = sNow;
        sLogWorstMs = sLogSumMs = 0.0f;
        sLogCount = sLogChanges = sLogMissed = 0;
        sLogMinScale = 9.0f;
        sLogMaxScale = 0.0f;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// SpaceWarp (Meta's Application SpaceWarp).  At 120 Hz the game's 60 frames
// a second go to the compositor with motion vectors and depth, and it
// synthesizes the refresh in between from them, instead of showing each
// frame twice: that doubled the image of everything moving across the view,
// in the diorama the whole world while it follows Mario.  A motion vector
// is how far the point seen at a pixel moved in normalized device
// coordinates since the last frame, the head's motion included.  They are
// worked out from the scene's depth, kept at the scene depth marker at the
// motion vector size: each point is taken to stay where it is in the world
// while the rig and the head move, except where the player's draws tagged
// the stencil buffer, which moves with Mario's centre.  The HUD panel and
// the virtual screen stay where they are in the room.  Objects moving on
// their own (enemies, platforms) still move at 60 frames a second.
// ---------------------------------------------------------------------------
namespace {

struct MotionFrame {
    bool valid = false;
    double time = 0.0;     // display time, seconds
    bool vr = false;       // the diorama (otherwise the virtual screen)
    bool snapped = false;  // the rig jumped
    xm::Mat4 eyeView[2];   // eye-from-stage
    xm::Mat4 stageFromWorld = xm::Mat4::identity();  // the rig
    bool player = false;
    xm::Vec3 playerStage{0, 0, 0};  // Mario's centre in the room
};
MotionFrame sMotionPrev, sMotionCur;
bool sMotionOn = false;  // this frame's motion vectors are rendered
int sMotionW = 0, sMotionH = 0;
gpu::EfbTarget sSnap[2];  // the scene's depth and player tags, per eye
bool sSnapTaken[2] = {false, false};
bool sPlayerJumped = false;  // Mario moved too far since the last frame for motion vectors
// Depth written for the far background (the sky, the virtual screen's
// surroundings): just short of the far plane, so the compositor takes the
// motion vectors given there rather than making up its own for empty pixels.
const float kFarDepth = 0.9999f;
// For the log.
int sLogMotionFrames = 0, sLogMotionCuts = 0, sLogNoSnapshot = 0, sLogJumps = 0;
double sLogMotionAt = 0.0;

// Stage points of the world seen this frame -> where they were in the last
// frame's stage (the rig's motion), and the same for points on Mario.
void motionDeltas(xm::Mat4* world, xm::Mat4* player) {
    *world = xm::Mat4::identity();
    *player = xm::Mat4::identity();
    sPlayerJumped = false;
    const MotionFrame& p = sMotionPrev;
    const MotionFrame& c = sMotionCur;
    if (!p.valid || !p.vr || !c.vr) return;
    *world = p.stageFromWorld * xm::inverse(c.stageFromWorld);
    *player = *world;
    if (p.player && c.player) {
        xm::Mat4 turn = *world;
        turn.at(0, 3) = turn.at(1, 3) = turn.at(2, 3) = 0.0f;
        // How far Mario moved in the world, in the room's metres: a warp
        // or a respawn is no motion to extrapolate.
        float moved = xm::length(p.playerStage - xm::transformPoint(*world, c.playerStage));
        if (moved < 0.3f) {
            *player = xm::translation(p.playerStage) * turn * xm::translation(c.playerStage * -1.0f);
        } else {
            sPlayerJumped = true;
        }
    }
}

void motionPass(const xm::Mat4& curToPrev, float depthOverride, float tag) {
    glUniformMatrix4fv(sMotionMatrix, 1, GL_FALSE, curToPrev.m);
    glUniform1f(sMotionDepthOverride, depthOverride);
    glUniform1f(sMotionTag, tag);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

// A panel's motion vectors (see kMotionQuadFs).
void motionQuad(GLuint texture, const xm::Mat4& mvp, float alphaMin, const xm::Mat4& curToPrev, float tag) {
    glUseProgram(sMotionQuadProgram);
    glUniformMatrix4fv(sMotionQuadMvp, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(sMotionQuadMatrix, 1, GL_FALSE, curToPrev.m);
    glUniform1f(sMotionQuadAlphaMin, alphaMin);
    glUniform2f(sMotionQuadInvSize, 1.0f / sMotionW, 1.0f / sMotionH);
    glUniform1f(sMotionQuadTag, tag);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindSampler(0, 0);
    glUniform1i(sMotionQuadTex, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

}  // namespace

void notePerformance(float appGpuMs, float compositorGpuMs, float gpuUtilization, int eyesPerFrame, int refreshesPerFrame, float refreshMs) {
    // Values no frame can have are not samples (the headset's first app GPU
    // time read 1497960 ms).
    float frameMs = refreshMs * (refreshesPerFrame > 0 ? refreshesPerFrame : 1);
    if (appGpuMs > 4.0f * frameMs) appGpuMs = -1.0f;
    if (compositorGpuMs > 2.0f * refreshMs) compositorGpuMs = -1.0f;
    if (gpuUtilization > 100.0f) gpuUtilization = -1.0f;
    if (compositorGpuMs >= 0.0f) {
        sLogCompGpuSum += compositorGpuMs;
        sLogCompGpuCount++;
    }
    if (gpuUtilization >= 0.0f) {
        sLogUtilSum += gpuUtilization;
        sLogUtilMax = fmaxf(sLogUtilMax, gpuUtilization);
        sLogUtilCount++;
        if (gpuUtilization > 95.0f && sScaled != kNoScale) sLastBusyAt = sNow;  // a full GPU (whoever fills it): no step up
    }
    if (appGpuMs <= 0.0f || appGpuMs == sLastAppGpuMs || eyesPerFrame <= 0 || refreshesPerFrame <= 0) return;  // no new sample
    sLastAppGpuMs = appGpuMs;
    sLogAppGpuSum += appGpuMs;
    sLogAppGpuMax = fmaxf(sLogAppGpuMax, appGpuMs);
    sLogAppGpuCount++;
    float compositor = compositorGpuMs > 0.0f ? compositorGpuMs : 0.0f;
    sMetricBudgetMs = (refreshMs - compositor) * refreshesPerFrame / eyesPerFrame;
    sMetricsAt = sNow;
    // Particle quality follows the runtime's complete GPU measurement, not
    // only the eye timer (which misses some tiled-GPU resolves).  Requiring
    // consecutive samples and using wider recovery thresholds prevents the
    // amount of effects from oscillating near the boundary.
    if (sParticleQuality.load() == 1 && sDioramaShown.load() && sScaled == kEyeScale && sMetricBudgetMs > 0.0f) {
        float ratio = (appGpuMs / eyesPerFrame) / sMetricBudgetMs;
        bool busy = ratio >= 0.90f || gpuUtilization >= 93.0f;
        bool headroom = ratio <= 0.72f && (gpuUtilization < 0.0f || gpuUtilization <= 82.0f);
        sParticleBusySamples = busy ? sParticleBusySamples + 1 : 0;
        sParticleHeadroomSamples = headroom ? sParticleHeadroomSamples + 1 : 0;
        float scale = sParticleEmissionScale.load();
        float changed = scale;
        if (sParticleBusySamples >= 2 && scale > 0.5f) {
            changed = fmaxf(0.5f, scale - 0.25f);
        } else if (sParticleHeadroomSamples >= 4 && scale < 1.0f) {
            changed = fminf(1.0f, scale + 0.25f);
        }
        if (changed != scale) {
            sParticleEmissionScale.store(changed);
            sParticleBusySamples = sParticleHeadroomSamples = 0;
            port_log("vr: adaptive effects %.0f%% (app GPU %.0f%% of budget, utilization %.0f%%)", changed * 100.0f, ratio * 100.0f,
                     gpuUtilization);
        }
    }
    // Frames drawn at a scale that follows the load only (the diorama, the
    // screen's 3D pictures), at the current scale, and not just after a
    // change (the counter trails a frame or two).
    if (sScaled == kNoScale || sNow - sChangedAt < 0.3) return;
    float ms = appGpuMs / eyesPerFrame;
    sTimedEyes++;
    if (ms > sWorstMs) {
        sSecondMs = sWorstMs;
        sWorstMs = ms;
    } else if (ms > sSecondMs) {
        sSecondMs = ms;
    }
    if (ms > kSlowM * sMetricBudgetMs) sSlowEyes++;
    if (ms >= kBusyM * sMetricBudgetMs) sLastBusyAt = sNow;
}

float renderScale() { return sScale; }
float screenPictureScale() { return sScreenScale; }

void noteMissedRefreshes(int count) {
    // Not while the screen shows menus or a loading screen, nor right after
    // a scale change (reallocating the targets).
    if (count <= 0 || sScaled == kNoScale || sNow - sChangedAt < 0.3) return;
    if (sNow - sLastMissAt > 1.0) sMissed = 0;
    sMissed++;
    sLogMissed += count;
    sLastMissAt = sNow;
}

void init() {
    sCutawayTest = gpu::debugEnv("PETARI_CUTTEST") != nullptr;
    sBlit[kBlitPlainProgram] = linkBlit(kBlitPlain);
    sBlit[kBlitCas1Program] = linkBlit(kBlitCas1);
    sBlit[kBlitCasScaledProgram] = linkBlit(kBlitCasScaled);
    sTintSampleProgram = link(kBlitVs, kTintSampleFs);
    sTintSampleScene = glGetUniformLocation(sTintSampleProgram, "uScene");
    sTintSampleDepth = glGetUniformLocation(sTintSampleProgram, "uDepth");
    sTintSampleSky = glGetUniformLocation(sTintSampleProgram, "uSky");
    sQuadProgram = link(kQuadVs, kQuadFs);
    sQuadTex = glGetUniformLocation(sQuadProgram, "uTex");
    sQuadMvp = glGetUniformLocation(sQuadProgram, "uMvp");
    sQuadUvRect = glGetUniformLocation(sQuadProgram, "uUvRect");
    sQuadOpaque = glGetUniformLocation(sQuadProgram, "uOpaque");
    sQuadBrightness = glGetUniformLocation(sQuadProgram, "uBrightness");
    sQuadAlpha = glGetUniformLocation(sQuadProgram, "uAlpha");
    sLayerProgram = link(kQuadVs, kLayerFs);
    sLayerTex = glGetUniformLocation(sLayerProgram, "uTex");
    sLayerMvp = glGetUniformLocation(sLayerProgram, "uMvp");
    sLayerUvScale = glGetUniformLocation(sLayerProgram, "uUvScale");
    sLaserProgram = link(kLaserVs, kLaserFs);
    sLaserMvp = glGetUniformLocation(sLaserProgram, "uMvp");
    sLaserCorners = glGetUniformLocation(sLaserProgram, "uCorners");
    sLaserColor = glGetUniformLocation(sLaserProgram, "uColor");
    sLaserShape = glGetUniformLocation(sLaserProgram, "uShape");
    sLaserRing = glGetUniformLocation(sLaserProgram, "uRing");
    sMotionProgram = link(kBlitVs, kMotionFs);
    sMotionDepth = glGetUniformLocation(sMotionProgram, "uDepth");
    sMotionMatrix = glGetUniformLocation(sMotionProgram, "uCurToPrev");
    sMotionDepthOverride = glGetUniformLocation(sMotionProgram, "uDepthOverride");
    sMotionMaxDepth = glGetUniformLocation(sMotionProgram, "uMaxDepth");
    sMotionTag = glGetUniformLocation(sMotionProgram, "uTag");
    sMotionQuadProgram = link(kQuadVs, kMotionQuadFs);
    sMotionQuadTex = glGetUniformLocation(sMotionQuadProgram, "uTex");
    sMotionQuadMvp = glGetUniformLocation(sMotionQuadProgram, "uMvp");
    sMotionQuadAlphaMin = glGetUniformLocation(sMotionQuadProgram, "uAlphaMin");
    sMotionQuadMatrix = glGetUniformLocation(sMotionQuadProgram, "uCurToPrev");
    sMotionQuadInvSize = glGetUniformLocation(sMotionQuadProgram, "uInvSize");
    sMotionQuadTag = glGetUniformLocation(sMotionQuadProgram, "uTag");
    glGenFramebuffers(1, &sMotionFbo);
    glGenVertexArrays(1, &sVao);
    gpu::renderer().init();
    // The game draws a 16:9 picture (its camera's aspect: the console is set
    // to widescreen) squeezed into its 640x456 frame, and the TV stretched it
    // back out.  These targets are 16:9, so the panels showing them keep the
    // picture's proportions (at 640:456 everything was 27% too narrow).
    ensureTarget(sHud, 1600, 900);
    ensureTarget(sFlat, 2048, 1152);
    initTimers();
    takeDefaults();
    port_input_set_camera_inverted(invertCamera());
    settingsInit(sSettingsPath.c_str());
}

// Render-thread time spent on the game frame being presented, summed over
// beginFrame and both eyes (which may be rendered on separate display
// refreshes), for port_perf_render.
static int64_t sRenderNs = 0, sUploadNs = 0;

void beginFrame(const FrameInfo& frame) {
    int64_t frameStartNs = port_host_time_ns();
    static double lastTime = 0;
    double now = frame.time;
    float dt = lastTime > 0 ? (float)(now - lastTime) : 0.0f;
    lastTime = now;
    if (dt > 0.1f) dt = 0.1f;

    gpu::Renderer& r = gpu::renderer();
    // Frames are prepared on the renderer's worker thread; this picks up the
    // newest finished one.
    bool newGameFrame = r.update();
    if (newGameFrame) {
        sLastFrame = r.frameNumber();
    }
    if (newGameFrame && r.hasFrame()) {
        uint32_t cameraFlags = r.camera().flags;
        if (cameraFlags & PORT_GX_CAMERA_SCRIPTED) {
            sHandHudNarrativeHold = kHandHudNarrativeTail;
        } else if (cameraFlags & (PORT_GX_CAMERA_POINTER_UI | PORT_GX_CAMERA_TEXT_UI)) {
            sHandHudNarrativeHold = 0.0f;
        }
    }
    const bool galaxyQuestVr = sGalaxyQuestVr.load();
    int recenterRequest = sRecenterDiorama.exchange(0);
    if (galaxyQuestVr) {
        if (recenterRequest == kRecenterNewLevel) {
            sGalaxyQuestFrameAfterLevelChange = sLastFrame + 1;
        }
        recenterRequest = 0;
    }
    if (recenterRequest == kRecenterNewLevel || recenterRequest == kRecenterSameLevelWarp) {
        // GameScene::start can run while the renderer still presents the
        // previous level. Wait for the next scene's recorded frame before
        // applying its selected framing behavior.
        sRecenterAfterFrame = sLastFrame + 1;
        sRecenterIsNewLevel = recenterRequest == kRecenterNewLevel;
        sRecenterKeepZoom = false;
    } else if (recenterRequest == kRecenterManual || recenterRequest == kRecenterKeepZoom) {
        sRecenterAfterFrame = sLastFrame ? sLastFrame : 1;
        sRecenterIsNewLevel = false;
        sRecenterKeepZoom = recenterRequest == kRecenterKeepZoom;
    }
    bool recenterNow = sRecenterAfterFrame && sLastFrame >= sRecenterAfterFrame;
    sUploadNs = port_host_time_ns() - frameStartNs;
    bool wantVr = r.hasFrame() && r.camera().valid && (r.camera().flags & PORT_GX_CAMERA_DIORAMA) && (galaxyQuestVr || !sGiantScreen);
    // Presentation changes happen at the darkest point of a fade.
    if (wantVr != sShownVrMode && !sFadingOut && sFade <= 0.0f) {
        sFadingOut = true;
    }
    if (sFadingOut) {
        sFade += dt / kFadeHalf;
        if (sFade >= 1.0f) {
            sFade = 1.0f;
            sFadingOut = false;
            sShownVrMode = wantVr;
            sRig.valid = false;  // start the diorama framed on the player
        }
    } else if (sFade > 0.0f) {
        sFade -= dt / kFadeHalf;
        if (sFade < 0.0f) sFade = 0.0f;
    }
    updateSkipIndicator(dt);
    sVrMode = sShownVrMode && r.hasFrame() && r.camera().valid;
    sDioramaShown.store(sVrMode ? 1 : 0);
    bool pauseMenuOpen = settingsMenuOpen();
    if (pauseMenuOpen && !sPauseMenuWasOpen && sVrMode) {
        capturePausePose(frame);
    }
    // Keep the captured pose through the panel's closing fade, then put the
    // ordinary gameplay HUD back at its established stage-space position.
    if (!pauseMenuOpen && !settingsShown()) sPausePoseActive = false;
    if (sStarBitVacuum && sVrMode) {
        xm::Vec3 look = xm::rotate(frame.eyes[0].orientation, {0, 0, -1});
        look.y = 0.0f;
        if (xm::length(look) > 0.15f) {
            const float follow = sVacuumHipValid ? fminf(1.0f, dt * 4.0f) : 1.0f;
            xm::Vec3 direction = xm::normalize(sVacuumFacing * (1.0f - follow) + xm::normalize(look) * follow);
            if (xm::length(direction) > 0.5f) sVacuumFacing = direction;
        }
        const xm::Vec3 head = (frame.eyes[0].position + frame.eyes[1].position) * 0.5f;
        const xm::Vec3 side = xm::cross(sVacuumFacing, {0, 1, 0});
        sVacuumHip = head + xm::Vec3{0, -0.61f, 0} + side * (leftHandedMotion() ? -0.27f : 0.27f) - sVacuumFacing * 0.10f;
        sVacuumHipValid = true;
        updateVacuumChamber(dt, frame);
        float glow = sVacuumCollectionMode.load() == 2 ? 1.0f : 0.0f;
        sVacuumGlow += (glow - sVacuumGlow) * fminf(1.0f, dt * 16.0f);
        sVacuumSpin = fmodf(sVacuumSpin + dt * 32.0f * sVacuumGlow, 6.2831853f);
    } else {
        sVacuumHipValid = false;
    }
    sPauseMenuWasOpen = pauseMenuOpen;
    if (r.hasFrame() && !(r.camera().flags & PORT_GX_CAMERA_SCRIPTED) && sHandHudNarrativeHold > 0.0f) {
        sHandHudNarrativeHold = fmaxf(0.0f, sHandHudNarrativeHold - dt);
    }
    // The main switch controls the room around the diorama. A separate
    // screen-only exception can reveal it around virtual-screen scenes even
    // with that switch off; this does not change immersive diorama scenes.
    const bool screenRoom = sPassthroughScreen && (!sVrMode || (galaxyQuestVr && pauseMenuOpen));
    float room = (passthroughWanted() || screenRoom) && sPassAvailable ? 1.0f : 0.0f;
    sPassAmount = room > sPassAmount ? fminf(room, sPassAmount + dt / 0.3f) : fmaxf(room, sPassAmount - dt / 0.3f);
    if (sVrMode) {
        xm::Quat handRotation{0, 0, 0, 1};
        bool handPivotValid = false;
        xm::Vec3 handPivotWorld{0, 0, 0};
        {
            std::lock_guard<std::mutex> lock(sGestureRotationLock);
            handRotation = sGestureRotation;
            handPivotValid = sGesturePivotValid;
            handPivotWorld = sGesturePivotWorld;
            sGestureRotation = {0, 0, 0, 1};
            sGesturePivotValid = false;
        }
        bool alignMarioRequested = sAlignMarioDiorama.exchange(false);
        bool alignMario = sRigParams.staticWorld && alignMarioRequested;
        const gpu::CameraInfo& camera = r.camera();
        bool hasMario = (camera.flags & PORT_GX_CAMERA_PLAYER) != 0;
        const uint32_t nonGameplay = PORT_GX_CAMERA_SCRIPTED | PORT_GX_CAMERA_POINTER_UI | PORT_GX_CAMERA_TEXT_UI;
        if (galaxyQuestVr && sGalaxyQuestFrameAfterLevelChange && sLastFrame >= sGalaxyQuestFrameAfterLevelChange &&
            hasMario && (camera.flags & PORT_GX_CAMERA_CENTRE_PLAYER) && !(camera.flags & nonGameplay) && !pauseMenuOpen) {
            // The original returned from the virtual screen with a fresh rig
            // facing the gameplay camera. Do the same after an immersive intro.
            sRig = {};
            sGalaxyQuestFrameAfterLevelChange = 0;
        }
        bool applyRecenter = recenterNow && hasMario;
        bool keepLevelView = applyRecenter && sRecenterIsNewLevel && sKeepDioramaViewOnNewLevel && sHasDioramaPose;
        gpu::CameraInfo recenterCamera;
        const gpu::CameraInfo* rigCamera = &camera;
        if (applyRecenter) {
            if (keepLevelView) {
                // Keep the live room-space pose, size and heading, but give
                // the new level a fresh Mario pivot. In moving mode, carry
                // the heading with Mario's new gravity so he stays upright.
                xm::Vec3 mario{camera.player[0], camera.player[1], camera.player[2]};
                if (!sRigParams.staticWorld) {
                    xm::Vec3 nextUp{camera.playerUp[0], camera.playerUp[1], camera.playerUp[2]};
                    if (xm::length(nextUp) > 0.5f) {
                        nextUp = xm::normalize(nextUp);
                        xm::Vec3 nextForward = xm::rotate(rotationBetween(sRig.up, nextUp), sRig.forward);
                        nextForward = nextForward - nextUp * xm::dot(nextForward, nextUp);
                        if (xm::length(nextForward) < 1e-3f) {
                            nextForward = {-camera.view[8], -camera.view[9], -camera.view[10]};
                            nextForward = nextForward - nextUp * xm::dot(nextForward, nextUp);
                        }
                        if (xm::length(nextForward) > 1e-3f) sRig.forward = xm::normalize(nextForward);
                        sRig.up = nextUp;
                        sRig.recentUp = nextUp;
                    }
                }
                sRig.pivot = mario;
                sRig.lastPlayer = mario;
                sRig.centred = true;
                sRig.lift = 0.0f;
                sRig.pendingTurn = sRig.turnBy = 0.0f;
                sRig.turnRate = 0.0f;
                sRig.snapped = false;
                if (sRigParams.staticWorld) sRig.recentUp = sRig.up;
                sRig.valid = true;
                port_log("tabletop: kept framing on new level, size %.2fx", sRigParams.scale * 500.0f);
            } else {
                // Place the miniature from the player's current room position,
                // not from the session origin. This remains correct after the
                // player has walked elsewhere since starting the app.
                xm::Vec3 head = (frame.eyes[0].position + frame.eyes[1].position) * 0.5f;
                xm::Vec3 forward = xm::rotate(frame.eyes[0].orientation, {0, 0, -1}) + xm::rotate(frame.eyes[1].orientation, {0, 0, -1});
                forward.y = 0.0f;
                if (xm::length(forward) < 0.05f) forward = {0, 0, -1};
                forward = xm::normalize(forward);
                sRigParams.anchor = head + forward * sDioramaHomeDistance - xm::Vec3{0, 1, 0} * sDioramaHomeHeight;
                if (!sRecenterKeepZoom) sRigParams.scale = 0.1f / 500.0f;
                sRig.pitch = 0.0f;
                sRig.valid = false;
            }
            sRecenterAfterFrame = 0;
            sRecenterIsNewLevel = false;
            sRecenterKeepZoom = false;

            // A pipe/zone transition can leave the game camera framing an
            // event target even while Mario is valid. For this rig update,
            // explicitly make the current Mario the pivot.
            recenterCamera = camera;
            recenterCamera.flags |= PORT_GX_CAMERA_CENTRE_PLAYER;
            rigCamera = &recenterCamera;
        }
        if (sRigParams.staticWorld || !sVerticalOrbit) sRig.pitch = 0.0f;
        bool hasHandRotation = fabsf(handRotation.w - 1.0f) > 1e-6f || fabsf(handRotation.x) > 1e-6f || fabsf(handRotation.y) > 1e-6f ||
                               fabsf(handRotation.z) > 1e-6f;
        if (sRigParams.staticWorld && sRig.valid && hasHandRotation && handPivotValid) {
            // Keep the same physical point under the hands for the whole
            // two-grip gesture. Mario may keep walking after the grip begins,
            // but that must not make the rotation pivot chase him and jump.
            xm::Vec3 pivotStage = worldToStage(sRig, sRigParams, handPivotWorld);
            rotateRigInStage(sRig, handRotation);
            xm::Vec3 movedPivot = worldToStage(sRig, sRigParams, handPivotWorld);
            sRigParams.anchor = sRigParams.anchor + (pivotStage - movedPivot);
        }
        if (sRigParams.staticWorld && sRig.valid && hasMario && alignMario) {
            xm::Vec3 mario{camera.player[0], camera.player[1], camera.player[2]};
            xm::Vec3 marioStage = worldToStage(sRig, sRigParams, mario);
            {
                xm::Vec3 nextUp{camera.playerUp[0], camera.playerUp[1], camera.playerUp[2]};
                if (xm::length(nextUp) > 0.5f) {
                    nextUp = xm::normalize(nextUp);
                    xm::Vec3 nextForward = xm::rotate(rotationBetween(sRig.up, nextUp), sRig.forward);
                    nextForward = nextForward - nextUp * xm::dot(nextForward, nextUp);
                    if (xm::length(nextForward) < 1e-3f) {
                        nextForward = {camera.view[8] * -1.0f, camera.view[9] * -1.0f, camera.view[10] * -1.0f};
                        nextForward = nextForward - nextUp * xm::dot(nextForward, nextUp);
                    }
                    sRig.up = nextUp;
                    sRig.forward = xm::normalize(nextForward);
                    sRig.recentUp = nextUp;
                    port_log("tabletop: aligned static world around Mario");
                }
            }
            // ALIGN MARIO is a one-shot operation and deliberately uses
            // Mario's current position, unlike the frozen gesture pivot.
            xm::Vec3 movedMario = worldToStage(sRig, sRigParams, mario);
            sRigParams.anchor = sRigParams.anchor + (marioStage - movedMario);
        }
        bool wasValid = sRig.valid;
        xm::Vec3 prevPivot = sRig.pivot;
        sRig.turnBy = sGestureTurnBy;
        sGestureTurnBy = 0.0f;
        const bool orbitActive = verticalOrbitActive();
        sRig.pitchBy = orbitActive && sSmoothTurn ? sVerticalOrbitPush * smoothTurnSpeed() * dt : 0.0f;
        if (!orbitActive || sSmoothTurn) sRig.pendingPitchTurn = 0.0f;
        if (smoothTurning()) {
            sRig.turnBy += sSmoothTurnPush.load() * sSmoothTurnSpeed * 0.017453293f * dt;
        }
        sRigParams.holdViewOnGravityChange = galaxyQuestVr && sGalaxyQuestHoldGravityView;
        sRigParams.holdGatewayShots = galaxyQuestVr;
        sRigParams.smoothPullStarPath = galaxyQuestVr && (camera.flags & PORT_GX_CAMERA_PULL_STAR_PATH) &&
                                       !(camera.flags & nonGameplay) && !pauseMenuOpen && !sPausePoseActive && !sSaveWindowVisible.load();
        const uint32_t previousGatewayShot = sRig.gatewayShot;
        const bool manualSnapTurn = sRig.pendingTurn != 0.0f || sRig.pendingPitchTurn != 0.0f;
        sStageFromView = updateRig(sRig, sRigParams, *rigCamera, dt);
        if (galaxyQuestVr && sRig.snapped && !manualSnapTurn) {
            port_log("vr: automatic camera cut, comfort fade %s, player flags 0x%x", sAutomaticCameraFade ? "on" : "off", camera.flags);
        }
        if (sRig.gatewayShot != previousGatewayShot) {
            const uint32_t shot = sRig.gatewayShot ? sRig.gatewayShot : previousGatewayShot;
            port_log("vr: Gateway %s camera %s", shot & PORT_GX_CAMERA_ROSALINA_REVEAL ? "Rosalina" : "rabbit pipe",
                     sRig.gatewayShot ? "held" : "released");
        }
        if (sRig.valid) sHasDioramaPose = true;
        if (applyRecenter) {
            xm::Vec3 mario{camera.player[0], camera.player[1], camera.player[2]};
            xm::Vec3 placed = worldToStage(sRig, sRigParams, mario);
            port_log("tabletop: recentered on Mario at %.2f %.2f %.2f, size %.2fx", placed.x, placed.y, placed.z, sRigParams.scale * 500.0f);
        }
        static const bool sRigLog = getenv("PETARI_RIGLOG") != nullptr;
        if (sRigLog && wasValid && (sRig.snapped || sRig.turnRate > 1.0f)) {
            const float* w = r.camera().watch;
            port_log("vr: rig %s: watch moved %.0f from the pivot, turn %.2f rad/s, up %.2f %.2f %.2f", sRig.snapped ? "snapped" : "turning",
                     xm::length(xm::Vec3{w[0], w[1], w[2]} - prevPivot), sRig.turnRate, sRig.up.x, sRig.up.y, sRig.up.z);
        }
        // Comfort vignette while the world turns (0.35 rad/s .. 1.5 rad/s),
        // easing in and out.
        float target = fminf(1.0f, fmaxf(0.0f, (sRig.turnRate - 0.35f) / 1.15f)) * 0.85f * sVignetteStrength;
        sVignette += (target - sVignette) * fminf(1.0f, dt * (target > sVignette ? 12.0f : 4.0f));
        // Grow the cutaway in over ~0.15 s while level geometry hides the
        // player, and out over ~0.3 s once it no longer does.
        bool hidden = sCutawayOn && (sCutawayTest || (r.camera().flags & PORT_GX_CAMERA_OCCLUDED));
        sCutAmount = hidden ? fminf(1.0f, sCutAmount + dt / 0.15f) : fmaxf(0.0f, sCutAmount - dt / 0.3f);
        // Keep SpaceWarp's cut marker even without an automatic comfort
        // blink. Presentation fades and the game's own wipes are separate.
        if (sRig.snapped && sFade <= 0.0f && (!galaxyQuestVr || sAutomaticCameraFade || manualSnapTurn)) {
            sFade = 1.0f;  // cut to black and fade back in
        }
        publishCullView(frame, camera);
    } else {
        std::lock_guard<std::mutex> lock(sCullLock);
        sCullValid = false;
    }
    // The render scale of what the frame is: the diorama's eyes, or a 3D
    // picture on the screen.
    bool screen3d = !sVrMode && r.hasFrame() && r.camera().valid;
    updateScale(frame, sVrMode ? kEyeScale : screen3d ? kScreenScale : kNoScale);
    // The screen's gameplay (any frame of it with a 3D camera) as a stereo
    // pair, on the giant screen and on the screen the diorama gives way to
    // (a launch star's flight, a cutscene); the screen's 3D pictures at the
    // screen's render scale.
    // The cannon shot uses the exact pixel beneath the controller's ray.
    // Keep its scene and crosshair on the same plane as the screen.
    sStereoFrame = sStereoScreen && screen3d && !(r.camera().flags & PORT_GX_CAMERA_CANNON_AIM);
    float picture = (sStereoFrame ? sStereoSize : 1.0f) * (screen3d ? sScreenScale : 1.0f);
    int pictureW = (int)lroundf(sFlat.width * picture), pictureH = (int)lroundf(sFlat.height * picture);
    sScaledFrame = screen3d && !sStereoFrame && pictureW < sFlat.width;
    if (sStereoFrame) {
        for (gpu::EfbTarget& t : sFlatPair) {
            ensureTarget(t, pictureW, pictureH);
        }
        updateStereo(frame, r.camera(), dt);
    } else if (sScaledFrame) {
        ensureTarget(sFlatPair[0], pictureW, pictureH);
    }
    // The eye targets at the current render scale (the swapchain images are
    // at swapchainScale()).
    for (int e = 0; e < 2; e++) {
        float f = sScale / swapchainScale();
        ensureTarget(sEye[e], (int)lroundf(frame.eyes[e].width * f), (int)lroundf(frame.eyes[e].height * f));
        if (sPassthroughSky.load()) ensureTarget(sSky[e], 192, 192);
    }
    // The native passthrough tint only needs the sky's broad palette, not a
    // visible image. A 32x32 sample refreshed twice a second is enough and
    // is much cheaper than the optional sky-background pass above.
    if (sPassthroughTint.load()) {
        ensureTarget(sSkyTint, 32, 32);
        ensureTarget(sTintProbe, 1, 1);
    }
    // SpaceWarp: this frame's view of the world, for its motion vectors.
    sMotionOn = frame.motion && sMotionW > 0;
    if (sMotionOn) {
        // After a gap (frames without motion vectors, a pause) the last
        // frame with them is no base for motion.
        if (sMotionPrev.valid && frame.time - sMotionPrev.time > 0.05) {
            sMotionPrev.valid = false;
        }
        MotionFrame m;
        m.valid = true;
        m.time = frame.time;
        m.vr = sVrMode;
        for (int e = 0; e < 2; e++) {
            m.eyeView[e] = frame.eyes[e].view;
        }
        if (sVrMode) {
            const gpu::CameraInfo& cam = r.camera();
            m.snapped = sRig.snapped;
            m.stageFromWorld = sStageFromView * xm::fromRows3x4(cam.view);
            if (cam.flags & PORT_GX_CAMERA_PLAYER) {
                m.player = true;
                m.playerStage = xm::transformPoint(m.stageFromWorld, {cam.player[0], cam.player[1], cam.player[2]});
            }
        }
        sMotionCur = m;
        for (int e = 0; e < 2; e++) {
            if (sSnap[e].width != sMotionW || sSnap[e].height != sMotionH) {
                if (sSnap[e].fbo) r.destroyTarget(sSnap[e]);
                sSnap[e] = r.createDepthTarget(sMotionW, sMotionH);
            }
            sSnapTaken[e] = false;
        }
    }
    sRenderNs = port_host_time_ns() - frameStartNs;
}

void samplePassthroughTint(const gpu::EfbTarget& scene) {
    glBindFramebuffer(GL_FRAMEBUFFER, sTintProbe.fbo);
    glViewport(0, 0, 1, 1);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(sTintSampleProgram);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scene.color);
    glUniform1i(sTintSampleScene, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, scene.depth);
    glUniform1i(sTintSampleDepth, 1);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, sSkyTint.color);
    glUniform1i(sTintSampleSky, 2);
    glBindVertexArray(sVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    unsigned char pixel[4];
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    float target[3] = {0.55f, 0.62f, 0.90f};  // a quiet space-blue fallback
    float c[3] = {pixel[0] / 255.0f, pixel[1] / 255.0f, pixel[2] / 255.0f};
    float hi = fmaxf(c[0], fmaxf(c[1], c[2]));
    float lo = fminf(c[0], fminf(c[1], c[2]));
    if (hi > 0.025f && hi - lo > 0.018f) {
        // Preserve the dominant hue but deliberately keep it saturated:
        // blue and lava worlds should feel unmistakably different.
        for (int k = 0; k < 3; k++) target[k] = 0.08f + 0.92f * c[k] / hi;
    }
    const float smooth = sPassthroughTintSampleFrame ? 0.40f : 1.0f;
    sPassthroughTintR.store(sPassthroughTintR.load() + (target[0] - sPassthroughTintR.load()) * smooth);
    sPassthroughTintG.store(sPassthroughTintG.load() + (target[1] - sPassthroughTintG.load()) * smooth);
    sPassthroughTintB.store(sPassthroughTintB.load() + (target[2] - sPassthroughTintB.load()) * smooth);
    sPassthroughTintSampleFrame = sLastFrame;
}

Extent renderEye(int eye, const FrameInfo& frame, GLuint fbo, int width, int height) {
    int64_t eyeStartNs = port_host_time_ns();
    sWipeDim = 0.0f;
    gpu::Renderer& r = gpu::renderer();
    beginEyeTimer(r.hasFrame() && sVrMode);
    const EyeInfo& ei = frame.eyes[eye];
    xm::Mat4 viewProj = ei.proj * ei.view;
    Extent used{width, height};
    bool vacuumDrawn = false;

    if (r.hasFrame() && sVrMode) {
        // With Super Resolution the diorama goes out at its render size (the
        // lower left part of the image) and the compositor does the one
        // scaling to the display; bilinear here first only blurred it.  Not
        // while the settings panel is up: it and the pause menu are drawn
        // into the same image, and their text lost a third of its pixels.
        if (sSuperRes && (sUiLayers || !settingsShown()) && sEye[eye].width <= width && sEye[eye].height <= height) {
            used = {sEye[eye].width, sEye[eye].height};
        }
        gpu::EyeView ev;
        ev.index = eye;
        ev.tabletop = sPassAmount > 0.001f;
        xm::Mat4 eyeFromView = ei.view * sStageFromView;
        toRowMajor(eyeFromView, ev.view);
        toRowMajor(ei.proj, ev.proj);
        setCutaway(ev, eyeFromView, r.camera(), sCutAmount, sCutawayTest ? 3.0f : 1.0f);
        // The eye in game view space (game units): lights on the game's
        // camera are lit from it.
        xm::Mat4 viewFromEye = xm::inverse(eyeFromView);
        ev.eyePos[0] = viewFromEye.at(0, 3);
        ev.eyePos[1] = viewFromEye.at(1, 3);
        ev.eyePos[2] = viewFromEye.at(2, 3);
        ev.depthSnapshot = sMotionOn ? &sSnap[eye] : nullptr;
        bool tintSky = ev.tabletop && !sGalaxyQuestVr.load() && sPassthroughSky.load() && sSky[eye].color;
        bool sampleTint = eye == 0 && ev.tabletop && sPassthroughTint.load() && sSkyTint.color &&
                          (!sPassthroughTintSampleFrame || sLastFrame >= sPassthroughTintSampleFrame + 30);
        if (sampleTint) {
            gpu::EyeView tintView = ev;
            tintView.tabletop = false;
            tintView.skyOnly = true;
            tintView.depthSnapshot = nullptr;
            tintView.focus[3] = 0.0f;
            r.render(sSkyTint, &tintView, nullptr, gpu::HudMode::Skip);
        }
        if (tintSky) {
            // Galaxy brackets its sky draws explicitly. Replay only those
            // into a tiny target: this preserves the exact current world's
            // colours without bringing the enclosing sky back as geometry.
            gpu::EyeView skyView = ev;
            skyView.tabletop = false;
            skyView.skyOnly = true;
            skyView.depthSnapshot = nullptr;
            skyView.focus[3] = 0.0f;
            r.render(sSky[eye], &skyView, nullptr, gpu::HudMode::Skip);
        }
        r.render(sEye[eye], &ev, &sHud, eye == 0 ? gpu::HudMode::Target : gpu::HudMode::Skip);
        if (sampleTint) samplePassthroughTint(sEye[eye]);
        if (eye == 0) {
            sHudFresh = true;
            sHudDraws = r.hudDrawCount();
        }
        sSnapTaken[eye] = sMotionOn && r.snapshotTaken();

        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        // The composite covers the whole image: no need to load its old
        // contents into the tiles.
        const GLenum color[1] = {GL_COLOR_ATTACHMENT0};
        glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, color);
        glViewport(0, 0, used.width, used.height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_BLEND);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        // FidelityFX CAS sharpens the diorama as it goes in (and scales it
        // when the sizes differ).
        bool sameSize = used.width == sEye[eye].width && used.height == sEye[eye].height;
        // CAS samples across transparent edges and makes dark halos.  Keep
        // the MR cutout clean; Meta Super Resolution can still sharpen the
        // compositor layer.
        bool tabletop = ev.tabletop;
        const BlitProgram& blit = sBlit[tabletop || !sSharpen ? kBlitPlainProgram : sameSize ? kBlitCas1Program : kBlitCasScaledProgram];
        glUseProgram(blit.program);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, sEye[eye].color);
        glBindSampler(0, 0);
        glUniform1i(blit.tex, 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, sEye[eye].depth);
        glBindSampler(1, 0);
        glUniform1i(blit.depth, 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, tintSky ? sSky[eye].color : sEye[eye].color);
        glBindSampler(2, 0);
        glUniform1i(blit.sky, 2);
        glUniform1f(blit.tabletop, tabletop ? 1.0f : 0.0f);
        glUniform1f(blit.skyTint, tintSky ? sPassthroughSkyStrength.load() : 0.0f);
        glUniform1f(blit.brightness, (1.0f - sFade) * (1.0f - sSkipDim));
        glUniform1f(blit.vignette, sVignette);
        if (sSharpen && !tabletop) {
            glUniform1f(blit.casPeak, -1.0f / (8.0f + (5.0f - 8.0f) * sSharpness));
            glUniform2f(blit.casScale, (float)sEye[eye].width / used.width, (float)sEye[eye].height / used.height);
        }
        // The game's screen wipe, across the whole view.
        int wipeKind;
        float wipeClosed;
        unsigned int wipeRgb;
        currentWipe(&wipeKind, &wipeClosed, &wipeRgb);
        sWipeDim = wipeClosed;
        float cx = 0.5f, cy = 0.5f;
        if (wipeKind == 1 && (r.camera().flags & PORT_GX_CAMERA_PLAYER)) {
            const float* v = r.camera().view;
            const float* p = r.camera().player;
            xm::Vec3 inView = {v[0] * p[0] + v[1] * p[1] + v[2] * p[2] + v[3], v[4] * p[0] + v[5] * p[1] + v[6] * p[2] + v[7],
                               v[8] * p[0] + v[9] * p[1] + v[10] * p[2] + v[11]};
            xm::Vec3 e = xm::transformPoint(eyeFromView, inView);
            const xm::Mat4& pr = ei.proj;
            float clipX = pr.m[0] * e.x + pr.m[4] * e.y + pr.m[8] * e.z + pr.m[12];
            float clipY = pr.m[1] * e.x + pr.m[5] * e.y + pr.m[9] * e.z + pr.m[13];
            float clipW = pr.m[3] * e.x + pr.m[7] * e.y + pr.m[11] * e.z + pr.m[15];
            if (clipW > 1e-4f) {
                cx = clipX / clipW * 0.5f + 0.5f;
                cy = clipY / clipW * 0.5f + 0.5f;
            }
        }
        auto lin = [](unsigned int c) { float f = c / 255.0f; return f * f; };  // near enough for black / white
        // The ring opens to 1.6 eye heights round its centre, which clears
        // the view only while the centre (Mario) is on it.  Turning the head
        // away from Mario puts him far off the view's side, and a ring left
        // open on the screen (as in the Comet Observatory) blacked out all
        // but a curved patch of the view.  Fully open, a wipe draws nothing;
        // part closed, the ring's full size reaches the view's farthest
        // corner from its centre.
        // Show the world behind the save dialog without changing the game's
        // wipe state or the timing of the save sequence.
        float wipeShader = sSaveWindowVisible.load() ? 0.0f : wipeClosed;
        if (wipeShader <= 0.0f) {
            wipeKind = 0;
        } else if (wipeKind != 0) {
            float aspect = (float)used.width / (float)used.height, reach = 1.6f;
            for (float x : {0.0f, 1.0f}) {
                for (float y : {0.0f, 1.0f}) {
                    reach = fmaxf(reach, hypotf((x - cx) * aspect, y - cy) + 0.02f);
                }
            }
            wipeShader = 1.0f - (1.0f - wipeClosed) * reach / 1.6f;  // the shader's radius: (1 - closed) * 1.6
        }
        glUniform4f(blit.wipe, wipeShader, wipeKind == 0 ? 0.0f : 1.0f, cx, cy);
        glUniform4f(blit.wipeColor, lin((wipeRgb >> 16) & 255), lin((wipeRgb >> 8) & 255), lin(wipeRgb & 255), (float)used.width / (float)used.height);
        glBindVertexArray(sVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        const uint32_t nonGameplay = PORT_GX_CAMERA_SCRIPTED | PORT_GX_CAMERA_POINTER_UI | PORT_GX_CAMERA_TEXT_UI;
        if (sVacuumHipValid && !settingsShown() && !sPausePoseActive && !sSaveWindowVisible.load() &&
            !handHudNarrative() && !(r.camera().flags & nonGameplay) && hudBrightness() > 0.0f) {
            if (!sVacuumHeld) {
                drawStarBitVacuum(ei, fbo, used, sVacuumHip, {0, -1, 0}, sVacuumFacing);
            } else if (sAimValid && !sAimOnPanel && xm::length(xm::cross(sAimDir, sAimUp)) > 0.01f) {
                const xm::Vec3 up = xm::cross(xm::normalize(xm::cross(sAimDir, sAimUp)), sAimDir);
                vacuumDrawn = drawStarBitVacuum(ei, fbo, used,
                                               sAimOrigin - up * (0.073f * kVacuumScale), sAimDir, up);
            }
        }
        if (!sUiLayers && !handHudOnHands()) {
            drawQuad(sHud.color, viewProj * panelModel(hudCenter(), kHudWidth, (float)sHud.width / sHud.height, hudOrientation()), false, 1.0f,
                     hudBrightness());
        }
        drawHandHud(frame, viewProj);
    } else {
        if (r.hasFrame() && sStereoFrame) {
            // The eye's picture of the stereo pair.  The pair goes to the
            // screen's layers once both are drawn (the two eyes may be
            // rendered a display refresh apart), so they never show
            // different game frames.
            gpu::EyeView ev;
            ev.index = eye;
            ev.flatStereo = true;
            ev.stereo[0] = eye == 0 ? sStereoShift : -sStereoShift;
            ev.stereo[1] = sConvergence;
            ev.stereo[2] = kStereoNear / sStereoFar;
            ev.stereo[3] = eye == 0 ? sStereoHudShift : -sStereoHudShift;
            ev.pointer[0] = ev.stereo[0] * sPointerParallax;
            ev.pointer[1] = sPointerOnHud ? 1.0f : 0.0f;
            r.render(sFlatPair[eye], &ev, nullptr, gpu::HudMode::Inline);
            if (eye == 1) {
                sFlatFresh = sFlatRightFresh = true;
                sStereoShown = true;
                sScaledShown = false;
                sPictureW = sFlatPair[0].width;
                sPictureH = sFlatPair[0].height;
            }
        } else if (eye == 0 && r.hasFrame()) {
            r.render(sScaledFrame ? sFlatPair[0] : sFlat, nullptr, nullptr, gpu::HudMode::Inline);
            sFlatFresh = true;
            sStereoShown = false;
            sScaledShown = sScaledFrame;
            sPictureW = sFlatPair[0].width;
            sPictureH = sFlatPair[0].height;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, width, height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        // The dark around the screen; with the passthrough setting the image
        // is see-through there instead (premultiplied alpha), and the
        // compositor shows the room behind it.
        float dark = 1.0f - sPassAmount;
        glClearColor(0.004f * dark, 0.004f * dark, 0.012f * dark, dark);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (r.hasFrame() && !sUiLayers) {
            drawPanel(sStereoFrame ? sFlatPair[eye] : sScaledShown ? sFlatPair[0] : sFlat,
                      viewProj * panelModel(screenCenter(), screenWidth(), (float)sFlat.width / sFlat.height),
                      true);
        }
    }
    if (!sUiLayers) {
        settingsDraw(viewProj);
        setupDraw(viewProj);
    }
    drawLaser(ei, viewProj, vacuumDrawn);
    drawSkipIndicator(frame, viewProj);
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    endEyeTimer();
    sRenderNs += port_host_time_ns() - eyeStartNs;
    if (eye == 1) {
        port_perf_render(sRenderNs, sUploadNs);
    }
    return used;
}

void setMotionSize(int width, int height) {
    sMotionW = width;
    sMotionH = height;
}

void renderMotion(int eye, const FrameInfo& frame, GLuint motionTex, GLuint depthTex) {
    gpu::Renderer& r = gpu::renderer();
    const EyeInfo& ei = frame.eyes[eye];
    glBindFramebuffer(GL_FRAMEBUFFER, sMotionFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, motionTex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, depthTex, 0);
    glViewport(0, 0, sMotionW, sMotionH);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xFF);
    glBindVertexArray(sVao);

    // This frame's normalized device coordinates -> the room, and the room
    // -> the last frame's clip space (the head moved in between).
    xm::Mat4 viewProj = ei.proj * ei.view;
    xm::Mat4 ndcToStage = xm::inverse(viewProj);
    const MotionFrame& prev = sMotionOn && sMotionPrev.valid ? sMotionPrev : sMotionCur;
    xm::Mat4 prevViewProj = ei.proj * (sMotionOn ? prev.eyeView[eye] : ei.view);
    xm::Mat4 still = prevViewProj * ndcToStage;  // points fixed in the room
    xm::Mat4 worldDelta, playerDelta;
    motionDeltas(&worldDelta, &playerDelta);

    glUseProgram(sMotionProgram);
    glUniform1f(sMotionMaxDepth, kFarDepth);
    glUniform1i(sMotionDepth, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindSampler(0, 0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    if (sMotionOn && sMotionCur.vr && sSnapTaken[eye]) {
        // The scene's depth and player tags (the same size: an exact copy).
        glBindFramebuffer(GL_READ_FRAMEBUFFER, sSnap[eye].fbo);
        glBlitFramebuffer(0, 0, sMotionW, sMotionH, 0, 0, sMotionW, sMotionH, GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, sMotionFbo);
        glBindTexture(GL_TEXTURE_2D, sSnap[eye].depth);
        glEnable(GL_STENCIL_TEST);
        glStencilMask(0);
        glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        glStencilFunc(GL_EQUAL, 0, 0xFF);
        motionPass(prevViewProj * worldDelta * ndcToStage, -1.0f, 0.0f);
        glStencilFunc(GL_EQUAL, 1, 0xFF);
        motionPass(prevViewProj * playerDelta * ndcToStage, -1.0f, 1.0f);
        glDisable(GL_STENCIL_TEST);
        glStencilMask(0xFF);
        // The HUD panel, where it covers the view, stays in the room (unless
        // it is a compositor layer of its own).
        if (!sUiLayers && !handHudOnHands()) {
            motionQuad(sHud.color, viewProj * panelModel(hudCenter(), kHudWidth, (float)sHud.width / sHud.height, hudOrientation()), 0.3f, still,
                       0.5f);
        }
    } else {
        // No scene depth: the virtual screen in the room, or (a frame the
        // game drew no scene into) the far background.
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClearDepthf(1.0f);
        glClearStencil(0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glBindTexture(GL_TEXTURE_2D, 0);
        bool vr = sMotionOn && sMotionCur.vr;
        motionPass(prevViewProj * (vr ? worldDelta : xm::Mat4::identity()) * ndcToStage, kFarDepth, vr ? 0.0f : 0.5f);
        if (!vr && r.hasFrame() && !sUiLayers) {
            motionQuad(sFlat.color, viewProj * panelModel(screenCenter(), screenWidth(), (float)sFlat.width / sFlat.height), -1.0f, still, 0.5f);
        }
    }
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

bool finishMotion(xm::Quat* deltaOrientation, xm::Vec3* deltaPosition) {
    *deltaOrientation = {0.0f, 0.0f, 0.0f, 1.0f};
    *deltaPosition = {0.0f, 0.0f, 0.0f};
    if (!sMotionOn) {
        return true;
    }
    bool noSnapshot = sMotionCur.vr && !(sSnapTaken[0] && sSnapTaken[1]);
    bool cut = !sMotionPrev.valid || sMotionPrev.vr != sMotionCur.vr || sMotionCur.snapped || noSnapshot || sPlayerJumped;
    if (sMotionPrev.valid && sMotionPrev.vr && sMotionCur.vr) {
        // The room's pose in the world relative to the last frame's: the
        // last frame's stage from this one's (a rigid motion: the diorama's
        // scale cancels out).
        xm::Mat4 d = sMotionPrev.stageFromWorld * xm::inverse(sMotionCur.stageFromWorld);
        *deltaOrientation = xm::quatFromMatrix(d);
        *deltaPosition = {d.at(0, 3), d.at(1, 3), d.at(2, 3)};
    }
    sMotionPrev = sMotionCur;
    sLogMotionFrames++;
    sLogMotionCuts += cut;
    sLogNoSnapshot += noSnapshot;
    sLogJumps += sPlayerJumped;
    if (sNow - sLogMotionAt >= 10.0) {
        if (sLogMotionAt > 0.0) {
            port_log("vr: SpaceWarp: %d frames with motion vectors in the last 10 s, %d not to extrapolate (%d without the scene's depth, %d Mario jumps)",
                     sLogMotionFrames, sLogMotionCuts, sLogNoSnapshot, sLogJumps);
        }
        sLogMotionAt = sNow;
        sLogMotionFrames = sLogMotionCuts = sLogNoSnapshot = sLogJumps = 0;
    }
    return cut;
}

void motionDebugImage(GLuint motionTex, std::vector<unsigned char>* rgba, std::string* summary) {
    int w = sMotionW, h = sMotionH;
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, motionTex, 0);
    std::vector<float> mv((size_t)w * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, mv.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    rgba->assign((size_t)w * h * 4, 0);
    double sum[3] = {0, 0, 0};
    int count[3] = {0, 0, 0};
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const float* m = &mv[((size_t)y * w + x) * 4];
            unsigned char* o = &(*rgba)[((size_t)y * w + x) * 4];
            for (int c = 0; c < 2; c++) {
                float v = 0.5f + m[c] * 20.0f;
                o[c] = (unsigned char)(v < 0.0f ? 0 : v > 1.0f ? 255 : v * 255.0f + 0.5f);
            }
            o[2] = (unsigned char)(fminf(1.0f, fmaxf(0.0f, m[3])) * 255.0f + 0.5f);
            o[3] = 255;
            int kind = m[3] > 0.75f ? 2 : m[3] > 0.25f ? 1 : 0;
            sum[kind] += sqrt((double)m[0] * m[0] + (double)m[1] * m[1]);
            count[kind]++;
        }
    }
    char buf[256];
    snprintf(buf, sizeof(buf), "world %d px avg %.5f, room %d px avg %.5f, player %d px avg %.5f (NDC per frame)", count[0],
             count[0] ? sum[0] / count[0] : 0.0, count[1], count[1] ? sum[1] / count[1] : 0.0, count[2], count[2] ? sum[2] / count[2] : 0.0);
    *summary = buf;
}

bool pointerFromRayImpl(xm::Vec3 origin, xm::Vec3 dir, float* x, float* y);

bool takePointerTouch() {
    int64_t at = sTouchPulseAt.load();
    if (at == 0 || at == sTouchTaken.load()) {
        return false;
    }
    sTouchTaken.store(at);
    return true;
}

void pointerLost() {
    sAimValid = false;
    std::lock_guard<std::mutex> lock(sRayLock);
    sRayValid = false;
    sVacuumIntakeValid = false;
    if (sVacuumCollectionMode.load() == 2) sVacuumCollectionMode.store(1);
}

bool pointerFromRay(xm::Vec3 origin, xm::Vec3 dir, float* x, float* y, xm::Vec3 aimUp) {
    bool hit = pointerFromRayImpl(origin, dir, x, y);
    sAimValid = true;
    sLastAimAt = port_host_time_ns();
    sAimOnPanel = false;  // until setAimLength says so
    sAimOrigin = origin;
    sAimUp = aimUp;
    sAimDir = xm::normalize(dir);
    {
        std::lock_guard<std::mutex> lock(sRayLock);
        sRayValid = sVrMode && sRig.valid;
        if (sRayValid) {
            xm::Vec3 o = stageToWorld(sRig, sRigParams, origin);
            xm::Vec3 d = xm::normalize(stageDirToWorld(sRig, sAimDir));
            float w[6] = {o.x, o.y, o.z, d.x, d.y, d.z};
            memcpy(sRayWorld, w, sizeof(w));
            if (sVacuumHeld && sPointerInWorld.load() && sRigParams.scale > 0.0f) {
                sVacuumIntakeWorld = stageToWorld(sRig, sRigParams, origin + sAimDir * kVacuumMouth);
                sVacuumArrivalRadius = 0.014f / sRigParams.scale;
                sVacuumIntakeValid = true;
                sVacuumCollectionMode.store(2);
            }
        }
    }
    (void)hit;
    return hit;
}

bool pointerFromRayImpl(xm::Vec3 origin, xm::Vec3 dir, float* x, float* y) {
    const gpu::CameraInfo& cam = gpu::renderer().camera();
    // Use the aiming screen as soon as the cannon view starts, including
    // the first part of the presentation fade out of the diorama.
    const bool useVrPointer = sVrMode && !(cam.flags & PORT_GX_CAMERA_CANNON_AIM);
    const bool inWorld = useVrPointer && !(cam.flags & PORT_GX_CAMERA_POINTER_UI);
    sPointerInWorld = inWorld;
    if (inWorld) {
        // Aiming into the diorama: take the point of the ray nearest the
        // watched point (Mario) and project it with the game camera, so the
        // game's pointer ray passes through what the player aims at.
        xm::Vec3 d = xm::normalize(dir);
        float t = xm::dot(sRigParams.anchor - origin, d);
        if (t < 0.05f) t = 0.05f;
        // The laser runs on to where the game found the first surface in its
        // way, or to where star bits aim in open space.
        bool reachKnown = port_host_time_ns() - sReachAt.load() < 250000000;
        sAimLength = reachKnown ? fmaxf(0.05f, sReachWorld.load() * sRigParams.scale) : t;
        xm::Vec3 w = stageToWorld(sRig, sRigParams, origin + d * t);
        const float* v = cam.view;
        float vx = v[0] * w.x + v[1] * w.y + v[2] * w.z + v[3];
        float vy = v[4] * w.x + v[5] * w.y + v[6] * w.z + v[7];
        float vz = v[8] * w.x + v[9] * w.y + v[10] * w.z + v[11];
        if (vz > -1.0f) return false;  // behind the game camera
        float ty = tanf(cam.fovy * 0.5f * 3.14159265f / 180.0f);
        float aspect = cam.aspect > 0.1f ? cam.aspect : 16.0f / 9.0f;
        // Kept on screen: the game only tests its pointer targets while the
        // cursor is on screen, and those tests use the 3D aim ray here (see
        // port_vr_pointer_ray), so aiming far to the side still works.
        *x = fminf(0.98f, fmaxf(-0.98f, (vx / -vz) / (ty * aspect)));
        *y = fminf(0.98f, fmaxf(-0.98f, -(vy / -vz) / ty));
        return true;
    }
    if (useVrPointer) {
        xm::Vec3 center = hudCenter();
        sAimLength = panelDistance(origin, dir, center, sPausePoseActive ? sPauseHudNormal : xm::Vec3{0, 0, 1});
        return sPausePoseActive
                   ? rayPanel(origin, dir, center, sPauseHudRight, sPauseHudUp, sPauseHudNormal, kHudWidth, (float)sHud.width / sHud.height, x, y)
                   : rayPanel(origin, dir, center, kHudWidth, (float)sHud.width / sHud.height, x, y);
    }
    sAimLength = panelDistance(origin, dir, screenCenter());
    return rayPanel(origin, dir, screenCenter(), screenWidth(), (float)sFlat.width / sFlat.height, x, y);
}

// ---------------------------------------------------------------------------
// UI layers (see vr_renderer.h)
// ---------------------------------------------------------------------------
void setUiLayers(bool on) {
    sUiLayers = on;
    port_log("vr: the HUD, settings panel and virtual screen %s", on ? "go out as compositor layers" : "are drawn into the eye images");
}

bool uiLayers() { return sUiLayers; }

void uiLayerSize(int which, int* width, int* height) {
    if (which == kHudLayer) {
        *width = sHud.width;
        *height = sHud.height;
    } else if (which == kScreenLayer || which == kScreenRightLayer) {
        *width = sFlat.width;
        *height = sFlat.height;
    } else if (which == kSetupLayer) {
        setupLayerSize(width, height);
    } else {
        settingsLayerSize(width, height);
    }
}

UiLayer uiLayer(int which) {
    UiLayer l;
    if (which == kHudLayer) {
        // Only while it holds something: a layer costs the compositor its
        // area on every refresh, drawn or not.
        l.visible = sUiLayers && sVrMode && !handHudOnHands() && sHudDraws > 0 && hudBrightness() > 0.001f;
        l.changed = sHudFresh;
        l.position = hudCenter();
        l.orientation = hudOrientation();
        l.width = kHudWidth;
        l.height = kHudWidth * (float)sHud.height / (float)sHud.width;
        return l;
    }
    if (which == kScreenLayer || which == kScreenRightLayer) {
        // The virtual screen (menus, cutscenes, the giant screen's gameplay):
        // sampled once by the compositor, and steady at the display's rate.
        // A stereo pair goes out as a layer for each eye.
        bool right = which == kScreenRightLayer;
        l.visible = sUiLayers && !sVrMode && gpu::renderer().hasFrame() && (!right || sStereoShown);
        l.changed = right ? sFlatRightFresh : sFlatFresh;
        l.eye = !sStereoShown ? kBothEyes : right ? kRightEye : kLeftEye;
        if (sStereoShown || sScaledShown) {
            l.imageWidth = sPictureW;
            l.imageHeight = sPictureH;
        }
        l.position = screenCenter();
        l.width = screenWidth();
        l.height = screenWidth() * (float)sFlat.height / (float)sFlat.width;
        return l;
    }
    l = which == kSetupLayer ? setupLayer() : settingsLayer();
    l.visible = l.visible && sUiLayers;
    return l;
}

void drawUiLayer(int which, GLuint fbo) {
    int w, h;
    uiLayerSize(which, &w, &h);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    // The picture fills the part of the image the layer shows.
    UiLayer part = uiLayer(which);
    glViewport(0, 0, part.imageWidth ? part.imageWidth : w, part.imageHeight ? part.imageHeight : h);
    if (which == kHudLayer) {
        drawQuad(sHud.color, xm::scale(2.0f), false, 1.0f, hudBrightness());
        sHudFresh = false;
    } else if (which == kScreenLayer) {
        drawQuad(sStereoShown || sScaledShown ? sFlatPair[0].color : sFlat.color, xm::scale(2.0f), true, 1.0f);
        sFlatFresh = false;
    } else if (which == kScreenRightLayer) {
        drawQuad(sFlatPair[1].color, xm::scale(2.0f), true, 1.0f);
        sFlatRightFresh = false;
    } else if (which == kSetupLayer) {
        setupDrawLayer();
    } else {
        settingsDrawLayer();
    }
    glBindVertexArray(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void compositeUiLayer(int which, GLuint texture, const xm::Mat4& viewProj) {
    UiLayer l = uiLayer(which);
    xm::Mat4 size = xm::Mat4::identity();
    size.at(0, 0) = l.width;
    size.at(1, 1) = l.height;
    xm::Mat4 mvp = viewProj * xm::poseMatrix(l.orientation, l.position) * size;
    glUseProgram(sLayerProgram);
    glUniformMatrix4fv(sLayerMvp, 1, GL_FALSE, mvp.m);
    int w, h;
    uiLayerSize(which, &w, &h);
    glUniform2f(sLayerUvScale, l.imageWidth ? (float)l.imageWidth / w : 1.0f, l.imageHeight ? (float)l.imageHeight / h : 1.0f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glBindSampler(0, 0);
    glUniform1i(sLayerTex, 0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBindVertexArray(sVao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
    glBindVertexArray(0);
}

void drawReticle2d(float x, float y, float rx, float ry) {
    glUseProgram(sLaserProgram);
    xm::Mat4 id = xm::Mat4::identity();
    glUniformMatrix4fv(sLaserMvp, 1, GL_FALSE, id.m);
    float corners[12] = {x - rx, y - ry, 0.0f, x + rx, y - ry, 0.0f, x - rx, y + ry, 0.0f, x + rx, y + ry, 0.0f};
    glUniform3fv(sLaserCorners, 4, corners);
    glUniform4f(sLaserColor, 1.0f, 0.95f, 0.55f, 0.95f * overlayBrightness());
    glUniform1i(sLaserShape, 1);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    glBindVertexArray(sVao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
}

}  // namespace vr
