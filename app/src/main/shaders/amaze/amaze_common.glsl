#extension GL_GOOGLE_include_directive : require

#define RAW_GEOMETRY_BINDING 9
#include "raw_input.glsl"

layout(constant_id = 7) const int AMAZE_BAYER_OFFSET_X = 0;
layout(constant_id = 14) const int AMAZE_BAYER_OFFSET_Y = 0;
#define AMAZE_WIDTH frameGeometry.rawBounds.z
#define AMAZE_HEIGHT frameGeometry.rawBounds.w

// Highlight recovery rebuilds clipped samples above the white level, so the recovered mosaic keeps room
// above it: frames stored at a finer scale than 13 bits, such as merged frames, are stored at 13 bits.
// The renderer gives highlight recovery the same scaled levels.
float recoveredMosaicScale()
{
    vec4 levels = rawParams.whiteLevel;
    return min(1.0, 8191.0 / max(max(max(levels.x, levels.y), max(levels.z, levels.w)), 1.0));
}

#ifndef UNSPEKTRA_HR_INPUT_PASS
// The mosaic of the RAW crop after highlight recovery: 16-bit samples in rows of a multiple of
// four. Rebuilt samples may be above the white level.
layout(set = 0, binding = 11, std430) readonly buffer RecoveredMosaic {
    uint words[];
} recoveredMosaic;

uint recoveredSample(ivec2 site)
{
    ivec2 local = site - frameGeometry.rawBounds.xy;
    uint index = uint(local.y * ((frameGeometry.rawBounds.z + 3) & ~3) + local.x);
    return (recoveredMosaic.words[index >> 1u] >> ((index & 1u) * 16u)) & 65535u;
}

// Normalized mosaic sample at a position relative to the RAW crop. With highlight recovery
// (reserved0.w) the samples come from the recovered mosaic.
highp float getRaw(ivec2 position)
{
    ivec2 site = position + frameGeometry.rawBounds.xy;
    if (rawColor.reserved0.w <= 0.5) return rawNormalized(site);
    site = clampRawCoordinateToParity(site);
    int levelIndex = cfaLevelIndex(site);
    float scale = recoveredMosaicScale();
    float black = rawParams.blackLevel[levelIndex] * scale;
    float white = rawParams.whiteLevel[levelIndex] * scale;
    float value = float(recoveredSample(site));
    float shading = rawLensGain(geometryLensShadingUv(rawSourceUv(site), rawParams.dimensions.xy), levelIndex);
    return max((value - black) / max(white - black, 1.0), 0.0) *
           shading * rawColor.whiteBalanceExposure[cfaColor(site)];
}
#endif

ivec2 amazeRedOffset()
{
    return ivec2(AMAZE_BAYER_OFFSET_X, AMAZE_BAYER_OFFSET_Y);
}

int amazeFc(ivec2 position)
{
    int x = position.x & 1;
    int y = position.y & 1;
    if (x == AMAZE_BAYER_OFFSET_X && y == AMAZE_BAYER_OFFSET_Y)
        return CFA_RED;
    if (x == 1 - AMAZE_BAYER_OFFSET_X && y == 1 - AMAZE_BAYER_OFFSET_Y)
        return CFA_BLUE;
    return CFA_GREEN;
}
