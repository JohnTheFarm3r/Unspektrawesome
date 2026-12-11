// Shared declarations of the highlight recovery passes.
//
// Pyramid texels hold (w * chromaticity, w): the brightness weighted average
// chromaticity (r, g, b summing to 1) of the unclipped Bayer quads below them
// and a confidence w in [0, 1].

layout(push_constant) uniform PC {
    ivec2 size;      // CFA width, height
    ivec2 grid;      // pyramid level 0 size
    ivec4 pos;       // quad index (x + 2y) of R, G1, G2, B
    vec4 level;      // clip level, ramp start, ramp end, largest rebuilt value
    vec4 neutral;    // chromaticity of white, number of pyramid levels in w
    ivec4 misc;      // CFA format, pull source level, levels to write (pull) or stage, debug flags
    vec4 black;      // raw16: black level of the samples at (0,0), (1,0), (0,1), (1,1)
    vec4 range;      // raw16: white - black of the same samples
    vec4 conv;       // 1 / clip level
} pc;

// CFA formats (pc.misc.x). The 16 bit formats need a width that is a multiple of 4.
const int FMT_F32 = 0;    // float, any width
const int FMT_F32X4 = 1;  // float, width a multiple of 4
const int FMT_F16 = 2;    // half float
const int FMT_RAW16 = 3;  // sensor values, normalized with pc.black and pc.range

// Black level and white - black of the four samples of row y from a
// multiple of 4.
vec4 rowBlack(int y) { return (y & 1) == 0 ? pc.black.xyxy : pc.black.zwzw; }
vec4 rowRange(int y) { return (y & 1) == 0 ? pc.range.xyxy : pc.range.zwzw; }

// The CFA buffer is seen through several views; the ones of the frame's
// format are used. Reads go through read-only views, which mobile GPUs cache.
layout(std430, binding = 9) readonly buffer CfaIn { float cfaIn[]; };
layout(std430, binding = 8) readonly buffer CfaIn4 { vec4 cfaIn4[]; };
layout(std430, binding = 11) readonly buffer CfaIn16 { uvec2 cfaIn16[]; };

// Four samples of row y from x0 (a multiple of 4), normalized so that the
// clip level is pc.level.x.
vec4 loadRow(int y, int x0) {
    y = min(y, pc.size.y - 1);
    const int fmt = pc.misc.x;
    if (fmt == FMT_F32X4) return cfaIn4[(y * pc.size.x + x0) >> 2];
    if (fmt >= FMT_F16) {
        const uvec2 u = cfaIn16[(y * pc.size.x + x0) >> 2];
        if (fmt == FMT_F16) return vec4(unpackHalf2x16(u.x), unpackHalf2x16(u.y));
        const vec4 raw = vec4(uvec4(u.x & 0xFFFFu, u.x >> 16, u.y & 0xFFFFu, u.y >> 16));
        return (raw - rowBlack(y)) / rowRange(y);
    }
    const int o = y * pc.size.x, xm = pc.size.x - 1;
    return vec4(cfaIn[o + min(x0, xm)], cfaIn[o + min(x0 + 1, xm)], cfaIn[o + min(x0 + 2, xm)], cfaIn[o + min(x0 + 3, xm)]);
}

#ifdef HR_CFA_WRITE
layout(std430, binding = 0) writeonly buffer CfaOut { float cfaOut[]; };
layout(std430, binding = 10) writeonly buffer CfaOut4 { vec4 cfaOut4[]; };
layout(std430, binding = 12) writeonly buffer CfaOut16 { uvec2 cfaOut16[]; };

void storeRow(int y, int x0, vec4 v) {
    const int fmt = pc.misc.x;
    if (fmt == FMT_F32X4) {
        cfaOut4[(y * pc.size.x + x0) >> 2] = v;
    } else if (fmt == FMT_F16) {
        cfaOut16[(y * pc.size.x + x0) >> 2] = uvec2(packHalf2x16(v.xy), packHalf2x16(v.zw));
    } else if (fmt == FMT_RAW16) {
        const uvec4 r = uvec4(clamp(round(v * rowRange(y) + rowBlack(y)), 0.0, 65535.0));
        cfaOut16[(y * pc.size.x + x0) >> 2] = uvec2(r.x | (r.y << 16), r.z | (r.w << 16));
    } else {
        const int o = y * pc.size.x;
        if (x0 < pc.size.x) cfaOut[o + x0] = v.x;
        if (x0 + 1 < pc.size.x) cfaOut[o + x0 + 1] = v.y;
        if (x0 + 2 < pc.size.x) cfaOut[o + x0 + 2] = v.z;
        if (x0 + 3 < pc.size.x) cfaOut[o + x0 + 3] = v.w;
    }
}
#endif

// Component i of a quad (x + 2y order) without indexing a local array, which
// mobile compilers move to slow scratch memory.
float pick(vec4 q, int i) {
    return dot(q, vec4(equal(ivec4(i), ivec4(0, 1, 2, 3))));
}

// Weighted chromaticity sum of one quad, zero when anything in it is near clipping.
// `even` says whether the quad's surroundings are about as bright as it is.
vec4 quadSample(float r, float g1, float g2, float b, bool even) {
    float mx = max(max(r, b), max(g1, g2));
    vec3 c = max(vec3(r, 0.5 * (g1 + g2), b), vec3(0.0));
    float sum = c.r + c.g + c.b;
    // A quad on the edge between two objects (a treetop against the sky)
    // mixes their colors into one that belongs to neither; it gives no
    // color. The two greens of a quad sample different spots and tell such
    // edges too.
    const bool gEven = min(g1, g2) >= 0.85 * max(g1, g2);
    // Stage 1 takes unclipped quads only. Stage 2 also takes quads with one
    // clipped channel, which stage 1 rebuilt reliably from the other two.
    const int high = int(r >= pc.level.y) + int(max(g1, g2) >= pc.level.y) + int(b >= pc.level.y);
    if (high > (pc.misc.z == 2 ? 1 : 0) || sum <= 1e-6 || !even || !gEven) return vec4(0.0);
    // Brightness weight: the color of bright surroundings describes a
    // highlight far better than that of shadows next to it.
    // The steep power (m^16) keeps darker surroundings (a roof, a wall in
    // shade under a white sky) from coloring a highlight: 16 quads at 0.8 of
    // the clip level add up to a confidence of 0.45, at 0.95 of it to 7.
    float m = clamp(mx * pc.conv.x, 0.0, 1.0); // conv.x = 1 / clip level
    float w = m * m;
    w *= w;
    w *= w;
    w *= w;
    return vec4(c * (w / sum), w);
}

// Sum of four texels, scaled down to confidence 1 at most.
vec4 merge4(vec4 a, vec4 b, vec4 c, vec4 d) {
    vec4 s = a + b + c + d;
    return s.w > 1.0 ? s / s.w : s;
}
