#extension GL_GOOGLE_include_directive : require

#define RAW_GEOMETRY_BINDING 9
#define UNSPEKTRA_AMAZE_INPUT
#include "raw_input.glsl"

layout(constant_id = 7) const int AMAZE_BAYER_OFFSET_X = 0;
layout(constant_id = 14) const int AMAZE_BAYER_OFFSET_Y = 0;
#define AMAZE_WIDTH frameGeometry.rawBounds.z
#define AMAZE_HEIGHT frameGeometry.rawBounds.w

// Normalized mosaic sample at a position relative to the RAW crop.
highp float getRaw(ivec2 position)
{
    return rawNormalized(position + frameGeometry.rawBounds.xy);
}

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
