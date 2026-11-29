// AMZ photo demosaic: shared declarations.
// Clean-room AMaZE-style demosaic built from the published methods cited in each pass.
// All passes operate on an "extended tile": the core tile plus a halo on every side.
// Every intermediate quantity lives in one float plane of the work buffer.

#extension GL_GOOGLE_include_directive : require

layout(push_constant) uniform Tile { ivec4 bounds; } tile;
#include "amaze/amaze_common.glsl"

layout(local_size_x_id = 12, local_size_y_id = 13, local_size_z = 1) in;

layout(std430, set = 0, binding = 14) buffer AmzWork { float work[]; };

// Constants of the algorithm.
struct AmzParams {
    vec4 k0;  // gradient regularizer, raw activity weight, direction exponent, roughness weight
    vec4 k1;  // roughness distance, roughness half lines, area estimate bias, weight smoothing
    vec4 k2;  // chroma regularizer, median strength, outlier start, outlier full
    vec4 k4;  // zipper strength (chroma), zipper strength (green), direction clarity start, full
    vec4 k5;  // zipper filter (0 median, 1 [1 2 1], 2 [1 4 6 4 1]), one-sided direction errors, one-sided green mode, asymmetry ratio
    vec4 k6;  // LMMSE shrinkage, step ratio that disables it, green clamp margin (relative, negative = off), absolute
    vec4 k7;  // clamp the area estimate to the green neighbors, Laplacian correction gain, chroma gate of the area estimate
    vec4 k8;  // thin line ratio estimate: strength, saturation start, full, overshoot regularizer
    vec4 k9;  // chroma ratio estimate: strength, saturation start, full, C1 limit relative to C2
    vec4 k10; // thin line measure: start, full (0 = not required), diagonal pass only, reserved
    vec4 k11; // color smoothing radius (0, 1, 2), its strength, pixel-frequency notch strength, notch along the edge only
};
const AmzParams P = AmzParams(
    vec4(1e-3, 0.5, 2.0, 1.0),
    vec4(2.0, 2.0, 1.5, 1.0),
    vec4(0.1, 0.5, 2.0, 4.0),
    vec4(1.0, 1.0, 0.1, 0.5),
    vec4(1.0, 4.0, 4.0, 4.0),
    vec4(0.5, 1.2, -1.0, 0.0),
    vec4(0.0, 1.0, 0.1, 0.0),
    vec4(0.0, 0.05, 0.15, 0.02),
    vec4(0.0, 0.05, 0.15, 0.0),
    vec4(0.03, 0.10, 0.0, 0.0),
    vec4(1.0, 0.5, 1.0, 1.0));

const int AMZ_HALO = 32;

// Work buffer planes
#define PL_CFA   0   // mosaic in the working domain
#define PL_DH    1   // horizontal color difference G - X
#define PL_DV    2   // vertical color difference G - X
#define PL_GH    3   // horizontal CFA activity
#define PL_GV    4   // vertical CFA activity
#define PL_W     5   // horizontal weight
#define PL_WR    6   // regularized horizontal weight
#define PL_NYQ   7   // weight of the area green estimate
#define PL_G     8   // full green
#define PL_DR    9   // R - G
#define PL_DB    10  // B - G
#define PL_HL    11  // reserved
#define PL_SH    12  // directional low-pass of DH
#define PL_SV    13  // directional low-pass of DV
#define PL_DHF   14  // LMMSE estimate of DH
#define PL_DVF   15  // LMMSE estimate of DV
#define PL_FA1   16  // horizontally filtered checkerboard demodulation
#define PL_FAX   17  // horizontally filtered (pi, 0) demodulation
#define PL_FAY   18  // horizontally filtered (0, pi) demodulation
#define PL_C1    19  // chroma C1
#define PL_C2X   20  // chroma C2 from the (pi, 0) carrier
#define PL_C2Y   21  // chroma C2 from the (0, pi) carrier
#define PL_GFD   22  // area green estimate
#define AMZ_PLANES 23

#define COL_R 0
#define COL_G 1
#define COL_B 2

ivec2 amzExt() { return tile.bounds.zw; }
ivec2 amzOrg() { return tile.bounds.xy; }
ivec2 amzImage() { return ivec2(AMAZE_WIDTH, AMAZE_HEIGHT); }

ivec2 pix() { return ivec2(gl_GlobalInvocationID.xy); }
bool outside(ivec2 p) { return p.x >= amzExt().x || p.y >= amzExt().y; }

int planeBase(int k) { return k * amzExt().x * amzExt().y; }

#ifdef AMZ_TEXEL_READS
// The same work buffer read through a texel buffer view: identical values, but the reads go
// through the texture cache, which some GPUs do not use for storage buffers.
layout(set = 0, binding = 15) uniform samplerBuffer amzWorkTexels;
float ld(int k, ivec2 p) {
    p = clamp(p, ivec2(0), amzExt() - 1);
    return texelFetch(amzWorkTexels, planeBase(k) + p.y * amzExt().x + p.x).r;
}
#else
float ld(int k, ivec2 p) {
    p = clamp(p, ivec2(0), amzExt() - 1);
    return work[planeBase(k) + p.y * amzExt().x + p.x];
}
#endif
float ld(int k, ivec2 p, int dx, int dy) { return ld(k, p + ivec2(dx, dy)); }

void st(int k, ivec2 p, float v) { work[planeBase(k) + p.y * amzExt().x + p.x] = v; }

// CFA color at an extended-tile pixel, from the image parity so that the
// pattern stays consistent across tiles and mirrored borders.
int colorAt(ivec2 p) {
    int c = amazeFc(amzOrg() + p);
    return c == CFA_RED ? COL_R : c == CFA_BLUE ? COL_B : COL_G;
}
bool isGreen(ivec2 p) { return colorAt(p) == COL_G; }

// Chroma carriers of the mosaic at a pixel: sx = +1 in red columns, sy = -1 in
// red rows, so that s2 = (sx - sy) / 2 is +1 at R, -1 at B, 0 at G and
// s1 = -sx * sy is +1 at R and B, -1 at G.
vec2 carriers(ivec2 p) {
    ivec2 g = amzOrg() + p;
    ivec2 red = amazeRedOffset();
    float sx = (g.x & 1) == red.x ? 1.0 : -1.0;
    float sy = (g.y & 1) == red.y ? -1.0 : 1.0;
    return vec2(sx, sy);
}

float C(ivec2 p, int dx, int dy) { return ld(PL_CFA, p + ivec2(dx, dy)); }
float Gr(ivec2 p, int dx, int dy) { return ld(PL_G, p + ivec2(dx, dy)); }

float sqr(float x) { return x * x; }

// Limits an interpolated green at an R/B site to the range of its four
// measured green neighbors, widened by a margin relative to that range.
float clampGreen(ivec2 p, float g) {
    if (P.k6.z < 0.0) return g;
    float n = C(p, 0, -1), s = C(p, 0, 1), w = C(p, -1, 0), e = C(p, 1, 0);
    float lo = min(min(n, s), min(w, e)), hi = max(max(n, s), max(w, e));
    float m = P.k6.z * (hi - lo) + P.k6.w;
    return clamp(g, lo - m, hi + m);
}

// 3x3 binomial low-pass of the mosaic: (R + 2G + B) / 4 at every CFA site.
float lowpass(ivec2 q) {
    return (4.0 * C(q, 0, 0) + 2.0 * (C(q, -1, 0) + C(q, 1, 0) + C(q, 0, -1) + C(q, 0, 1))
            + C(q, -1, -1) + C(q, 1, -1) + C(q, -1, 1) + C(q, 1, 1)) / 16.0;
}

// Local chroma that fine luminance texture cannot fake. Luminance near the
// horizontal Nyquist frequency leaks only into the C2 estimate of the (pi, 0)
// carrier, near the vertical one only into that of the (0, pi) carrier, so the
// smaller of the two is used.
float robustChroma(ivec2 p) {
    float c2 = min(abs(ld(PL_C2X, p)), abs(ld(PL_C2Y, p)));
    float c1 = abs(ld(PL_C1, p));
    if (P.k9.w > 0.0) c1 = min(c1, P.k9.w * c2 + 0.02);
    return sqrt(c1 * c1 + c2 * c2);
}

// Thin line measure: across the line the pixel differs from both sides at
// distance 2, in its own CFA color or in green. At an ordinary edge only one
// side differs, in smooth areas neither.
float ridge(ivec2 p, ivec2 across) {
    float c0 = C(p, 0, 0), g0 = ld(PL_G, p);
    float rc = min(abs(c0 - ld(PL_CFA, p + 2 * across)), abs(c0 - ld(PL_CFA, p - 2 * across)));
    float rg = min(abs(g0 - ld(PL_G, p + 2 * across)), abs(g0 - ld(PL_G, p - 2 * across)));
    return max(rc, rg);
}
float thinLine(ivec2 p) {
    float w = ld(PL_WR, p);
    float r = mix(ridge(p, ivec2(1, 0)), ridge(p, ivec2(0, 1)), w);
    return smoothstep(P.k10.x, P.k10.y, r);
}

float ratioChromaWeight(ivec2 p) {
    if (P.k9.x <= 0.0) return 0.0;
    float t = P.k9.x * smoothstep(P.k9.y, P.k9.z, robustChroma(p));
    if (P.k10.y > 0.0) t *= thinLine(p);
    return t;
}

// Ratio of the larger to the smaller of two non-negative error measures.
float asymRatio(float a, float b) { return (max(a, b) + 1e-12) / (min(a, b) + 1e-12); }

// Weight of estimate 1 against estimate 2 from their errors, e2^k / (e1^k + e2^k),
// finite when both errors are zero or tiny.
float errorWeight(float e1, float e2, float k) {
    float r = (max(e1, 0.0) + 1e-12) / (max(e2, 0.0) + 1e-12);
    return 1.0 / (1.0 + pow(min(r, 1e6), k));
}

// Working domain: the sRGB transfer curve, extended as an odd function so that
// noise around black keeps its sign. Smooth color differences and low-pass
// chroma hold far better in a perceptually even domain than in linear light.
float toDomain(float v) {
    float a = abs(v);
    float e = a <= 0.0031308 ? 12.92 * a : 1.055 * pow(a, 1.0 / 2.4) - 0.055;
    return v < 0.0 ? -e : e;
}
float fromDomain(float v) {
    float a = abs(v);
    float l = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return v < 0.0 ? -l : l;
}

// With highlight recovery the mosaic arrives without white balance; the
// demosaic runs white balanced (green = 1) and returns to camera levels.
bool amzUnbalancedInput() { return rawColor.reserved0.w > 0.5; }
vec3 amzBalance() {
    if (!amzUnbalancedInput()) return vec3(1.0);
    vec3 wb = max(rawColor.whiteBalanceExposure.xyz, vec3(1e-3));
    return wb / wb.g;
}
