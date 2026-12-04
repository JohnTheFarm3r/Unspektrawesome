// Exposure metering for the viewfinder, matching the GPU meter and auto-exposure programs, in two calls.
// The first reads the frame while the caller still holds it: it copies the sensor codes around every sample
// from the DSP colour cells, copies the RAW rows the samples need, or meters a processed camera stream
// directly. The second runs below the caller's priority and finishes from that copy: each RAW sample is
// cleaned of hot pixels and remosaiced like the GPU passes, demosaiced from its 3x3 neighbourhood, lens
// shaded, colour corrected (including the DCP table and clipping neutralisation) and reduced to luminance,
// then a centre-weighted mean or exact median is taken, optionally blended with a tapped spot.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#include "AEEStdErr.h"
#include "HAP_perf.h"
#include "qurt.h"
#include "unspektra_dsp.h"
#include "unspektra_mosaic_reference.h"

#define METER_WORKERS 8
#define METER_STACK (16 * 1024)
#define METER_MAX_SAMPLES (256 * 256)
#define METER_MAX_ROWS 32768
#define METER_PRIORITY_DROP 16

enum {
    L_RAW_W, L_RAW_H, L_OUT_W, L_OUT_H, L_CELL_W, L_CELL_H, L_CELL_STRIDE, L_CFA, L_ROTATION, L_MIRROR,
    L_BOUND_X, L_BOUND_Y, L_BOUND_W, L_BOUND_H, L_LENS_W, L_LENS_H, L_LENS_ON, L_DCP_BASE, L_METHOD, L_TAP,
    L_TAP_X, L_TAP_Y, L_SAMPLES_W, L_SAMPLES_H, L_FULL_CELLS, L_GEOMETRY_W, L_GEOMETRY_H, L_PARAMETER_W,
    L_PARAMETER_H, L_PHASE,
    // What the first call reads: 0 DSP colour cells, 1 the camera RAW plane, 2 a processed YUV camera stream.
    L_SOURCE,
    // The camera RAW plane: width, height, row stride in bytes, format (0 16-bit, 1 RAW10, 2 RAW12).
    L_SRC_W, L_SRC_H, L_SRC_STRIDE, L_SRC_FORMAT,
    // Hot pixel removal, the sensor's colour block size, its CFA and phase, and the remosaic step:
    // 0 none, 1 full size, 2 preview size, 3 one site per block. L_REMOSAIC_W/H: preview-size output.
    L_HOT, L_BLOCK, L_BLOCK_CFA, L_BLOCK_PX, L_BLOCK_PY, L_REMOSAIC, L_IDENTITY_LEVELS, L_REMOSAIC_W, L_REMOSAIC_H,
    // 1 when the GPU meters camera colour cells, which keep one 2x2 quad per cell: each site then reads its
    // cell's quad at the cell meter's step. 0 reads every site.
    L_CELL_SITES,
    // Processed stream: size, flags (1 full range, 2 converted to RGB), conversion model, then offset, row
    // stride and pixel stride of the Y, Cb and Cr planes.
    L_ISP_W, L_ISP_H, L_ISP_FLAGS, L_ISP_MODEL, L_ISP_PLANES,
    // 1 when the RAW source is the finished remosaic output, 16-bit sites in the meter's own space: sites are
    // read directly instead of being remosaiced again.
    L_MOSAIC_OUTPUT = L_ISP_PLANES + 9,
    // The source crop in eighths of a sensor site: x, y, width, height.
    L_SITE_CROP,
    L_COUNT = L_SITE_CROP + 4
};
enum {
    V_BLACK = 0, V_WHITE = 4, V_WB = 8, V_MATRIX = 11, V_DCP_BLEND = 20, V_CROP = 21, V_CALIBRATION = 25,
    V_LUMA = 29, V_NOISE_S = 32, V_NOISE_O = 33, V_ISP_EXPOSURE = 34, V_COUNT = 36
};
enum { SOURCE_CELLS = 0, SOURCE_RAW = 1, SOURCE_ISP = 2 };
enum { REMOSAIC_NONE = 0, REMOSAIC_FULL = 1, REMOSAIC_PREVIEW = 2, REMOSAIC_REDUCED = 3 };
enum { STAGE_CELLS, STAGE_MARK, STAGE_COPY, STAGE_ISP, STAGE_METER };

typedef struct {
    const uint8_t* source;
    const float* lens;
    int lensValues;
    const int* l;
    const float* v;
    int cellStep, cellShift;
    float invRange[4];
    // A site's place in the lens shading map, as a fraction of the map: lensA + site * lensB per axis.
    int shaded;
    float lensAx, lensBx, lensAy, lensBy;
    int block, rowBytes, rowRadius;
    // The preview-size remosaic's crop in sensor sites.
    int cropX, cropY, cropW, cropH;
    // The remosaic and hot pixel removal of a RAW source, shared with the DSP remosaic.
    Mosaic mosaic;
    MosaicHot hot;
    uint16_t* values;
    int16_t* sites;
    // The sensor site under every sample column and row.
    const int16_t* columnSites;
    const int16_t* rowSites;
    float* luminance;
    int stage, count, nextRow;
} Meter;

typedef struct {
    Meter* meter;
    int done;
} MeterWorker;

static float lumBuffer[METER_MAX_SAMPLES];
// Per sample: the sensor codes of its nine demosaic sites, and its centre site.
static uint16_t* gatheredValues;
static int16_t* gatheredSites;
// The sensor site under every sample column, followed by the site under every sample row.
static int16_t* siteTables;
// The RAW rows the samples read, copied by the first call: offset of each row in the copy, or -1.
static uint8_t* rowCopy;
static size_t rowCopyCapacity;
static int32_t rowOffsets[METER_MAX_ROWS];
static uint8_t rowNeeded[METER_MAX_ROWS];
static int32_t rowList[METER_MAX_ROWS];
// The source gathered by the last first call, which the second call requires; -1 when nothing is waiting.
static int gatheredSource = -1;
static float halfToFloatSlow(uint16_t h);

static inline float halfToFloat(uint16_t h) {
    const uint32_t exponent = (h >> 10) & 0x1fu;
    if (exponent == 0 || exponent == 31) return halfToFloatSlow(h);
    const uint32_t bits = ((uint32_t)(h & 0x8000u) << 16) | ((exponent + 112u) << 23) | ((uint32_t)(h & 0x3ffu) << 13);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

static float halfToFloatSlow(uint16_t h) {
    const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exponent = (h >> 10) & 0x1fu, mantissa = h & 0x3ffu, bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            exponent = 127 - 15 + 1;
            while (!(mantissa & 0x400u)) {
                mantissa <<= 1;
                --exponent;
            }
            bits = sign | (exponent << 23) | ((mantissa & 0x3ffu) << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7f800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static inline float maxf(float a, float b) { return a > b ? a : b; }
static inline float minf(float a, float b) { return a < b ? a : b; }
static inline int clampi(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }
static inline float fractf(float x) { return x - floorf(x); }
static inline float mixf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smooth(float e0, float e1, float x) {
    const float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static inline int cfaSite(int x, int y) { return (y & 1) * 2 + (x & 1); }
// 0 red, 1 green, 2 blue.
static inline int cfaColor(const Meter* m, int x, int y) {
    const int site = cfaSite(x, y), cfa = m->l[L_CFA];
    return site == cfa ? 0 : site == (cfa ^ 3) ? 2 : 1;
}
static inline int cfaLevel(const Meter* m, int x, int y) {
    const int site = cfaSite(x, y), cfa = m->l[L_CFA];
    return site == cfa ? 0 : site == (cfa ^ 3) ? 3 : (y & 1) + 1;
}

static inline void clampToParity(const Meter* m, int* x, int* y) {
    const int px = *x & 1, py = *y & 1;
    int minX = m->l[L_BOUND_X], minY = m->l[L_BOUND_Y];
    minX += (minX & 1) ^ px;
    minY += (minY & 1) ^ py;
    int maxX = m->l[L_BOUND_X] + m->l[L_BOUND_W] - 1, maxY = m->l[L_BOUND_Y] + m->l[L_BOUND_H] - 1;
    maxX -= (maxX & 1) ^ px;
    maxY -= (maxY & 1) ^ py;
    *x = clampi(*x, minX, maxX);
    *y = clampi(*y, minY, maxY);
}

static inline int cellIndex(const Meter* m, int position, int limit) {
    const int cell = m->cellShift >= 0 ? position >> m->cellShift : position / m->cellStep;
    return clampi(cell, 0, limit - 1);
}

// The sensor code at a site, rebuilt from its colour cell.
static inline int cellInteger(const Meter* m, int x, int y) {
    const int cx = cellIndex(m, x, m->l[L_CELL_W]), cy = cellIndex(m, y, m->l[L_CELL_H]);
    const uint16_t* cell = (const uint16_t*)m->source + ((size_t)cy * (size_t)m->l[L_CELL_STRIDE] + (size_t)cx) * 4u;
    const int channel = cfaLevel(m, x, y);
    const float black = m->v[V_BLACK + channel], white = m->v[V_WHITE + channel];
    return (int)mosaicRoundEven(halfToFloat(cell[channel]) * maxf(white - black, 1.0f) + black);
}

// ---- RAW plane, read from the rows copied by the first call ----

static inline int rawAt(const Meter* m, int x, int y) {
    x = clampi(x, 0, m->l[L_SRC_W] - 1);
    y = clampi(y, 0, m->l[L_SRC_H] - 1);
    const int32_t offset = rowOffsets[y];
    if (offset < 0) return 0;
    const uint8_t* row = rowCopy + offset;
    switch (m->l[L_SRC_FORMAT]) {
        case 1: {
            const uint8_t* group = row + (x >> 2) * 5;
            return group[x & 3] * 4 + ((group[4] >> ((x & 3) * 2)) & 3);
        }
        case 2: {
            const uint8_t* group = row + (x >> 1) * 3;
            return group[x & 1] * 16 + ((group[2] >> ((x & 1) * 4)) & 15);
        }
        default:
            return row[x * 2] | (row[x * 2 + 1] << 8);
    }
}

static int readRaw(const void* context, int x, int y) { return rawAt((const Meter*)context, x, y); }

static inline int sensorAt(const Meter* m, int x, int y) {
    return m->l[L_HOT] ? mosaicHotSite(&m->hot, x, y) : rawAt(m, x, y);
}

static int readSensor(const void* context, int x, int y) { return sensorAt((const Meter*)context, x, y); }

// The site of the quad a camera colour cell keeps for a site, on the site's own CFA parity.
static void cellQuadSite(const Meter* m, int x, int y, int* sx, int* sy) {
    const int step = m->cellStep, w = m->l[L_SRC_W], h = m->l[L_SRC_H];
    const int cx = clampi(x / step, 0, (w + step - 1) / step - 1), cy = clampi(y / step, 0, (h + step - 1) / step - 1);
    *sx = (cx * step < ((w - 2) & ~1) ? cx * step : ((w - 2) & ~1)) + (x & 1);
    *sy = (cy * step < ((h - 2) & ~1) ? cy * step : ((h - 2) & ~1)) + (y & 1);
    clampToParity(m, sx, sy);
}

// The sensor position a meter site is computed around, used to find the RAW rows it reads.
static void siteAnchor(const Meter* m, int x, int y, int* ax, int* ay) {
    if (m->l[L_MOSAIC_OUTPUT]) {
        *ax = x;
        *ay = y;
        return;
    }
    if (m->l[L_CELL_SITES] > 0) {
        cellQuadSite(m, x, y, ax, ay);
        return;
    }
    switch (m->l[L_REMOSAIC]) {
        case REMOSAIC_PREVIEW:
            *ax = mosaicPreviewSite(x, m->cropX, m->cropW, m->l[L_REMOSAIC_W], m->l[L_BOUND_X], m->l[L_BOUND_W]);
            *ay = mosaicPreviewSite(y, m->cropY, m->cropH, m->l[L_REMOSAIC_H], m->l[L_BOUND_Y], m->l[L_BOUND_H]);
            break;
        case REMOSAIC_REDUCED:
            *ax = clampi(mosaicReducedSite(x, m->block), 0, m->l[L_SRC_W] - 1);
            *ay = clampi(mosaicReducedSite(y, m->block), 0, m->l[L_SRC_H] - 1);
            break;
        default:
            *ax = x;
            *ay = y;
            break;
    }
}

// The sensor code the GPU meter reads at a meter site, after hot pixel removal and remosaic.
static int siteValue(const Meter* m, int x, int y) {
    if (m->l[L_SOURCE] == SOURCE_CELLS) return cellInteger(m, x, y);
    if (m->l[L_MOSAIC_OUTPUT]) return rawAt(m, x, y);
    if (m->l[L_CELL_SITES] > 0) {
        int sx, sy;
        cellQuadSite(m, x, y, &sx, &sy);
        return sensorAt(m, sx, sy);
    }
    switch (m->l[L_REMOSAIC]) {
        case REMOSAIC_FULL:
            return mosaicSite(&m->mosaic, x, y);
        case REMOSAIC_PREVIEW: {
            int sx, sy;
            siteAnchor(m, x, y, &sx, &sy);
            return mosaicSite(&m->mosaic, sx, sy);
        }
        case REMOSAIC_REDUCED: {
            int sx, sy;
            siteAnchor(m, x, y, &sx, &sy);
            return (int)mosaicEncode(&m->mosaic, sx, sy, mosaicLevel(x & 1, y & 1, m->l[L_CFA]));
        }
        default:
            return sensorAt(m, x, y);
    }
}
static inline void lensUv(const Meter* m, float u, float v, float* outU, float* outV) {
    const float* c = m->v + V_CALIBRATION;
    const float w = (float)m->l[L_RAW_W], h = (float)m->l[L_RAW_H];
    const float ax = (u - c[0]) * w - 0.5f, ay = (v - c[1]) * h - 0.5f;
    const float lx = c[2] * w - 1.0f, ly = c[3] * h - 1.0f;
    *outU = clampf(ax / maxf(lx, 1.0f), 0.0f, 1.0f);
    *outV = clampf(ay / maxf(ly, 1.0f), 0.0f, 1.0f);
}

static inline const float* lensAt(const Meter* m, int x, int y) {
    const int w = m->l[L_LENS_W], h = m->l[L_LENS_H];
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    return m->lens + ((size_t)y * (size_t)w + (size_t)x) * 4u;
}

// Bilinear lens shading gains for all four CFA channels.
static void lensGains(const Meter* m, float u, float v, float gains[4]) {
    const int w = m->l[L_LENS_W], h = m->l[L_LENS_H];
    if (!m->l[L_LENS_ON] || w < 1 || h < 1) {
        gains[0] = gains[1] = gains[2] = gains[3] = 1.0f;
        return;
    }
    const float px = clampf(u, 0.0f, 1.0f) * (float)(w - 1 > 0 ? w - 1 : 0);
    const float py = clampf(v, 0.0f, 1.0f) * (float)(h - 1 > 0 ? h - 1 : 0);
    const int lx = (int)floorf(px), ly = (int)floorf(py);
    const int ux = lx + 1 < w - 1 ? lx + 1 : w - 1, uy = ly + 1 < h - 1 ? ly + 1 : h - 1;
    const float fx = fractf(px), fy = fractf(py);
    const float *a = lensAt(m, lx, ly), *b = lensAt(m, ux, ly), *c = lensAt(m, lx, uy), *d = lensAt(m, ux, uy);
    for (int i = 0; i < 4; ++i) gains[i] = mixf(mixf(a[i], b[i], fx), mixf(c[i], d[i], fx), fy);
}

// The lens shading gain of one CFA channel at a site, as lensGains() gives for the site's own position.
static inline float siteGain(const Meter* m, int x, int y, int level) {
    const int w = m->l[L_LENS_W], h = m->l[L_LENS_H];
    const float px = clampf(m->lensAx + (float)x * m->lensBx, 0.0f, 1.0f) * (float)(w - 1);
    const float py = clampf(m->lensAy + (float)y * m->lensBy, 0.0f, 1.0f) * (float)(h - 1);
    const int lx = (int)px, ly = (int)py;
    const int ux = lx + 1 < w - 1 ? lx + 1 : w - 1, uy = ly + 1 < h - 1 ? ly + 1 : h - 1;
    const float fx = px - (float)lx, fy = py - (float)ly;
    const float* lower = m->lens + (size_t)ly * (size_t)w * 4u + (size_t)level;
    const float* upper = m->lens + (size_t)uy * (size_t)w * 4u + (size_t)level;
    return mixf(mixf(lower[lx * 4], lower[ux * 4], fx), mixf(upper[lx * 4], upper[ux * 4], fx), fy);
}

static inline void matrixApply(const float* columns, const float in[3], float out[3]) {
    for (int r = 0; r < 3; ++r) out[r] = columns[r] * in[0] + columns[3 + r] * in[1] + columns[6 + r] * in[2];
}

static void dcpTable(const Meter* m, int start, int ix, int iy, int iz, const int dims[3], float out[3]) {
    const long index = (long)start + ((long)iz * dims[0] + ix) * dims[1] + iy;
    if (index < 0 || (index + 1) * 4 > m->lensValues) {
        out[0] = out[1] = out[2] = 0.0f;
        return;
    }
    const float* value = m->lens + index * 4;
    out[0] = value[0];
    out[1] = value[1];
    out[2] = value[2];
}

static void dcpSample(const Meter* m, int start, const float hsv[3], const int dims[3], float out[3]) {
    const float px = fractf(hsv[0]) * (float)dims[0];
    const float py = clampf(hsv[1], 0.0f, 1.0f) * (float)(dims[1] - 1);
    const float pz = clampf(hsv[2], 0.0f, 1.0f) * (float)(dims[2] - 1);
    const int lx = (int)floorf(px), ly = (int)floorf(py), lz = (int)floorf(pz);
    const int hx = (lx + 1) % dims[0];
    const int hy = ly + 1 < dims[1] - 1 ? ly + 1 : dims[1] - 1, hz = lz + 1 < dims[2] - 1 ? lz + 1 : dims[2] - 1;
    const float fx = fractf(px), fy = fractf(py), fz = fractf(pz);
    float c[8][3];
    dcpTable(m, start, lx, ly, lz, dims, c[0]);
    dcpTable(m, start, hx, ly, lz, dims, c[1]);
    dcpTable(m, start, lx, hy, lz, dims, c[2]);
    dcpTable(m, start, hx, hy, lz, dims, c[3]);
    dcpTable(m, start, lx, ly, hz, dims, c[4]);
    dcpTable(m, start, hx, ly, hz, dims, c[5]);
    dcpTable(m, start, lx, hy, hz, dims, c[6]);
    dcpTable(m, start, hx, hy, hz, dims, c[7]);
    for (int i = 0; i < 3; ++i) {
        const float a = mixf(mixf(c[0][i], c[1][i], fx), mixf(c[2][i], c[3][i], fx), fy);
        const float b = mixf(mixf(c[4][i], c[5][i], fx), mixf(c[6][i], c[7][i], fx), fy);
        out[i] = mixf(a, b, fz);
    }
}

static void dcpCalibration(const Meter* m, float working[3]) {
    const int base = m->l[L_DCP_BASE];
    if (base == 0 || (base + 2) * 4 > m->lensValues) return;
    static const float toProPhoto[9] = {0.529337205f, 0.098361944f, 0.016873187f, 0.330188454f, 0.873425969f,
                                        0.117644399f, 0.140581572f, 0.028168661f, 0.865354738f};
    static const float fromProPhoto[9] = {2.034149267f, -0.228802244f, -0.008557507f, -0.727666256f, 1.231806991f,
                                          -0.153274881f, -0.306771900f, -0.002927093f, 1.161975004f};
    const float* header = m->lens + (size_t)base * 4;
    const int dims[3] = {(int)header[0], (int)header[1], (int)header[2]};
    if (dims[0] < 1 || dims[1] < 1 || dims[2] < 1) return;
    const int mapX = (int)m->lens[(size_t)(base + 1) * 4] + base, mapY = (int)m->lens[(size_t)(base + 1) * 4 + 1] + base;
    float rgb[3];
    matrixApply(toProPhoto, working, rgb);
    for (int i = 0; i < 3; ++i) rgb[i] = maxf(rgb[i], 0.0f);
    const float value = maxf(rgb[0], maxf(rgb[1], rgb[2])), low = minf(rgb[0], minf(rgb[1], rgb[2]));
    const float delta = value - low;
    float hue = 0.0f;
    if (delta > 0.0000001f) {
        if (value == rgb[0]) hue = (rgb[1] - rgb[2]) / delta;
        else if (value == rgb[1]) hue = 2.0f + (rgb[2] - rgb[0]) / delta;
        else hue = 4.0f + (rgb[0] - rgb[1]) / delta;
    }
    float hsv[3] = {fractf(hue / 6.0f), value > 0.0f ? delta / value : 0.0f, value};
    const int encoded = header[3] > 0.5f && dims[2] > 1;
    if (encoded) hsv[2] = hsv[2] <= 0.0031308f ? hsv[2] * 12.92f : 1.055f * powf(hsv[2], 1.0f / 2.4f) - 0.055f;
    float adjustment[3];
    dcpSample(m, mapX, hsv, dims, adjustment);
    if (mapY != mapX) {
        float second[3];
        dcpSample(m, mapY, hsv, dims, second);
        for (int i = 0; i < 3; ++i) adjustment[i] = mixf(second[i], adjustment[i], m->v[V_DCP_BLEND]);
    }
    hsv[0] = fractf(hsv[0] + adjustment[0] / 360.0f);
    hsv[1] = clampf(hsv[1] * adjustment[1], 0.0f, 1.0f);
    hsv[2] *= adjustment[2];
    if (encoded) hsv[2] = hsv[2] <= 0.04045f ? hsv[2] / 12.92f : powf((hsv[2] + 0.055f) / 1.055f, 2.4f);
    float back[3];
    for (int i = 0; i < 3; ++i) {
        const float offset = i == 0 ? 0.0f : i == 1 ? 2.0f / 3.0f : 1.0f / 3.0f;
        const float ramp = clampf(fabsf(fractf(hsv[0] + offset) * 6.0f - 3.0f) - 1.0f, 0.0f, 1.0f);
        back[i] = hsv[2] * mixf(1.0f, ramp, hsv[1]);
    }
    matrixApply(fromProPhoto, back, working);
}

static inline float luma709(const float c[3]) { return c[0] * 0.2126f + c[1] * 0.7152f + c[2] * 0.0722f; }

// Camera RGB to the working space the meter reads, with clipped highlights neutralised.
static void colorProcess(const Meter* m, const float raw[3], float u, float v, float working[3]) {
    float shading[4];
    lensGains(m, u, v, shading);
    const float* wb = m->v + V_WB;
    const float channelWhite[3] = {wb[0] * shading[0], wb[1] * 0.5f * (shading[1] + shading[2]), wb[2] * shading[3]};
    float channelClipping[3], clipping = 0.0f;
    for (int i = 0; i < 3; ++i) {
        channelClipping[i] = smooth(0.8f, 1.0f, raw[i] / maxf(channelWhite[i], 0.000001f));
        clipping += channelClipping[i] * (1.0f / 3.0f);
    }
    matrixApply(m->v + V_MATRIX, raw, working);
    dcpCalibration(m, working);
    const float lum = luma709(working);
    if (clipping > 0.0f && clipping < 1.0f) {
        const float peak = maxf(raw[0], maxf(raw[1], raw[2]));
        float neutralRaw[3];
        int below = 0;
        for (int i = 0; i < 3; ++i) {
            neutralRaw[i] = mixf(peak, minf(peak, channelWhite[i]), channelClipping[i]);
            below |= neutralRaw[i] < peak;
        }
        if (below) {
            const float scale = peak / maxf(peak, 0.000001f);
            float scaled[3] = {neutralRaw[0] * scale, neutralRaw[1] * scale, neutralRaw[2] * scale}, neutral[3];
            matrixApply(m->v + V_MATRIX, scaled, neutral);
            dcpCalibration(m, neutral);
            const float neutralLum = luma709(neutral);
            float cast[3], dot = 0.0f, castDot = 0.0f;
            for (int i = 0; i < 3; ++i) {
                cast[i] = neutral[i] - neutralLum;
                dot += (working[i] - lum) * cast[i];
                castDot += cast[i] * cast[i];
            }
            float correction = clampf(dot / maxf(castDot, 0.00000001f), 0.0f, 1.0f);
            for (int i = 0; i < 3; ++i) {
                const float limit = cast[i] > 0.000001f ? maxf(working[i], 0.0f) / maxf(cast[i], 0.000001f) : 1.0f;
                correction = minf(correction, limit);
            }
            for (int i = 0; i < 3; ++i) working[i] -= cast[i] * correction;
        }
    }
    for (int i = 0; i < 3; ++i) working[i] = mixf(working[i], lum, clipping);
}

static void sourceUv(const Meter* m, int ox, int oy, float* u, float* v) {
    float x = ((float)ox + 0.5f) / (float)m->l[L_GEOMETRY_W], y = ((float)oy + 0.5f) / (float)m->l[L_GEOMETRY_H];
    if (m->l[L_MIRROR]) x = 1.0f - x;
    float sx, sy;
    switch (m->l[L_ROTATION]) {
        case 1: sx = y; sy = 1.0f - x; break;
        case 2: sx = 1.0f - x; sy = 1.0f - y; break;
        case 3: sx = 1.0f - y; sy = x; break;
        default: sx = x; sy = y; break;
    }
    const float* crop = m->v + V_CROP;
    *u = crop[0] + sx * crop[2];
    *v = crop[1] + sy * crop[3];
}

static inline int previewSized(const Meter* m) {
    return m->l[L_SOURCE] == SOURCE_RAW && m->l[L_REMOSAIC] == REMOSAIC_PREVIEW;
}

// Keeps a demosaic site inside the readable area on its own CFA parity.
static inline void clampSite(const Meter* m, int* x, int* y) {
    if (!previewSized(m)) {
        clampToParity(m, x, y);
        return;
    }
    const int maxX = m->l[L_REMOSAIC_W] - 1 - (((m->l[L_REMOSAIC_W] - 1) & 1) ^ (*x & 1));
    const int maxY = m->l[L_REMOSAIC_H] - 1 - (((m->l[L_REMOSAIC_H] - 1) & 1) ^ (*y & 1));
    *x = clampi(*x, *x & 1, maxX);
    *y = clampi(*y, *y & 1, maxY);
}

// The RAW-frame position of a site, for lens shading.
static inline void siteUv(const Meter* m, int x, int y, float* u, float* v) {
    if (previewSized(m)) {
        const float* crop = m->v + V_CROP;
        *u = crop[0] + ((float)x + 0.5f) / (float)m->l[L_REMOSAIC_W] * crop[2];
        *v = crop[1] + ((float)y + 0.5f) / (float)m->l[L_REMOSAIC_H] * crop[3];
        return;
    }
    *u = ((float)x + 0.5f) / (float)m->l[L_RAW_W];
    *v = ((float)y + 0.5f) / (float)m->l[L_RAW_H];
}

static const int kOffsets[9][2] = {{0, 0}, {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};

// The sensor site along one axis under the centre of an output pixel, from the crop in eighths of a site. Whole
// numbers, as in the GPU meter, so both read the same site where the centre falls exactly between two.
static int sampleSite(int position, int size, int flipped, int cropOrigin, int cropSize, int limit) {
    const int centre = 2 * position + 1;
    const unsigned numerator = (unsigned)(flipped ? 2 * size - centre : centre);
    const int eighths = cropOrigin + (int)(numerator * (unsigned)cropSize / (2u * (unsigned)size));
    return clampi((eighths > 0 ? eighths : 0) >> 3, 0, limit - 1);
}

// A sample's output position, its centre site and its source position.
static void sampleCenter(const Meter* m, int sx, int sy, int* rx, int* ry, float* u, float* v) {
    int ox = (int)((unsigned)sx * (unsigned)m->l[L_OUT_W] / (unsigned)m->l[L_SAMPLES_W]);
    int oy = (int)((unsigned)sy * (unsigned)m->l[L_OUT_H] / (unsigned)m->l[L_SAMPLES_H]);
    sourceUv(m, ox, oy, u, v);
    if (previewSized(m)) {
        // The preview-size remosaic is stored in display orientation before rotation.
        const int w = m->l[L_GEOMETRY_W], h = m->l[L_GEOMETRY_H];
        if (m->l[L_MIRROR]) ox = w - 1 - ox;
        switch (m->l[L_ROTATION]) {
            case 1: *rx = oy; *ry = w - 1 - ox; break;
            case 2: *rx = w - 1 - ox; *ry = h - 1 - oy; break;
            case 3: *rx = h - 1 - oy; *ry = ox; break;
            default: *rx = ox; *ry = oy; break;
        }
        return;
    }
    const int turned = m->l[L_ROTATION] == 1 || m->l[L_ROTATION] == 3;
    *rx = turned ? m->rowSites[sy] : m->columnSites[sx];
    *ry = turned ? m->columnSites[sx] : m->rowSites[sy];
}

// The demosaic sites of a sample, clamped: five for a green centre, nine otherwise.
static int sampleSites(const Meter* m, int rx, int ry, int sites[9][2]) {
    const int count = cfaColor(m, rx, ry) == 1 ? 5 : 9;
    for (int i = 0; i < count; ++i) {
        sites[i][0] = rx + kOffsets[i][0];
        sites[i][1] = ry + kOffsets[i][1];
        clampSite(m, &sites[i][0], &sites[i][1]);
    }
    return count;
}

// The meter's demosaic from the sensor codes of a sample's sites, each with the lens shading of its own
// position as the GPU meter applies it.
static void meterDemosaic(const Meter* m, const uint16_t* values, int x, int y, float rgb[3]) {
    const int centerColor = cfaColor(m, x, y);
    const int green = centerColor == 1;
    float center = 0.0f, horizontal = 0.0f, vertical = 0.0f, diagonal = 0.0f;
    for (int i = 0; i < (green ? 5 : 9); ++i) {
        int sx = x + kOffsets[i][0], sy = y + kOffsets[i][1];
        const int level = cfaLevel(m, sx, sy);
        const int color = cfaColor(m, sx, sy);
        float gain = 1.0f;
        if (m->shaded) {
            clampSite(m, &sx, &sy);
            gain = siteGain(m, sx, sy, level);
        }
        const float value = maxf(((float)values[i] - m->v[V_BLACK + level]) * m->invRange[level], 0.0f) *
            gain * m->v[V_WB + color];
        if (i == 0) center = value;
        else if (i < 3) horizontal += value;
        else if (i < 5) vertical += value;
        else diagonal += value;
    }
    if (green) {
        const int redIsHorizontal = cfaColor(m, x + 1, y) == 0;
        rgb[0] = 0.5f * (redIsHorizontal ? horizontal : vertical);
        rgb[1] = center;
        rgb[2] = 0.5f * (redIsHorizontal ? vertical : horizontal);
        return;
    }
    const float axial = 0.25f * (horizontal + vertical);
    if (centerColor == 0) {
        rgb[0] = center;
        rgb[1] = axial;
        rgb[2] = 0.25f * diagonal;
    } else {
        rgb[0] = 0.25f * diagonal;
        rgb[1] = axial;
        rgb[2] = center;
    }
}

// ---- Processed camera stream, as the GPU's ISP meter ----

static inline float ispByte(const Meter* m, int offset) { return (float)m->source[offset] / 255.0f; }

// Y, Cb and Cr at a pixel, with chroma from the half-size planes.
static void ispPlaneSample(const Meter* m, int x, int y, float out[3]) {
    const int* p = m->l + L_ISP_PLANES;
    const int w = m->l[L_ISP_W], h = m->l[L_ISP_H];
    const int fx = clampi(x, 0, w - 1), fy = clampi(y, 0, h - 1);
    const int cx = clampi(x >> 1, 0, (w >> 1) - 1), cy = clampi(y >> 1, 0, (h >> 1) - 1);
    out[1] = ispByte(m, p[0] + fy * p[1] + fx * p[2]);
    out[2] = ispByte(m, p[3] + cy * p[4] + cx * p[5]);
    out[0] = ispByte(m, p[6] + cy * p[7] + cx * p[8]);
}

static float ispLuminance(const Meter* m, float u, float v) {
    const float px = u * (float)m->l[L_ISP_W] - 0.5f, py = v * (float)m->l[L_ISP_H] - 0.5f;
    const int x = (int)floorf(px), y = (int)floorf(py);
    const float fx = px - (float)x, fy = py - (float)y;
    float a[3], b[3], c[3], d[3], s[3];
    ispPlaneSample(m, x, y, a);
    ispPlaneSample(m, x + 1, y, b);
    ispPlaneSample(m, x, y + 1, c);
    ispPlaneSample(m, x + 1, y + 1, d);
    for (int i = 0; i < 3; ++i) s[i] = mixf(mixf(a[i], b[i], fx), mixf(c[i], d[i], fx), fy);
    const int flags = m->l[L_ISP_FLAGS];
    float yv = s[1], cb = s[2], cr = s[0], rgb[3];
    // Models as Vulkan numbers them: 2 BT.709, 3 BT.601, 4 BT.2020. 0 keeps the camera's full-range matrix.
    const int model = m->l[L_ISP_MODEL] & 0xff;
    if ((flags & 2) && model >= 2 && model <= 4) {
        // The GPU sampler converts with the driver's model and range before the shader sees RGB.
        if (m->l[L_ISP_MODEL] & 0x100) {
            yv = (yv * 255.0f - 16.0f) / 219.0f;
            cb = (cb * 255.0f - 128.0f) / 224.0f;
            cr = (cr * 255.0f - 128.0f) / 224.0f;
        } else {
            cb -= 128.0f / 255.0f;
            cr -= 128.0f / 255.0f;
        }
        static const float k[3][4] = {{1.5748f, 0.187324f, 0.468124f, 1.8556f},
                                      {1.402f, 0.344136f, 0.714136f, 1.772f},
                                      {1.4746f, 0.164553f, 0.571353f, 1.8814f}};
        const float* q = k[model - 2];
        rgb[0] = yv + q[0] * cr;
        rgb[1] = yv - q[1] * cb - q[2] * cr;
        rgb[2] = yv + q[3] * cb;
    } else if (flags & 2) {
        rgb[0] = s[0];
        rgb[1] = s[1];
        rgb[2] = s[2];
    } else {
        if (flags & 1) {
            cb -= 0.5f;
            cr -= 0.5f;
        } else {
            yv = (yv * 255.0f - 16.0f) / 219.0f;
            cb = (cb * 255.0f - 128.0f) / 224.0f;
            cr = (cr * 255.0f - 128.0f) / 224.0f;
        }
        rgb[0] = yv + 1.402f * cr;
        rgb[1] = yv - 0.344136f * cb - 0.714136f * cr;
        rgb[2] = yv + 1.772f * cb;
    }
    // Undo the tone curve the camera applied, sampled at 8-bit codes.
    float lum = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float position = clampf(rgb[i], 0.0f, 1.0f) * 255.0f;
        const int lower = (int)position < 254 ? (int)position : 254;
        const float fraction = position - (float)lower;
        const float linear = maxf(mixf(m->lens[lower * 4 + i], m->lens[(lower + 1) * 4 + i], fraction), 0.0f);
        lum += m->v[V_LUMA + i] * (linear * m->v[V_ISP_EXPOSURE]);
    }
    return lum;
}

// ---- Work split across DSP threads, one sample row or RAW row at a time ----

static void markRows(Meter* m, int sy) {
    const int radius = m->rowRadius, height = m->l[L_SRC_H];
    for (int sx = 0; sx < m->l[L_SAMPLES_W]; ++sx) {
        int rx, ry, sites[9][2];
        float u, v;
        sampleCenter(m, sx, sy, &rx, &ry, &u, &v);
        const int count = sampleSites(m, rx, ry, sites);
        for (int i = 0; i < count; ++i) {
            int ax, ay;
            siteAnchor(m, sites[i][0], sites[i][1], &ax, &ay);
            const int first = ay - radius > 0 ? ay - radius : 0, last = ay + radius < height - 1 ? ay + radius : height - 1;
            // Every thread marks the same rows when the view is rotated; reading first avoids fighting over them.
            for (int y = first; y <= last; ++y)
                if (!rowNeeded[y]) rowNeeded[y] = 1;
        }
    }
}

static void gatherCells(Meter* m, int sy) {
    for (int sx = 0; sx < m->l[L_SAMPLES_W]; ++sx) {
        int rx, ry, sites[9][2];
        float u, v;
        sampleCenter(m, sx, sy, &rx, &ry, &u, &v);
        const size_t index = (size_t)sy * m->l[L_SAMPLES_W] + sx;
        const int count = sampleSites(m, rx, ry, sites);
        uint16_t* values = m->values + index * 9;
        for (int i = 0; i < count; ++i) {
            const int value = cellInteger(m, sites[i][0], sites[i][1]);
            values[i] = (uint16_t)(value < 65535 ? value : 65535);
        }
        m->sites[index * 2] = (int16_t)rx;
        m->sites[index * 2 + 1] = (int16_t)ry;
    }
}

static void meterIsp(Meter* m, int sy) {
    for (int sx = 0; sx < m->l[L_SAMPLES_W]; ++sx) {
        int rx, ry;
        float u, v;
        sampleCenter(m, sx, sy, &rx, &ry, &u, &v);
        m->luminance[(size_t)sy * m->l[L_SAMPLES_W] + sx] = ispLuminance(m, u, v);
    }
}

static void meterRow(Meter* m, int sy) {
    const int samplesW = m->l[L_SAMPLES_W];
    const float* luma = m->v + V_LUMA;
    for (int sx = 0; sx < samplesW; ++sx) {
        const size_t index = (size_t)sy * samplesW + sx;
        int rx, ry;
        float u, v, lu, lv, raw[3], working[3];
        sampleCenter(m, sx, sy, &rx, &ry, &u, &v);
        uint16_t* values = m->values + index * 9;
        if (m->l[L_SOURCE] == SOURCE_RAW) {
            int sites[9][2];
            const int count = sampleSites(m, rx, ry, sites);
            for (int i = 0; i < count; ++i) {
                const int value = siteValue(m, sites[i][0], sites[i][1]);
                values[i] = (uint16_t)clampi(value, 0, 65535);
            }
        } else {
            rx = m->sites[index * 2];
            ry = m->sites[index * 2 + 1];
        }
        lensUv(m, u, v, &lu, &lv);
        meterDemosaic(m, values, rx, ry, raw);
        colorProcess(m, raw, lu, lv, working);
        m->luminance[index] = luma[0] * working[0] + luma[1] * working[1] + luma[2] * working[2];
    }
}

static inline void prefetchSpan(const uint8_t* address, int bytes) {
    int lines = (bytes + 127) / 128;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

// Copies one needed RAW row with vector loads, fetching the next needed row in the background.
static void copyRow(Meter* m, int index) {
    const int y = rowList[index];
    const size_t stride = (size_t)m->l[L_SRC_STRIDE];
    if (index + 1 < m->count) prefetchSpan(m->source + (size_t)rowList[index + 1] * stride, m->rowBytes);
    const uint8_t* from = m->source + (size_t)y * stride;
    uint8_t* to = rowCopy + rowOffsets[y];
    int done = 0;
    for (; done + 128 <= m->rowBytes; done += 128)
        *(HVX_UVector*)(to + done) = *(const HVX_UVector*)(from + done);
    if (done < m->rowBytes) memcpy(to + done, from + done, (size_t)(m->rowBytes - done));
}

static void meterRows(Meter* m) {
    for (;;) {
        const int row = __atomic_fetch_add(&m->nextRow, 1, __ATOMIC_RELAXED);
        if (row >= m->count) break;
        switch (m->stage) {
            case STAGE_CELLS: gatherCells(m, row); break;
            case STAGE_MARK: markRows(m, row); break;
            case STAGE_COPY: copyRow(m, row); break;
            case STAGE_ISP: meterIsp(m, row); break;
            default: meterRow(m, row); break;
        }
    }
}

static void meterWorker(void* argument) {
    MeterWorker* worker = (MeterWorker*)argument;
    meterRows(worker->meter);
    __atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// Runs one stage on every hardware thread at the calling thread's priority.
static void runStage(Meter* m, int stage, int count, int workerCount) {
    m->stage = stage;
    m->count = count;
    m->nextRow = 0;
    MeterWorker workers[METER_WORKERS];
    qurt_thread_t threads[METER_WORKERS];
    // The host makes one meter call at a time, so the worker stacks are reused between calls.
    static void* stacks[METER_WORKERS];
    const unsigned short priority = (unsigned short)qurt_thread_get_priority(qurt_thread_get_id());
    int started = 0;
    for (int i = 1; i < workerCount; ++i) {
        workers[i].meter = m;
        workers[i].done = 0;
        if (!stacks[i]) stacks[i] = malloc(METER_STACK);
        if (!stacks[i]) break;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, stacks[i]);
        qurt_thread_attr_set_stack_size(&attributes, METER_STACK);
        qurt_thread_attr_set_priority(&attributes, priority);
        if (qurt_thread_create(&threads[i], &attributes, meterWorker, &workers[i]) != QURT_EOK) break;
        started = i;
    }
    meterRows(m);
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&workers[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(threads[i], &status);
    }
}

// Copies the RAW rows the samples read, so the second call no longer needs the camera frame.
static int markedLayout[L_COUNT];
static float markedValues[V_COUNT];
static int markedRows = -1;

static int copyRows(Meter* m, int workerCount) {
    const int height = m->l[L_SRC_H];
    // The rows depend only on the layout and framing, not on the picture, so they are found again only after a change.
    if (markedRows < 0 || memcmp(markedLayout, m->l, sizeof(markedLayout)) != 0 ||
        memcmp(markedValues + V_CROP, m->v + V_CROP, 4 * sizeof(float)) != 0) {
        memset(rowNeeded, 0, (size_t)height);
        runStage(m, STAGE_MARK, m->l[L_SAMPLES_H], workerCount);
        markedRows = 0;
        for (int y = 0; y < height; ++y) {
            rowOffsets[y] = -1;
            if (rowNeeded[y]) rowList[markedRows++] = y;
        }
        memcpy(markedLayout, m->l, sizeof(markedLayout));
        memcpy(markedValues, m->v, sizeof(markedValues));
    }
    const int rows = markedRows;
    const size_t bytes = (size_t)rows * (size_t)m->rowBytes;
    if (bytes > rowCopyCapacity) {
        free(rowCopy);
        rowCopyCapacity = 0;
        rowCopy = malloc(bytes);
        if (!rowCopy) {
            markedRows = -1;
            return AEE_ENOMEMORY;
        }
        rowCopyCapacity = bytes;
    }
    for (int i = 0; i < rows; ++i) rowOffsets[rowList[i]] = i * m->rowBytes;
    runStage(m, STAGE_COPY, rows, workerCount);
    return AEE_SUCCESS;
}
// Total order matching the GPU's ordered float keys.
static inline uint32_t floatKey(float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    return (bits & 0x80000000u) ? ~bits : bits ^ 0x80000000u;
}

// Places the key of the given rank at that position, with no larger keys before it.
static uint32_t selectKey(uint32_t* keys, long count, long rank) {
    long lo = 0, hi = count - 1;
    while (hi > lo) {
        const uint32_t pivot = keys[lo + (hi - lo) / 2];
        long i = lo, j = hi;
        while (i <= j) {
            while (keys[i] < pivot) ++i;
            while (keys[j] > pivot) --j;
            if (i <= j) {
                const uint32_t swap = keys[i];
                keys[i++] = keys[j];
                keys[j--] = swap;
            }
        }
        if (rank <= j) hi = j;
        else if (rank >= i) lo = i;
        else break;
    }
    return keys[rank];
}

static float keyFloat(uint32_t key) {
    const uint32_t bits = (key & 0x80000000u) ? key ^ 0x80000000u : ~key;
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

static uint32_t keyBuffer[METER_MAX_SAMPLES];

// The region's metered luminance: centre-weighted mean, or the exact median.
static float regionValue(const float* luminance, int stride, int originX, int originY, int width, int height,
                         int median) {
    const size_t count = (size_t)width * height;
    if (!median) {
        const float longest = (float)(width > height ? width : height);
        const float nx = (float)width / longest, ny = (float)height / longest;
        // exp(-(x*x + y*y) / 0.08) separates into a row and a column factor.
        static float columnWeight[256];
        for (int x = 0; x < width; ++x) {
            const float xf = ((float)x / (float)width - 0.5f) * nx;
            columnWeight[x] = expf(-(xf * xf) / 0.08f);
        }
        float weighted = 0.0f, weights = 0.0f;
        for (int y = 0; y < height; ++y) {
            const float yf = ((float)y / (float)height - 0.5f) * ny;
            const float rowWeight = expf(-(yf * yf) / 0.08f);
            const float* row = luminance + (size_t)(originY + y) * stride + originX;
            float rowSum = 0.0f, rowWeights = 0.0f;
            for (int x = 0; x < width; ++x) {
                rowSum += row[x] * columnWeight[x];
                rowWeights += columnWeight[x];
            }
            weighted += rowSum * rowWeight;
            weights += rowWeights * rowWeight;
        }
        return weighted / maxf(weights, 1.0e-30f);
    }
    size_t n = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) keyBuffer[n++] = floatKey(luminance[(size_t)(originY + y) * stride + originX + x]);
    const size_t rank = count / 2;
    const uint32_t upperKey = selectKey(keyBuffer, (long)count, (long)rank);
    const float upper = keyFloat(upperKey);
    if (count & 1) return upper;
    // After selection everything before the rank is no larger: the lower middle is their maximum.
    uint32_t lowerKey = 0;
    for (size_t i = 0; i < rank; ++i) lowerKey = keyBuffer[i] > lowerKey ? keyBuffer[i] : lowerKey;
    return 0.5f * (keyFloat(lowerKey) + upper);
}

static int rawRowBytes(int format, int width) {
    return format == 1 ? (width + 3) / 4 * 5 : format == 2 ? (width + 1) / 2 * 3 : width * 2;
}

// Checks the inputs the first call reads.
static int validSource(const int* l, int sourceLength) {
    switch (l[L_SOURCE]) {
        case SOURCE_CELLS:
            return l[L_CELL_W] >= 1 && l[L_CELL_H] >= 1 && l[L_CELL_STRIDE] >= l[L_CELL_W] &&
                (long long)l[L_CELL_STRIDE] * l[L_CELL_H] * 8 <= sourceLength;
        case SOURCE_RAW: {
            if (l[L_SRC_W] < 2 || l[L_SRC_H] < 2 || l[L_SRC_W] > 32767 || l[L_SRC_H] > METER_MAX_ROWS ||
                l[L_SRC_FORMAT] < 0 || l[L_SRC_FORMAT] > 2)
                return 0;
            const int rowBytes = rawRowBytes(l[L_SRC_FORMAT], l[L_SRC_W]);
            return l[L_SRC_STRIDE] >= rowBytes &&
                (long long)l[L_SRC_STRIDE] * (l[L_SRC_H] - 1) + rowBytes <= sourceLength;
        }
        case SOURCE_ISP: {
            const int w = l[L_ISP_W], h = l[L_ISP_H];
            if (w < 2 || h < 2 || w > 16384 || h > 16384) return 0;
            for (int i = 0; i < 3; ++i) {
                const int* p = l + L_ISP_PLANES + i * 3;
                const long long pw = i == 0 ? w : w / 2, ph = i == 0 ? h : h / 2;
                if (p[0] < 0 || p[1] <= 0 || p[2] <= 0 || p[0] + (ph - 1) * p[1] + (pw - 1) * p[2] + 1 > sourceLength)
                    return 0;
            }
            return 1;
        }
        default:
            return 0;
    }
}

int unspektra_dsp_meter(remote_handle64 handle, const uint8_t* source, int sourceLength, const int* layout,
                        int layoutLength, const float* values, int valuesLength, const float* lens, int lensLength,
                        float* result, int resultLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength != L_COUNT || valuesLength != V_COUNT || resultLength < 2) return AEE_EBADPARM;
    const int samplesW = layout[L_SAMPLES_W], samplesH = layout[L_SAMPLES_H];
    const int gather = layout[L_PHASE] == 0, kind = layout[L_SOURCE];
    const int block = layout[L_BLOCK] > 1 ? layout[L_BLOCK] : 1;
    const int remosaic = kind == SOURCE_RAW ? layout[L_REMOSAIC] : REMOSAIC_NONE;
    if (samplesW < 1 || samplesH < 1 || samplesW * samplesH > METER_MAX_SAMPLES || layout[L_RAW_W] < 2 ||
        layout[L_RAW_W] > 32767 || layout[L_RAW_H] > 32767 ||
        layout[L_RAW_H] < 2 || layout[L_OUT_W] < 1 || layout[L_OUT_H] < 1 || layout[L_GEOMETRY_W] < 1 ||
        layout[L_GEOMETRY_H] < 1 || layout[L_PARAMETER_W] < 1 || layout[L_PARAMETER_H] < 1 || layout[L_BOUND_W] < 2 ||
        layout[L_BOUND_H] < 2 || layout[L_BLOCK] > 4 || remosaic < 0 || remosaic > REMOSAIC_REDUCED ||
        (remosaic != REMOSAIC_NONE && block < 2) || layout[L_CELL_SITES] < 0 || layout[L_CELL_SITES] > 1 ||
        (layout[L_CELL_SITES] > 0 && remosaic != REMOSAIC_NONE) ||
        (remosaic == REMOSAIC_PREVIEW && (layout[L_REMOSAIC_W] < 2 || layout[L_REMOSAIC_H] < 2)) ||
        (kind == SOURCE_ISP ? lensLength < 256 * 4 :
            (long long)layout[L_LENS_W] * layout[L_LENS_H] * 4 > lensLength) ||
        (gather && !validSource(layout, sourceLength)))
        return AEE_EBADPARM;
    // The second call finishes what the first gathered.
    if (!gather && gatheredSource != kind) return AEE_EFAILED;
    Meter m;
    memset(&m, 0, sizeof(m));
    m.source = source;
    m.lens = lens;
    m.lensValues = lensLength;
    m.l = layout;
    m.v = values;
    m.luminance = lumBuffer;
    if (!gatheredValues) gatheredValues = malloc((size_t)METER_MAX_SAMPLES * 9 * sizeof(uint16_t));
    if (!gatheredSites) gatheredSites = malloc((size_t)METER_MAX_SAMPLES * 2 * sizeof(int16_t));
    if (!siteTables) siteTables = malloc((size_t)(METER_MAX_SAMPLES + 1) * sizeof(int16_t));
    if (!gatheredValues || !gatheredSites || !siteTables) return AEE_ENOMEMORY;
    m.values = gatheredValues;
    m.sites = gatheredSites;
    {
        // A turned view runs its columns along the sensor rows. Mirroring flips the columns, a half turn both.
        const int rotation = layout[L_ROTATION], turned = rotation == 1 || rotation == 3;
        const int columnFlipped = (layout[L_MIRROR] != 0) != (rotation == 1 || rotation == 2);
        const int rowFlipped = rotation == 2 || rotation == 3;
        const int* crop = layout + L_SITE_CROP;
        int16_t* columns = siteTables;
        int16_t* rows = siteTables + samplesW;
        for (int sx = 0; sx < samplesW; ++sx)
            columns[sx] = (int16_t)sampleSite((int)((unsigned)sx * (unsigned)layout[L_OUT_W] / (unsigned)samplesW),
                layout[L_GEOMETRY_W], columnFlipped, crop[turned], crop[2 + turned],
                layout[turned ? L_RAW_H : L_RAW_W]);
        for (int sy = 0; sy < samplesH; ++sy)
            rows[sy] = (int16_t)sampleSite((int)((unsigned)sy * (unsigned)layout[L_OUT_H] / (unsigned)samplesH),
                layout[L_GEOMETRY_H], rowFlipped, crop[!turned], crop[2 + !turned],
                layout[turned ? L_RAW_W : L_RAW_H]);
        m.columnSites = columns;
        m.rowSites = rows;
    }
    for (int i = 0; i < 4; ++i) m.invRange[i] = 1.0f / maxf(values[V_WHITE + i] - values[V_BLACK + i], 1.0f);
    m.shaded = layout[L_LENS_ON] && layout[L_LENS_W] >= 1 && layout[L_LENS_H] >= 1;
    if (m.shaded) {
        // siteUv() followed by lensUv(), which are both linear in the site before the clamp.
        const int sized = layout[L_SOURCE] == SOURCE_RAW && layout[L_REMOSAIC] == REMOSAIC_PREVIEW;
        const float* crop = values + V_CROP;
        const float* calibration = values + V_CALIBRATION;
        const float w = (float)layout[L_RAW_W], h = (float)layout[L_RAW_H];
        const float stepX = sized ? crop[2] / (float)layout[L_REMOSAIC_W] : 1.0f / w;
        const float stepY = sized ? crop[3] / (float)layout[L_REMOSAIC_H] : 1.0f / h;
        const float firstX = (sized ? crop[0] : 0.0f) + 0.5f * stepX;
        const float firstY = (sized ? crop[1] : 0.0f) + 0.5f * stepY;
        const float spanX = maxf(calibration[2] * w - 1.0f, 1.0f), spanY = maxf(calibration[3] * h - 1.0f, 1.0f);
        m.lensAx = ((firstX - calibration[0]) * w - 0.5f) / spanX;
        m.lensBx = stepX * w / spanX;
        m.lensAy = ((firstY - calibration[1]) * h - 0.5f) / spanY;
        m.lensBy = stepY * h / spanY;
    }
    if (layout[L_FULL_CELLS]) {
        m.cellStep = 2;
    } else {
        const int rotated = layout[L_ROTATION] & 1;
        const float outW = (float)(rotated ? layout[L_PARAMETER_H] : layout[L_PARAMETER_W]);
        const float outH = (float)(rotated ? layout[L_PARAMETER_W] : layout[L_PARAMETER_H]);
        const float fx = values[V_CROP + 2] * (float)layout[L_RAW_W] / outW;
        const float fy = values[V_CROP + 3] * (float)layout[L_RAW_H] / outH;
        const int step = (int)ceilf(maxf(fx, fy) * 0.5f) * 2;
        m.cellStep = step > 2 ? step : 2;
    }
    m.cellShift = -1;
    for (int shift = 1; shift < 16; ++shift)
        if (m.cellStep == 1 << shift) m.cellShift = shift;
    m.block = block;
    if (kind == SOURCE_RAW) {
        m.rowBytes = rawRowBytes(layout[L_SRC_FORMAT], layout[L_SRC_W]);
        const float* crop = values + V_CROP;
        m.cropX = (int)mosaicRoundEven(crop[0] * (float)layout[L_SRC_W]);
        m.cropY = (int)mosaicRoundEven(crop[1] * (float)layout[L_SRC_H]);
        m.cropW = (int)mosaicRoundEven(crop[2] * (float)layout[L_SRC_W]);
        m.cropH = (int)mosaicRoundEven(crop[3] * (float)layout[L_SRC_H]);
        Mosaic* mosaic = &m.mosaic;
        mosaic->width = layout[L_SRC_W];
        mosaic->height = layout[L_SRC_H];
        mosaic->cfa = layout[L_CFA];
        mosaic->block = block;
        mosaic->blockCfa = layout[L_BLOCK_CFA];
        mosaic->phaseX = layout[L_BLOCK_PX];
        mosaic->phaseY = layout[L_BLOCK_PY];
        mosaic->identity = layout[L_IDENTITY_LEVELS];
        MosaicHot* hot = &m.hot;
        hot->block = block;
        hot->cfa = layout[L_CFA];
        hot->blockCfa = layout[L_BLOCK_CFA];
        hot->phaseX = layout[L_BLOCK_PX];
        hot->phaseY = layout[L_BLOCK_PY];
        hot->boundX = layout[L_BOUND_X];
        hot->boundY = layout[L_BOUND_Y];
        hot->boundWidth = layout[L_BOUND_W];
        hot->boundHeight = layout[L_BOUND_H];
        for (int i = 0; i < 4; ++i) {
            mosaic->black[i] = hot->black[i] = values[V_BLACK + i];
            mosaic->white[i] = hot->white[i] = values[V_WHITE + i];
        }
        hot->noiseScale = values[V_NOISE_S];
        hot->noiseOffset = values[V_NOISE_O];
        // The callbacks read this call's meter; m stays in place until the call returns.
        mosaic->read = readSensor;
        mosaic->context = &m;
        hot->read = readRaw;
        hot->context = &m;
        // How far from its anchor a site reads: the remosaic's reach, and hot pixel removal one colour period
        // further.
        m.rowRadius = layout[L_MOSAIC_OUTPUT] ? 0 :
            (remosaic == REMOSAIC_FULL || remosaic == REMOSAIC_PREVIEW ? mosaicReach(mosaic) : 0) +
            (layout[L_HOT] ? 2 * block : 0);
    }

    const qurt_thread_t self = qurt_thread_get_id();
    const int callerPriority = qurt_thread_get_priority(self);
    const int lowered = callerPriority + METER_PRIORITY_DROP < 254 ? callerPriority + METER_PRIORITY_DROP : 254;
    qurt_sysenv_max_hthreads_t hardware;
    int workerCount = 4;
    if (qurt_sysenv_get_max_hw_threads(&hardware) == QURT_EOK && hardware.max_hthreads > 0)
        workerCount = hardware.max_hthreads < METER_WORKERS ? (int)hardware.max_hthreads : METER_WORKERS;

    if (gather) {
        // Reading the frame runs at the caller's priority so the caller can release it quickly.
        gatheredSource = -1;
        int error = AEE_SUCCESS;
        if (kind == SOURCE_CELLS) runStage(&m, STAGE_CELLS, samplesH, workerCount);
        else if (kind == SOURCE_RAW) error = copyRows(&m, workerCount);
        else runStage(&m, STAGE_ISP, samplesH, workerCount);
        if (error == AEE_SUCCESS) gatheredSource = kind;
        result[0] = result[1] = 0.0f;
        *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
        return error;
    }

    gatheredSource = -1;
    qurt_thread_set_priority(self, (unsigned short)lowered);
    // A processed stream was metered in full by the first call.
    if (kind != SOURCE_ISP) runStage(&m, STAGE_METER, samplesH, workerCount);

    const int median = layout[L_METHOD] == 1;
    float metered = regionValue(m.luminance, samplesW, 0, 0, samplesW, samplesH, median);
    if (layout[L_TAP]) {
        int tapW = (int)((float)samplesW * 0.12f), tapH = (int)((float)samplesH * 0.12f);
        tapW = tapW > 1 ? tapW : 1;
        tapH = tapH > 1 ? tapH : 1;
        int cx = (int)((unsigned)layout[L_TAP_X] * (unsigned)samplesW / (unsigned)layout[L_OUT_W]);
        int cy = (int)((unsigned)layout[L_TAP_Y] * (unsigned)samplesH / (unsigned)layout[L_OUT_H]);
        cx = cx < samplesW - 1 ? cx : samplesW - 1;
        cy = cy < samplesH - 1 ? cy : samplesH - 1;
        const int ox = clampi(cx - tapW / 2, 0, samplesW - tapW), oy = clampi(cy - tapH / 2, 0, samplesH - tapH);
        const float tapped = regionValue(m.luminance, samplesW, ox, oy, tapW, tapH, median);
        if (metered > 0.0f && tapped >= 0.0f)
            metered = clampf(0.5f * (metered + tapped), 0.5f * metered, 2.0f * metered);
    }
    qurt_thread_set_priority(self, (unsigned short)callerPriority);
    const float exposure = metered / 0.184f;
    const float ev = exposure > 0.0f ? -log2f(exposure) : 0.0f;
    result[0] = ev == ev && fabsf(ev) <= 3.0e38f ? ev : 0.0f;
    result[1] = metered;
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}
