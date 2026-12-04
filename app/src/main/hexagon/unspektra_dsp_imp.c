#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#include "AEEStdErr.h"
#include "HAP_perf.h"
#include "HAP_power.h"
#include "qurt.h"
#include "unspektra_dsp.h"

#define WORKERS 4
#define WORKER_STACK (16 * 1024)

typedef struct {
    uint16_t* table;
    int codes;
    // Worker stacks live as long as the session, so a worker that is still exiting never loses its stack.
    void* stacks[4];
} Context;

typedef struct {
    const uint8_t* raw;
    const uint16_t* table;
    uint16_t* output;
    int codes, width, height, stride, format, cfa, step, hot;
    int bounds[4];
    int outputWidth, outputHeight, outputStride;
    float black[4], white[4], inverseRange[4], noiseScale, noiseOffset;
} Cells;

// Byte positions of one sample within its packed row, computed once per frame for every cell column.
typedef struct {
    uint32_t first, low;
    uint32_t shift;
} Site;

typedef struct {
    const Cells* cells;
    const Site* sites;
    int firstRow, endRow;
    int done;
} Band;

static void vote(void* context, int enabled) {
    HAP_power_request_t request;
    memset(&request, 0, sizeof(request));
    request.type = HAP_power_set_HVX;
    request.hvx.power_up = enabled;
    HAP_power_set(context, &request);

    memset(&request, 0, sizeof(request));
    request.type = HAP_power_set_DCVS_v2;
    request.dcvs_v2.dcvs_enable = enabled ? FALSE : TRUE;
    request.dcvs_v2.dcvs_option = HAP_DCVS_V2_PERFORMANCE_MODE;
    request.dcvs_v2.set_latency = enabled ? TRUE : FALSE;
    request.dcvs_v2.latency = 100;
    request.dcvs_v2.set_dcvs_params = enabled ? TRUE : FALSE;
    request.dcvs_v2.dcvs_params.target_corner = HAP_DCVS_VCORNER_NOM;
    request.dcvs_v2.dcvs_params.min_corner = HAP_DCVS_VCORNER_SVS;
    request.dcvs_v2.dcvs_params.max_corner = HAP_DCVS_VCORNER_TURBO;
    HAP_power_set(context, &request);
}

int unspektra_dsp_open(const char* uri, remote_handle64* handle) {
    Context* context = calloc(1, sizeof(Context));
    if (!context) return AEE_ENOMEMORY;
    vote(context, 1);
    *handle = (remote_handle64)context;
    return AEE_SUCCESS;
}

int unspektra_dsp_close(remote_handle64 handle) {
    Context* context = (Context*)handle;
    vote(context, 0);
    free(context->table);
    for (int i = 0; i < WORKERS; ++i) free(context->stacks[i]);
    free(context);
    return AEE_SUCCESS;
}

int unspektra_dsp_ping(remote_handle64 handle, int value, int* result) {
    *result = value * 3 + 1;
    return AEE_SUCCESS;
}

int unspektra_dsp_double16(remote_handle64 handle, const uint16_t* input, int inputLength,
                           uint16_t* output, int outputLength) {
    if (inputLength != outputLength) return AEE_EBADPARM;
    int index = 0;
    for (; index + 64 <= inputLength; index += 64) {
        HVX_Vector value = *(const HVX_UVector*)(input + index);
        *(HVX_UVector*)(output + index) = Q6_Vh_vadd_VhVh(value, value);
    }
    for (; index < inputLength; ++index) output[index] = (uint16_t)(input[index] * 2);
    return AEE_SUCCESS;
}

int unspektra_dsp_set_levels(remote_handle64 handle, const uint16_t* table, int tableLength, int codes) {
    Context* context = (Context*)handle;
    if (codes <= 0 || codes > 65536 || tableLength != codes * 4) return AEE_EBADPARM;
    uint16_t* copy = malloc((size_t)tableLength * sizeof(uint16_t));
    if (!copy) return AEE_ENOMEMORY;
    memcpy(copy, table, (size_t)tableLength * sizeof(uint16_t));
    free(context->table);
    context->table = copy;
    context->codes = codes;
    return AEE_SUCCESS;
}

static inline int clampInt(int value, int low, int high) {
    return value < low ? low : value > high ? high : value;
}

static inline int maxInt(int a, int b) { return a > b ? a : b; }

// Nearest site inside the crop with the same CFA parity.
static inline int boundedSite(int p, int start, int length) {
    const int parity = p & 1;
    const int low = start + ((start & 1) ^ parity);
    int high = start + length - 1;
    high -= (high & 1) ^ parity;
    return clampInt(p, low, high);
}

// Same-colour neighbour, mirrored back into the crop at its edges.
static inline int mirroredSite(int p, int offset, int start, int length) {
    const int parity = p & 1;
    const int low = start + ((start & 1) ^ parity);
    int high = start + length - 1;
    high -= (high & 1) ^ parity;
    return clampInt(high - abs(high - (low + abs(p + offset * 2 - low))), low, maxInt(low, high));
}

static inline uint32_t sensor(const Cells* c, int x, int y) {
    const uint8_t* row = c->raw + (size_t)y * (size_t)c->stride;
    if (c->format == 1) {
        const uint8_t* group = row + (x >> 2) * 5;
        return (uint32_t)group[x & 3] * 4u + ((group[4] >> ((x & 3) * 2)) & 3u);
    }
    if (c->format == 2) {
        const uint8_t* group = row + (x >> 1) * 3;
        return (uint32_t)group[x & 1] * 16u + ((group[2] >> ((x & 1) * 4)) & 15u);
    }
    return (uint32_t)row[x * 2] | ((uint32_t)row[x * 2 + 1] << 8);
}

// Replaces an isolated bright site with a trimmed mean of its same-colour neighbours.
static uint32_t hotPixelSample(const Cells* c, int x, int y, int channel) {
    const float value = (float)sensor(c, x, y);
    const float black = c->black[channel];
    const float range = fmaxf(c->white[channel] - black, 1.0f);
    const float minimumMargin = fmaxf(range * 0.002f, 6.0f * sqrtf(fmaxf(c->noiseOffset, 0.0f)) * range);
    const int bx = c->bounds[0], by = c->bounds[1], bw = c->bounds[2], bh = c->bounds[3];
    const float neighbor = (float)sensor(c, mirroredSite(x, -1, bx, bw), mirroredSite(y, 0, by, bh));
    if (value <= neighbor + minimumMargin || value - black <= 2.0f * fmaxf(neighbor - black, 0.0f) + minimumMargin)
        return (uint32_t)value;
    float maximum = neighbor, minimum = neighbor, sum = neighbor;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dy == 0 && dx <= 0) continue;
            const float sample = (float)sensor(c, mirroredSite(x, dx, bx, bw), mirroredSite(y, dy, by, bh));
            maximum = fmaxf(maximum, sample);
            minimum = fminf(minimum, sample);
            sum += sample;
        }
    }
    const float replacement = (sum - maximum - minimum) * (1.0f / 6.0f);
    const float signal = fmaxf(replacement - black, 0.0f) * c->inverseRange[channel];
    const float margin = fmaxf(range * 0.002f,
        6.0f * sqrtf(fmaxf(c->noiseScale * signal + c->noiseOffset, 0.0f)) * range);
    if (value > maximum + margin && value - black > 2.0f * fmaxf(maximum - black, 0.0f) + margin)
        return (uint32_t)roundf(replacement);
    return (uint32_t)value;
}

static void cellOffsets(int cfa, int dx[4], int dy[4]) {
    const int redX = cfa & 1, redY = cfa >> 1;
    const int greenX = redY == 0 ? 1 - redX : redX;
    dx[0] = redX; dx[1] = greenX; dx[2] = greenX ^ 1; dx[3] = redX ^ 1;
    dy[0] = redY; dy[1] = 0; dy[2] = 1; dy[3] = redY ^ 1;
}

static void columnSites(const Cells* c, Site* sites) {
    int dx[4], dy[4];
    cellOffsets(c->cfa, dx, dy);
    const int lastX = (c->width - 2) & ~1;
    for (int column = 0; column < c->outputWidth; ++column) {
        const int cellX = column * c->step < lastX ? column * c->step : lastX;
        for (int channel = 0; channel < 4; ++channel) {
            const int x = boundedSite(cellX + dx[channel], c->bounds[0], c->bounds[2]);
            Site* site = &sites[column * 4 + channel];
            if (c->format == 1) {
                const uint32_t group = (uint32_t)(x >> 2) * 5u;
                site->first = group + (uint32_t)(x & 3);
                site->low = group + 4u;
                site->shift = (uint32_t)(x & 3) * 2u;
            } else if (c->format == 2) {
                const uint32_t group = (uint32_t)(x >> 1) * 3u;
                site->first = group + (uint32_t)(x & 1);
                site->low = group + 2u;
                site->shift = (uint32_t)(x & 1) * 4u;
            } else {
                site->first = (uint32_t)x * 2u;
                site->low = site->first + 1u;
                site->shift = 0;
            }
        }
    }
}

// Background L2 fetch of a contiguous span, described as lines of 128 bytes.
static inline void prefetchRow(const uint8_t* address, int bytes) {
    int lines = (bytes + 127) / 128;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

// Fast path for the common case: packed RAW10 or RAW12 or 16-bit RAW_SENSOR, every 2x2 quad becomes one cell and the crop
// covers the whole frame. Each packed group is decoded once. Quad sites are numbered
// 0 = top even, 1 = top odd, 2 = bottom even, 3 = bottom odd; s0..s3 select the site per channel.
#define CELL(t0, t1, t2, t3, q, s0, s1, s2, s3) \
    ((uint64_t)((uint32_t)(t0)[(q)[s0]] | ((uint32_t)(t1)[(q)[s1]] << 16)) | \
     ((uint64_t)((uint32_t)(t2)[(q)[s2]] | ((uint32_t)(t3)[(q)[s3]] << 16)) << 32))

static inline __attribute__((always_inline)) void raw10Row(
    const uint8_t* restrict a, const uint8_t* restrict b, uint64_t* restrict out, int groups,
    const uint16_t* t0, const uint16_t* t1, const uint16_t* t2, const uint16_t* t3,
    const int s0, const int s1, const int s2, const int s3) {
    for (int g = 0; g < groups; ++g, a += 5, b += 5, out += 2) {
        const uint32_t la = a[4], lb = b[4];
        uint32_t q0[4], q1[4];
        q0[0] = ((uint32_t)a[0] << 2) | (la & 3u);
        q0[1] = ((uint32_t)a[1] << 2) | ((la >> 2) & 3u);
        q1[0] = ((uint32_t)a[2] << 2) | ((la >> 4) & 3u);
        q1[1] = ((uint32_t)a[3] << 2) | (la >> 6);
        q0[2] = ((uint32_t)b[0] << 2) | (lb & 3u);
        q0[3] = ((uint32_t)b[1] << 2) | ((lb >> 2) & 3u);
        q1[2] = ((uint32_t)b[2] << 2) | ((lb >> 4) & 3u);
        q1[3] = ((uint32_t)b[3] << 2) | (lb >> 6);
        out[0] = CELL(t0, t1, t2, t3, q0, s0, s1, s2, s3);
        out[1] = CELL(t0, t1, t2, t3, q1, s0, s1, s2, s3);
    }
}

static inline __attribute__((always_inline)) void raw12Row(
    const uint8_t* restrict a, const uint8_t* restrict b, uint64_t* restrict out, int groups,
    const uint16_t* t0, const uint16_t* t1, const uint16_t* t2, const uint16_t* t3,
    const int s0, const int s1, const int s2, const int s3) {
    for (int g = 0; g < groups; ++g, a += 3, b += 3, ++out) {
        uint32_t q[4];
        q[0] = ((uint32_t)a[0] << 4) | (a[2] & 15u);
        q[1] = ((uint32_t)a[1] << 4) | (a[2] >> 4);
        q[2] = ((uint32_t)b[0] << 4) | (b[2] & 15u);
        q[3] = ((uint32_t)b[1] << 4) | (b[2] >> 4);
        *out = CELL(t0, t1, t2, t3, q, s0, s1, s2, s3);
    }
}

// RAW_SENSOR: one little-endian 16-bit sample per site, so a 10-, 12-, 14- or 16-bit sensor code each.
static inline __attribute__((always_inline)) void raw16Row(
    const uint8_t* restrict a, const uint8_t* restrict b, uint64_t* restrict out, int groups,
    const uint16_t* t0, const uint16_t* t1, const uint16_t* t2, const uint16_t* t3,
    const int s0, const int s1, const int s2, const int s3) {
    const uint16_t* restrict top = (const uint16_t*)a;
    const uint16_t* restrict bottom = (const uint16_t*)b;
    for (int g = 0; g < groups; ++g, top += 2, bottom += 2, ++out) {
        const uint32_t q[4] = {top[0], top[1], bottom[0], bottom[1]};
        *out = CELL(t0, t1, t2, t3, q, s0, s1, s2, s3);
    }
}

// The crop must start and end on whole 2x2 quads. Only the crop and a one-cell border are written:
// readers sample at most one cell beyond the crop, where the edge cells are repeated. 16-bit samples
// are loaded whole, which needs every row at an even address; other rows take the byte-wise path.
static int fastQuads(const Cells* c) {
    if (c->format == 0 && (((uintptr_t)c->raw | (uintptr_t)c->stride) & 1u) != 0) return 0;
    return c->format >= 0 && c->format <= 2 && c->step == 2 && !c->hot &&
        (c->width % (c->format == 1 ? 4 : 2)) == 0 && (c->height & 1) == 0 &&
        ((c->bounds[0] | c->bounds[1] | c->bounds[2] | c->bounds[3]) & 1) == 0 &&
        c->outputWidth == c->width / 2 && c->outputHeight == c->height / 2;
}

#define QUAD_ROW(function, s0, s1, s2, s3) \
    function(a + firstGroup * groupBytes, b + firstGroup * groupBytes, out + firstGroup * cellsPerGroup, \
             endGroup - firstGroup, t0, t1, t2, t3, s0, s1, s2, s3)

static void buildQuadRows(const Cells* c, int firstRow, int endRow) {
    const int codes = c->codes;
    const uint16_t *t0 = c->table, *t1 = c->table + codes, *t2 = c->table + codes * 2, *t3 = c->table + codes * 3;
    const int cellsPerGroup = c->format == 1 ? 2 : 1, groupBytes = c->format == 1 ? 5 : c->format == 2 ? 3 : 4;
    const int left = c->bounds[0] / 2, right = (c->bounds[0] + c->bounds[2]) / 2;
    const int top = c->bounds[1] / 2, bottom = (c->bounds[1] + c->bounds[3]) / 2;
    // Whole packed groups covering the crop; a partial group at either end is overwritten below.
    const int firstGroup = left / cellsPerGroup, endGroup = (right + cellsPerGroup - 1) / cellsPerGroup;
    const int rowFirst = firstRow > top - 1 ? firstRow : top - 1 > 0 ? top - 1 : 0;
    const int rowEnd = endRow < bottom + 1 ? endRow : bottom + 1 < c->outputHeight ? bottom + 1 : c->outputHeight;
    for (int row = rowFirst; row < rowEnd; ++row) {
        const int source = row < top ? top : row >= bottom ? bottom - 1 : row;
        const uint8_t* a = c->raw + (size_t)(source * 2) * (size_t)c->stride;
        const uint8_t* b = a + c->stride;
        uint64_t* out = (uint64_t*)(c->output + (size_t)row * (size_t)c->outputStride * 4u);
        if (row + 1 < rowEnd) {
            prefetchRow(b + c->stride, c->stride);
            prefetchRow(b + 2 * (size_t)c->stride, c->stride);
        }
        // Quad site per channel for each CFA layout, see cellOffsets.
        if (c->format == 1) {
            switch (c->cfa) {
                case 0: QUAD_ROW(raw10Row, 0, 1, 2, 3); break;
                case 1: QUAD_ROW(raw10Row, 1, 0, 3, 2); break;
                case 2: QUAD_ROW(raw10Row, 2, 0, 3, 1); break;
                default: QUAD_ROW(raw10Row, 3, 1, 2, 0); break;
            }
        } else if (c->format == 2) {
            switch (c->cfa) {
                case 0: QUAD_ROW(raw12Row, 0, 1, 2, 3); break;
                case 1: QUAD_ROW(raw12Row, 1, 0, 3, 2); break;
                case 2: QUAD_ROW(raw12Row, 2, 0, 3, 1); break;
                default: QUAD_ROW(raw12Row, 3, 1, 2, 0); break;
            }
        } else {
            switch (c->cfa) {
                case 0: QUAD_ROW(raw16Row, 0, 1, 2, 3); break;
                case 1: QUAD_ROW(raw16Row, 1, 0, 3, 2); break;
                case 2: QUAD_ROW(raw16Row, 2, 0, 3, 1); break;
                default: QUAD_ROW(raw16Row, 3, 1, 2, 0); break;
            }
        }
        if (left > 0) out[left - 1] = out[left];
        if (right < c->outputWidth) out[right] = out[right - 1];
    }
}

static void buildRows(const Cells* c, const Site* sites, int firstRow, int endRow) {
    if (fastQuads(c)) {
        buildQuadRows(c, firstRow, endRow);
        return;
    }
    int dx[4], dy[4];
    cellOffsets(c->cfa, dx, dy);
    const int lastX = (c->width - 2) & ~1, lastY = (c->height - 2) & ~1;
    const int bx = c->bounds[0], by = c->bounds[1], bw = c->bounds[2], bh = c->bounds[3];
    const int codes = c->codes, top = codes - 1;
    const uint16_t* table0 = c->table;
    const uint16_t* table1 = c->table + codes;
    const uint16_t* table2 = c->table + codes * 2;
    const uint16_t* table3 = c->table + codes * 3;
    for (int row = firstRow; row < endRow; ++row) {
        const int cellY = row * c->step < lastY ? row * c->step : lastY;
        uint16_t* out = c->output + (size_t)row * (size_t)c->outputStride * 4u;
        if (c->hot) {
            for (int column = 0; column < c->outputWidth; ++column) {
                const int cellX = column * c->step < lastX ? column * c->step : lastX;
                for (int channel = 0; channel < 4; ++channel) {
                    const int x = boundedSite(cellX + dx[channel], bx, bw);
                    const int y = boundedSite(cellY + dy[channel], by, bh);
                    uint32_t code = hotPixelSample(c, x, y, channel);
                    if (code > (uint32_t)top) code = (uint32_t)top;
                    out[column * 4 + channel] = c->table[channel * codes + (int)code];
                }
            }
            continue;
        }
        const uint8_t* rows[4];
        for (int channel = 0; channel < 4; ++channel)
            rows[channel] = c->raw + (size_t)boundedSite(cellY + dy[channel], by, bh) * (size_t)c->stride;
        if (row + 1 < endRow) {
            // The DSP does not prefetch from DRAM on its own; request the next cell row's two sensor rows.
            const int nextY = (row + 1) * c->step < lastY ? (row + 1) * c->step : lastY;
            prefetchRow(c->raw + (size_t)boundedSite(nextY, by, bh) * (size_t)c->stride, c->stride);
            prefetchRow(c->raw + (size_t)boundedSite(nextY + 1, by, bh) * (size_t)c->stride, c->stride);
        }
        const uint8_t *r0 = rows[0], *r1 = rows[1], *r2 = rows[2], *r3 = rows[3];
        const Site* s = sites;
        if (c->format == 1 || c->format == 2) {
            const uint32_t high = c->format == 1 ? 2u : 4u, mask = c->format == 1 ? 3u : 15u;
            for (int column = 0; column < c->outputWidth; ++column, s += 4, out += 4) {
                const uint64_t v0 = table0[((uint32_t)r0[s[0].first] << high) | ((r0[s[0].low] >> s[0].shift) & mask)];
                const uint64_t v1 = table1[((uint32_t)r1[s[1].first] << high) | ((r1[s[1].low] >> s[1].shift) & mask)];
                const uint64_t v2 = table2[((uint32_t)r2[s[2].first] << high) | ((r2[s[2].low] >> s[2].shift) & mask)];
                const uint64_t v3 = table3[((uint32_t)r3[s[3].first] << high) | ((r3[s[3].low] >> s[3].shift) & mask)];
                *(uint64_t*)out = v0 | (v1 << 16) | (v2 << 32) | (v3 << 48);
            }
        } else {
            for (int column = 0; column < c->outputWidth; ++column, s += 4, out += 4) {
                const uint64_t v0 = table0[r0[s[0].first] | ((uint32_t)r0[s[0].low] << 8)];
                const uint64_t v1 = table1[r1[s[1].first] | ((uint32_t)r1[s[1].low] << 8)];
                const uint64_t v2 = table2[r2[s[2].first] | ((uint32_t)r2[s[2].low] << 8)];
                const uint64_t v3 = table3[r3[s[3].first] | ((uint32_t)r3[s[3].low] << 8)];
                *(uint64_t*)out = v0 | (v1 << 16) | (v2 << 32) | (v3 << 48);
            }
        }
    }
}

// Builds a band of cell rows. The camera writes the RAW plane by DMA and the GPU reads the cells
// right after this call returns, so stale input lines are dropped first and the output is written
// back before returning.
static void buildBand(const Cells* c, const Site* sites, int firstRow, int endRow) {
    if (firstRow >= endRow) return;
    const int firstY = firstRow * c->step - 2 > 0 ? firstRow * c->step - 2 : 0;
    const int endY = endRow * c->step + 3 < c->height ? endRow * c->step + 3 : c->height;
    qurt_mem_cache_clean((qurt_addr_t)(c->raw + (size_t)firstY * (size_t)c->stride),
                         (qurt_size_t)((size_t)(endY - firstY) * (size_t)c->stride),
                         QURT_MEM_CACHE_INVALIDATE, QURT_MEM_DCACHE);
    buildRows(c, sites, firstRow, endRow);
    uint16_t* out = c->output + (size_t)firstRow * (size_t)c->outputStride * 4u;
    qurt_mem_cache_clean((qurt_addr_t)out,
                         (qurt_size_t)((size_t)(endRow - firstRow) * (size_t)c->outputStride * 4u * sizeof(uint16_t)),
                         QURT_MEM_CACHE_FLUSH, QURT_MEM_DCACHE);
}

static void worker(void* argument) {
    Band* band = (Band*)argument;
    buildBand(band->cells, band->sites, band->firstRow, band->endRow);
    __atomic_store_n(&band->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

int unspektra_dsp_cells(remote_handle64 handle, const uint8_t* raw, int rawLength, const int* layout, int layoutLength,
                        const float* levels, int levelsLength, uint16_t* output, int outputLength,
                        int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    Context* context = (Context*)handle;
    if (!context->table || layoutLength != 14 || levelsLength != 14) return AEE_EBADPARM;
    Cells c;
    memset(&c, 0, sizeof(c));
    c.raw = raw;
    c.table = context->table;
    c.codes = context->codes;
    c.output = output;
    c.width = layout[0];
    c.height = layout[1];
    c.stride = layout[2];
    c.format = layout[3];
    c.cfa = layout[4];
    c.step = layout[5];
    for (int i = 0; i < 4; ++i) c.bounds[i] = layout[6 + i];
    c.hot = layout[10];
    c.outputWidth = layout[11];
    c.outputHeight = layout[12];
    c.outputStride = layout[13];
    for (int i = 0; i < 4; ++i) {
        c.black[i] = levels[i];
        c.white[i] = levels[4 + i];
        c.inverseRange[i] = levels[10 + i];
    }
    c.noiseScale = levels[8];
    c.noiseOffset = levels[9];

    if (c.width < 2 || c.height < 2 || c.step < 1 || c.cfa < 0 || c.cfa > 3 || c.format < 0 || c.format > 2 ||
        c.bounds[2] < 2 || c.bounds[3] < 2 || c.bounds[0] < 0 || c.bounds[1] < 0 ||
        c.bounds[0] + c.bounds[2] > c.width || c.bounds[1] + c.bounds[3] > c.height ||
        c.outputWidth <= 0 || c.outputHeight <= 0 || c.outputStride < c.outputWidth)
        return AEE_EBADPARM;
    const long long rowBytes = c.format == 1 ? ((long long)c.width + 3) / 4 * 5 :
        c.format == 2 ? ((long long)c.width + 1) / 2 * 3 : (long long)c.width * 2;
    if (c.stride < rowBytes || (long long)c.stride * (c.height - 1) + rowBytes > rawLength) return AEE_EBADPARM;
    if ((long long)c.outputStride * (c.outputHeight - 1) * 4 + (long long)c.outputWidth * 4 > outputLength)
        return AEE_EBADPARM;

    Site* sites = malloc((size_t)c.outputWidth * 4u * sizeof(Site));
    if (!sites) return AEE_ENOMEMORY;
    columnSites(&c, sites);

    Band bands[WORKERS];
    qurt_thread_t threads[WORKERS];
    void** stacks = context->stacks;
    int started = 0;
    const int rowsPerBand = (c.outputHeight + WORKERS - 1) / WORKERS;
    const unsigned short priority = (unsigned short)qurt_thread_get_priority(qurt_thread_get_id());
    for (int i = 1; i < WORKERS; ++i) {
        bands[i].cells = &c;
        bands[i].sites = sites;
        bands[i].firstRow = i * rowsPerBand < c.outputHeight ? i * rowsPerBand : c.outputHeight;
        bands[i].endRow = (i + 1) * rowsPerBand < c.outputHeight ? (i + 1) * rowsPerBand : c.outputHeight;
        bands[i].done = 0;
        if (!stacks[i]) stacks[i] = malloc(WORKER_STACK);
        if (!stacks[i]) break;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, stacks[i]);
        qurt_thread_attr_set_stack_size(&attributes, WORKER_STACK);
        qurt_thread_attr_set_priority(&attributes, priority);
        if (qurt_thread_create(&threads[i], &attributes, worker, &bands[i]) != QURT_EOK) break;
        started = i;
    }
    // This thread builds the first band, plus the bands of any workers that could not start.
    buildBand(&c, sites, 0, rowsPerBand < c.outputHeight ? rowsPerBand : c.outputHeight);
    for (int i = started + 1; i < WORKERS; ++i) {
        const int first = i * rowsPerBand, end = (i + 1) * rowsPerBand;
        if (first < c.outputHeight) buildBand(&c, sites, first, end < c.outputHeight ? end : c.outputHeight);
    }
    // Join alone is not relied on: its thread attributes come from newer QuRT headers than some DSPs
    // run. Every band raises its flag only after its rows are written back to memory.
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&bands[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(threads[i], &status);
    }
    free(sites);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}
