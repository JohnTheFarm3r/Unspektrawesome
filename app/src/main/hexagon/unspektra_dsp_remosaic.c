// Quad-Bayer remosaic of a camera RAW plane into a 16-bit Bayer frame, identical to the GPU remosaic
// program, at full size, at preview size or one site per block, with hot pixel removal first when enabled.
// A frame that needs no remosaic can have its hot pixels removed alone.
#include <stdlib.h>
#include <string.h>
#include "AEEStdErr.h"
#include "HAP_perf.h"
#include "qurt.h"
#include "unspektra_dsp.h"
#include "unspektra_dsp_mosaic.h"

#define REMOSAIC_WORKERS 8
#define REMOSAIC_STACK (64 * 1024)
#define REMOSAIC_MAX_SLOTS 64
// Threads take bands of neighbouring output rows, so the sensor rows they share are unpacked once.
#define REMOSAIC_BAND 16
// Work that can wait runs below the viewfinder's priority so live frames are never held up by it.
#define REMOSAIC_PRIORITY_DROP 16

enum {
    R_SRC_W, R_SRC_H, R_SRC_STRIDE, R_SRC_FORMAT, R_CFA, R_BLOCK, R_BLOCK_CFA, R_PHASE_X, R_PHASE_Y, R_IDENTITY,
    // 1 full size, 2 preview size, 3 one site per block, 4 hot pixel removal alone.
    R_MODE, R_OUT_W, R_OUT_H, R_BOUND_X, R_BOUND_Y, R_BOUND_W, R_BOUND_H,
    // Preview size: the crop in sensor sites, rounded as the GPU rounds it.
    R_CROP_X, R_CROP_Y, R_CROP_W, R_CROP_H, R_HOT,
    // 1 for work that can wait, such as a saved photo.
    R_BACKGROUND, R_COUNT
};
enum { V_BLACK = 0, V_WHITE = 4, V_NOISE_S = 8, V_NOISE_O = 9, V_COUNT = 10 };
enum { MODE_FULL = 1, MODE_PREVIEW = 2, MODE_REDUCED = 3, MODE_CLEAN = 4 };

// The quick hot pixel test of one colour level: the black level rounded down and up, and the brightness step
// a changed site exceeds the neighbour on its left by, and its eight neighbours by.
typedef struct {
    int low, high, margin, around;
} HotLevel;

// What every thread reads.
typedef struct {
    const uint8_t* source;
    long long sourceLength;
    const int* l;
    const float* levels;
    uint16_t* output;
    MosaicPlanes planes;
    MosaicUnpack* unpack;
    // The plan of every plane of every row position in the colour period.
    MosaicClass* classes;
    // The plans of the sites within the search radius of the left and right edges, for every row position.
    MosaicClass* edgeClasses;
    // Preview size and one site per block: where each output column is in a row's planes.
    uint16_t* pick;
    HotLevel hotLevel[4];
    uint8_t hotClass[MOSAIC_PERIOD_MAX * MOSAIC_PERIOD_MAX];
    // Sensor rows a row position reads, as bits from MOSAIC_REACH_MAX rows above.
    unsigned classRows[MOSAIC_PERIOD_MAX];
    int rowWords, rowBytes, steps, directBytes, slots, search, rows;
    unsigned slotInverse;
    // The hot pixel bounds span the width of the frame.
    int fullWidth;
    // Each thread's share of the output rows: the next row in the low half, the end in the high half.
    unsigned long long shares[REMOSAIC_WORKERS];
    int shareCount;
} Job;

// The rows of one thread: unpacked sensor rows, and the ones hot pixel removal changed, cached by row.
typedef struct {
    Job* job;
    int index;
    uint16_t* raw;
    uint16_t* clean;
    int rawTag[REMOSAIC_MAX_SLOTS], cleanTag[REMOSAIC_MAX_SLOTS];
    uint8_t changed[REMOSAIC_MAX_SLOTS];
    // The rows the output row being worked reads, from MOSAIC_REACH_MAX rows above it; NULL until fetched.
    uint16_t* window[2 * MOSAIC_REACH_MAX + 1];
    int windowTop;
    // The remosaiced planes of the row being written.
    uint16_t* line;
    // The quick hot pixel test of the row being checked, as planes.
    uint16_t* marks;
    uint8_t* bytes;
    MosaicClass edge[MOSAIC_PERIOD_MAX];
    Mosaic mosaic;
    MosaicHot hot;
    void* stack;
    int done;
} Worker;

// Background L2 fetch of a span, as lines of 128 bytes.
static inline void prefetchSpan(const uint8_t* address, int bytes) {
    int lines = (bytes + 127) / 128;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

static inline void prefetchRow(const Job* job, int y) {
    if (y < 0 || y >= job->l[R_SRC_H]) return;
    const uint8_t* row = job->source + (size_t)y * (size_t)job->l[R_SRC_STRIDE];
    // One l2fetch covers at most 255 lines.
    for (int done = 0; done < job->rowBytes; done += 255 * 128) prefetchSpan(row + done, job->rowBytes - done);
}

// y % slots without the slow software divide of the DSP, for the rows of a frame.
static inline int rowSlot(const Job* job, int y) {
    const unsigned slots = (unsigned)job->slots;
    const unsigned slot = (unsigned)y - (unsigned)(((unsigned long long)(unsigned)y * job->slotInverse) >> 24) * slots;
    return (int)(slot < slots ? slot : (unsigned)y % slots);
}

static uint16_t* rawRow(Worker* w, int y) {
    const Job* job = w->job;
    const int slot = rowSlot(job, y);
    uint16_t* row = w->raw + (size_t)slot * (size_t)job->rowWords;
    if (w->rawTag[slot] == y) return row;
    const int* l = job->l;
    const long long offset = (long long)y * l[R_SRC_STRIDE];
    const uint8_t* packed = job->source + offset;
    // Rows are unpacked in increasing order within a band; fetch the next ones while this one is unpacked.
    prefetchRow(job, y + 1);
    prefetchRow(job, y + 2);
    if (!job->unpack->vector) {
        mosaicUnpackSites(l[R_SRC_FORMAT], &job->planes, packed, l[R_SRC_W], row);
    } else if (offset + job->directBytes <= job->sourceLength) {
        mosaicUnpackSteps(job->unpack, &job->planes, packed, row, job->steps);
    } else {
        // The vector loads would run past the end of the plane: unpack a copy with room after it.
        const int copied = job->rowBytes < job->directBytes ? job->rowBytes : job->directBytes;
        memcpy(w->bytes, packed, (size_t)copied);
        memset(w->bytes + copied, 0, (size_t)(job->directBytes - copied));
        mosaicUnpackSteps(job->unpack, &job->planes, w->bytes, row, job->steps);
    }
    if (l[R_HOT] & 1) {
        // Hot pixel removal reads a neighbour outside the frame as zero: clear the site before the first and
        // the sites after the last of every plane.
        const MosaicPlanes* p = &job->planes;
        const HVX_Vector zero = Q6_V_vzero();
        for (int q = 0; q < p->period; ++q) {
            uint16_t* plane = mosaicPlane(p, row, q);
            const int sites = q < l[R_SRC_W] ? mosaicBlockDiv(l[R_SRC_W] - q + p->period - 1, l[R_BLOCK]) / 2 : 0;
            *(HVX_Vector*)(plane - MOSAIC_PAD) = zero;
            HVX_Vector* tail = (HVX_Vector*)(plane + (sites & ~63));
            *tail = Q6_V_vmux_QVV(Q6_Q_vsetq_R(2 * (sites & 63)), *tail, zero);
        }
    }
    w->rawTag[slot] = y;
    return row;
}

static int readRaw(const void* context, int x, int y) {
    Worker* w = (Worker*)context;
    return rawRow(w, y)[mosaicPlaneIndex(&w->job->planes, x, w->job->l[R_BLOCK])];
}

// A sensor row after hot pixel removal. Few rows hold a hot pixel: the others are returned as unpacked.
static uint16_t* cleanRow(Worker* w, int y) {
    const Job* job = w->job;
    const int* l = job->l;
    uint16_t* raw = rawRow(w, y);
    if (!(l[R_HOT] & 1)) return raw;
    const int slot = rowSlot(job, y);
    uint16_t* row = w->clean + (size_t)slot * (size_t)job->rowWords;
    if (w->cleanTag[slot] == y) return w->changed[slot] ? row : raw;
    const MosaicPlanes* p = &job->planes;
    const int block = l[R_BLOCK], width = l[R_SRC_W], period = p->period;
    // A row whose same-colour rows above and below lie inside the bounds is compared with all eight neighbours
    // of each site, as the reference does there; the other rows only with the neighbour on the left.
    const int inside = y - period >= l[R_BOUND_Y] && y + period < l[R_BOUND_Y] + l[R_BOUND_H] && y - period >= 0 &&
        y + period < l[R_SRC_H];
    const uint16_t* above = inside ? rawRow(w, y - period) : NULL;
    const uint16_t* below = inside ? rawRow(w, y + period) : NULL;
    const uint8_t* levels = job->hotClass + mosaicPeriodMod(y, block) * period;
    HVX_Vector any[MOSAIC_PERIOD_MAX], all = Q6_V_vzero();
    for (int q = 0; q < period; ++q) {
        const HotLevel* level = &job->hotLevel[levels[q]];
        any[q] = mosaicHotPlane(mosaicPlane(p, raw, q), inside ? mosaicPlane(p, above, q) : NULL,
            inside ? mosaicPlane(p, below, q) : NULL, mosaicPlane(p, w->marks, q), p->groups, level->low, level->high,
            inside ? level->around : level->margin);
        all = Q6_V_vor_VV(all, any[q]);
    }
    int edgeIndex[2 * MOSAIC_PERIOD_MAX], edgeValue[2 * MOSAIC_PERIOD_MAX], edges = 0;
    int changed = mosaicAnyByte(all);
    if (!job->fullWidth) {
        // Bounds narrower than the frame: the first and last sites of each colour inside them have a mirrored
        // neighbour in place of the one outside, which the marks compared them with. The neighbour on their
        // other side is one the reference compares them with as well.
        const int left = l[R_BOUND_X], right = l[R_BOUND_X] + l[R_BOUND_W];
        for (int side = 0; side < 2; ++side) {
            for (int x = side ? right - period : left; x < (side ? right : left + period); ++x) {
                if (x < 0 || x >= width) continue;
                const int other = side ? x - period : x + period;
                const int index = mosaicPlaneIndex(p, x, block);
                int value = raw[index], marked = 1;
                if (other >= left && other < right && other >= 0 && other < width) {
                    // The brightest of the neighbours the reference compares the site with here.
                    const int beside = mosaicPlaneIndex(p, other, block);
                    int neighbor = raw[beside];
                    if (inside) {
                        const int rest[4] = {above[index], below[index], above[beside], below[beside]};
                        for (int i = 0; i < 4; ++i) neighbor = rest[i] > neighbor ? rest[i] : neighbor;
                    }
                    const HotLevel* level = &job->hotLevel[levels[mosaicPeriodMod(x, block)]];
                    marked = mosaicHotMarked(value, neighbor, level->low, level->high,
                                             inside ? level->around : level->margin);
                }
                if (marked) value = mosaicHotSite(&w->hot, x, y);
                changed |= value != raw[index];
                edgeIndex[edges] = index;
                edgeValue[edges++] = value;
            }
        }
    }
    w->cleanTag[slot] = y;
    w->changed[slot] = (uint8_t)changed;
    if (!changed) return raw;
    for (int i = 0; i < job->rowWords; i += 64) *(HVX_Vector*)(row + i) = *(const HVX_Vector*)(raw + i);
    for (int q = 0; q < period; ++q) {
        if (!mosaicAnyByte(any[q])) continue;
        uint16_t* out = mosaicPlane(p, row, q);
        const uint16_t* marks = mosaicPlane(p, w->marks, q);
        for (int g = 0; g < p->groups; ++g) {
            if (!mosaicAnyByte(*(const HVX_Vector*)(marks + g * 64))) continue;
            for (int j = g * 64; j < g * 64 + 64 && j < p->count; ++j) {
                const int x = q + period * j;
                if (marks[j] && x < width) out[j] = (uint16_t)mosaicHotSite(&w->hot, x, y);
            }
        }
    }
    for (int i = 0; i < edges; ++i) row[edgeIndex[i]] = (uint16_t)edgeValue[i];
    return row;
}

static int readClean(const void* context, int x, int y) {
    Worker* w = (Worker*)context;
    const unsigned d = (unsigned)(y - w->windowTop);
    const uint16_t* row;
    if (d <= 2 * MOSAIC_REACH_MAX) {
        if (!w->window[d]) w->window[d] = cleanRow(w, y);
        row = w->window[d];
    } else {
        row = cleanRow(w, y);
    }
    return row[mosaicPlaneIndex(&w->job->planes, x, w->job->l[R_BLOCK])];
}

// Remosaics sensor row y into the thread's line planes.
static void remosaicRow(Worker* w, int y) {
    const Job* job = w->job;
    const Mosaic* m = &w->mosaic;
    const MosaicPlanes* p = &job->planes;
    const int period = p->period, search = job->search, width = m->width;
    const MosaicClass* classes;
    const MosaicClass* edges = NULL;
    unsigned needed = 0;
    if (y < search || y + search >= m->height) {
        // Rows near the top and bottom lose the candidates outside the frame.
        for (int q = 0; q < period; ++q) {
            mosaicClassPlan(m, q, y, &w->edge[q]);
            needed |= w->edge[q].rows;
        }
        classes = w->edge;
    } else {
        const int position = mosaicPeriodMod(y, m->block);
        classes = job->classes + position * period;
        edges = job->edgeClasses + position * 2 * MOSAIC_REACH_MAX;
        needed = job->classRows[position];
    }
    uint16_t** rows = w->window;
    w->windowTop = y - MOSAIC_REACH_MAX;
    for (int d = -MOSAIC_REACH_MAX; d <= MOSAIC_REACH_MAX; ++d)
        rows[MOSAIC_REACH_MAX + d] = ((needed >> (MOSAIC_REACH_MAX + d)) & 1u) ? cleanRow(w, y + d) : NULL;
    for (int q = 0; q < period; ++q) {
        uint16_t* out = mosaicPlane(p, w->line, q);
        if (classes[q].scalar) {
            for (int i = 0, x = q; x < width; ++i, x += period) out[i] = (uint16_t)mosaicSite(m, x, y);
        } else {
            mosaicClassRow(&classes[q], p, rows, q, out);
        }
    }
    // Sites within the search radius of the left and right edges lose the candidates outside the frame.
    for (int e = 0; e < 2 * search; ++e) {
        const int x = e < search ? e : width - 2 * search + e;
        const int q = mosaicPeriodMod(x, m->block), index = mosaicBlockDiv(x, m->block) / 2;
        mosaicPlane(p, w->line, q)[index] = (uint16_t)(edges && !edges[e].scalar
            ? mosaicClassSite(&edges[e], p, rows, q, index) : mosaicSite(m, x, y));
    }
}

// The sensor row an output row is made from.
static int sourceRow(const int* l, int row) {
    if (l[R_MODE] == MODE_FULL || l[R_MODE] == MODE_CLEAN) return row;
    if (l[R_MODE] == MODE_PREVIEW)
        return mosaicPreviewSite(row, l[R_CROP_Y], l[R_CROP_H], l[R_OUT_H], l[R_BOUND_Y], l[R_BOUND_H]);
    const int site = mosaicReducedSite(row, l[R_BLOCK]);
    return site < l[R_SRC_H] - 1 ? site : l[R_SRC_H] - 1;
}

static void outputRow(Worker* w, int row) {
    const Job* job = w->job;
    const int* l = job->l;
    const int outW = l[R_OUT_W], y = sourceRow(l, row);
    uint16_t* out = job->output + (size_t)row * (size_t)outW;
    const uint16_t* pick = job->pick;
    if (l[R_MODE] == MODE_CLEAN) {
        mosaicInterleave(&job->planes, cleanRow(w, y), outW, out);
    } else if (l[R_MODE] == MODE_FULL) {
        remosaicRow(w, y);
        mosaicInterleave(&job->planes, w->line, outW, out);
    } else if (l[R_MODE] == MODE_PREVIEW) {
        remosaicRow(w, y);
        const uint16_t* line = w->line;
        for (int x = 0; x < outW; ++x) out[x] = line[pick[x]];
    } else {
        const uint16_t* clean = cleanRow(w, y);
        int black[2], white[2];
        for (int odd = 0; odd < 2; ++odd) {
            const int level = mosaicLevel(odd, row & 1, l[R_CFA]);
            black[odd] = (int)job->levels[V_BLACK + level];
            white[odd] = (int)job->levels[V_WHITE + level];
        }
        for (int x = 0; x < outW; ++x) {
            const int value = clean[pick[x]], low = black[x & 1], high = white[x & 1];
            out[x] = (uint16_t)(value < low ? low : value > high ? high : value);
        }
    }
}

// The next band of rows for a thread: the next of its own share, which carries on from the rows it has at
// hand, or once that is finished, the last of the share with the most rows left.
static int takeBand(Job* job, int own, int* first, int* end) {
    unsigned long long share = __atomic_load_n(&job->shares[own], __ATOMIC_RELAXED);
    for (;;) {
        const int next = (int)(unsigned)share, limit = (int)(unsigned)(share >> 32);
        if (next >= limit) break;
        const int stop = next + REMOSAIC_BAND < limit ? next + REMOSAIC_BAND : limit;
        if (__atomic_compare_exchange_n(&job->shares[own], &share, ((unsigned long long)(unsigned)limit << 32) | (unsigned)stop,
                                        0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            *first = next;
            *end = stop;
            return 1;
        }
    }
    for (;;) {
        int most = -1, left = 0;
        for (int i = 0; i < job->shareCount; ++i) {
            const unsigned long long other = __atomic_load_n(&job->shares[i], __ATOMIC_RELAXED);
            const int rows = (int)(unsigned)(other >> 32) - (int)(unsigned)other;
            if (rows > left) {
                left = rows;
                most = i;
                share = other;
            }
        }
        if (most < 0) return 0;
        const int next = (int)(unsigned)share, limit = (int)(unsigned)(share >> 32);
        const int start = limit - REMOSAIC_BAND > next ? limit - REMOSAIC_BAND : next;
        if (__atomic_compare_exchange_n(&job->shares[most], &share, ((unsigned long long)(unsigned)start << 32) | (unsigned)next,
                                        0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            *first = start;
            *end = limit;
            return 1;
        }
    }
}

static void workRows(Worker* w) {
    Job* job = w->job;
    const int* l = job->l;
    const int reach = l[R_MODE] == MODE_REDUCED ? 0 : job->search;
    const int margin = reach + ((l[R_HOT] & 1) ? job->planes.period : 0);
    int first, end;
    while (takeBand(job, w->index, &first, &end)) {
        // The camera writes the plane by DMA: drop what the cache holds of the band's sensor rows.
        int top = sourceRow(l, first) - margin, bottom = sourceRow(l, end - 1) + margin + 1;
        if (top < 0) top = 0;
        if (bottom > l[R_SRC_H]) bottom = l[R_SRC_H];
        const long long from = (long long)top * l[R_SRC_STRIDE];
        long long to = (long long)(bottom - 1) * l[R_SRC_STRIDE] + job->directBytes;
        if (to > job->sourceLength) to = job->sourceLength;
        qurt_mem_cache_clean((qurt_addr_t)(job->source + from), (qurt_size_t)(to - from), QURT_MEM_CACHE_INVALIDATE,
                             QURT_MEM_DCACHE);
        for (int row = first; row < end; ++row) outputRow(w, row);
        // The GPU reads the output from memory.
        qurt_mem_cache_clean((qurt_addr_t)(job->output + (size_t)first * (size_t)l[R_OUT_W]),
                             (qurt_size_t)((size_t)(end - first) * (size_t)l[R_OUT_W] * sizeof(uint16_t)),
                             QURT_MEM_CACHE_FLUSH, QURT_MEM_DCACHE);
    }
}

static void remosaicWorker(void* argument) {
    Worker* w = (Worker*)argument;
    workRows(w);
    __atomic_store_n(&w->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// The tables every thread shares. Run on a thread of its own: the calling thread's stack is small.
static void prepareJob(Job* job, const Mosaic* m) {
    const int* l = job->l;
    const MosaicPlanes* p = &job->planes;
    const int period = p->period, block = l[R_BLOCK];
    mosaicUnpackInit(job->unpack, l[R_SRC_FORMAT], period);
    // Rows far from the top and bottom keep every candidate: plan them in a frame without those edges.
    Mosaic open = *m;
    open.height = 1 << 20;
    for (int position = 0; position < period; ++position) {
        const int y = position + 2 * period;
        job->classRows[position] = 0;
        for (int q = 0; q < period; ++q) {
            if (l[R_MODE] != MODE_CLEAN) {
                MosaicClass* cls = &job->classes[position * period + q];
                mosaicClassPlan(&open, q, y, cls);
                job->classRows[position] |= cls->rows;
            }
            // The colour level of the sensor's own site, as the hot pixel reference finds it.
            int level = mosaicLevel(mosaicBlockDiv(q + l[R_PHASE_X], block) & 1,
                                    mosaicBlockDiv(position + l[R_PHASE_Y], block) & 1,
                                    block > 1 ? l[R_BLOCK_CFA] : l[R_CFA]);
            if (block > 1 && (level == 1 || level == 2)) level = ((level - 1) ^ (l[R_PHASE_Y] & 1)) + 1;
            job->hotClass[position * period + q] = (uint8_t)level;
        }
        for (int e = 0; e < 2 * job->search; ++e)
            mosaicClassPlanAt(&open, e < job->search ? e : m->width - 2 * job->search + e, y, 1,
                              &job->edgeClasses[position * 2 * MOSAIC_REACH_MAX + e]);
    }
    for (int level = 0; level < 4; ++level) {
        const float black = job->levels[V_BLACK + level];
        const float range = fmaxf(job->levels[V_WHITE + level] - black, 1.0f);
        const float least = range * 0.002f;
        const float margin = fmaxf(least, 6.0f * sqrtf(fmaxf(job->levels[V_NOISE_O], 0.0f)) * range);
        // The step against all eight neighbours grows with their brightness from the one against the left
        // neighbour, unless the noise model has brightness lower it.
        const float around = job->levels[V_NOISE_S] >= 0.0f ? margin : least;
        HotLevel* hot = &job->hotLevel[level];
        hot->low = black > 0.0f ? (black < 65535.0f ? (int)floorf(black) : 65535) : 0;
        hot->high = black > 0.0f ? (black < 65535.0f ? (int)ceilf(black) : 65535) : 0;
        hot->margin = margin > 0.0f ? (margin < 65532.0f ? (int)floorf(margin) : 65532) : 0;
        hot->around = around > 0.0f ? (around < 65532.0f ? (int)floorf(around) : 65532) : 0;
    }
    if (l[R_MODE] == MODE_PREVIEW || l[R_MODE] == MODE_REDUCED) {
        const int width = l[R_SRC_W], outW = l[R_OUT_W];
        for (int x = 0; x < outW; ++x) {
            int site;
            if (l[R_MODE] == MODE_PREVIEW) {
                site = mosaicPreviewSite(x, l[R_CROP_X], l[R_CROP_W], outW, l[R_BOUND_X], l[R_BOUND_W]);
            } else {
                site = mosaicReducedSite(x, block);
                if (site > width - 1) site = width - 1;
            }
            job->pick[x] = (uint16_t)mosaicPlaneIndex(p, site, block);
        }
    }
}

typedef struct {
    Job* job;
    const Mosaic* mosaic;
    int done;
} Prepare;

static void prepareWorker(void* argument) {
    Prepare* prepare = (Prepare*)argument;
    prepareJob(prepare->job, prepare->mosaic);
    __atomic_store_n(&prepare->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

static int startThread(qurt_thread_t* thread, void (*entry)(void*), void* argument, void* stack) {
    qurt_thread_attr_t attributes;
    qurt_thread_attr_init(&attributes);
    qurt_thread_attr_set_stack_addr(&attributes, stack);
    qurt_thread_attr_set_stack_size(&attributes, REMOSAIC_STACK);
    qurt_thread_attr_set_priority(&attributes, (unsigned short)qurt_thread_get_priority(qurt_thread_get_id()));
    return qurt_thread_create(thread, &attributes, entry, argument) == QURT_EOK;
}

static void joinThread(qurt_thread_t thread, const int* done) {
    while (!__atomic_load_n(done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
    int status = 0;
    qurt_thread_join(thread, &status);
}

static int rowBytes(int format, int width) {
    return format == 1 ? (width + 3) / 4 * 5 : format == 2 ? (width + 1) / 2 * 3 : width * 2;
}

// Carves 128-byte aligned pieces from the caller's scratch memory; the DSP heap cannot grow on every device.
typedef struct {
    uint8_t* base;
    size_t used, size;
} Carve;

static void* carve(Carve* c, size_t bytes) {
    const size_t start = (c->used + 127) & ~(size_t)127;
    c->used = start + bytes;
    return c->used <= c->size && c->base ? c->base + start : NULL;
}

int unspektra_dsp_remosaic(remote_handle64 handle, const uint8_t* source, int sourceLength, const int* layout,
                           int layoutLength, const float* levels, int levelsLength, uint16_t* output, int outputLength,
                           uint8_t* scratch, int scratchLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength != R_COUNT || levelsLength != V_COUNT) return AEE_EBADPARM;
    const int* l = layout;
    const int width = l[R_SRC_W], height = l[R_SRC_H], mode = l[R_MODE], block = l[R_BLOCK];
    const int outW = l[R_OUT_W], outH = l[R_OUT_H];
    if (width < 64 || height < 16 || width > 16384 || height > 16384 || l[R_SRC_FORMAT] < 0 || l[R_SRC_FORMAT] > 2 ||
        mode < MODE_FULL || mode > MODE_CLEAN || block < (mode == MODE_CLEAN ? 1 : 2) || block > 4 || outW < 1 || outH < 1 ||
        l[R_CFA] < 0 || l[R_CFA] > 3 || l[R_BLOCK_CFA] < 0 || l[R_BLOCK_CFA] > 3 || l[R_PHASE_X] < 0 ||
        l[R_PHASE_X] >= 2 * block || l[R_PHASE_Y] < 0 || l[R_PHASE_Y] >= 2 * block || l[R_BOUND_W] < 2 ||
        l[R_BOUND_H] < 2 || l[R_BOUND_X] < 0 || l[R_BOUND_Y] < 0 || l[R_BOUND_X] + l[R_BOUND_W] > width ||
        l[R_BOUND_Y] + l[R_BOUND_H] > height || (long long)outW * outH > outputLength ||
        ((mode == MODE_FULL || mode == MODE_CLEAN) && (outW != width || outH != height)) ||
        (mode == MODE_PREVIEW && (l[R_CROP_W] < 1 || l[R_CROP_H] < 1)) ||
        l[R_SRC_STRIDE] < rowBytes(l[R_SRC_FORMAT], width) ||
        (long long)l[R_SRC_STRIDE] * (height - 1) + rowBytes(l[R_SRC_FORMAT], width) > sourceLength)
        return AEE_EBADPARM;
    // Levels that need rescaling are not vectorised; the caller then remosaics elsewhere. Hot pixel removal
    // alone keeps every other code as it is.
    if (!l[R_IDENTITY] && mode != MODE_CLEAN) return AEE_EUNSUPPORTED;
    for (int i = 0; i < 4; ++i)
        if (!(levels[V_BLACK + i] >= 0.0f) || !(levels[V_WHITE + i] <= 65535.0f) ||
            !(levels[V_WHITE + i] > levels[V_BLACK + i]))
            return AEE_EUNSUPPORTED;

    Job job;
    memset(&job, 0, sizeof(job));
    job.source = source;
    job.sourceLength = sourceLength;
    job.l = l;
    job.levels = levels;
    job.output = output;
    job.rows = outH;
    mosaicPlanesInit(&job.planes, width, block);
    job.rowWords = job.planes.period * job.planes.stride;
    job.rowBytes = rowBytes(l[R_SRC_FORMAT], width);
    Mosaic shape;
    memset(&shape, 0, sizeof(shape));
    shape.block = block;
    job.search = mode == MODE_CLEAN ? 0 : mosaicSearchRadius(&shape);
    const int hot = (l[R_HOT] & 1) != 0;
    // Each thread keeps the rows one output row reads and no more, so the rows of all threads stay in the
    // cache together: the reach of the remosaic, and for hot pixel removal a colour period more, which the
    // check of the newest row reads below it.
    job.slots = (mode == MODE_CLEAN ? job.planes.period : 2 * mosaicReach(&shape)) + 2 + (hot ? job.planes.period : 0);
    job.slotInverse = 16777216u / (unsigned)job.slots + 1u;
    int stepLanes, stepBytes;
    mosaicUnpackStep(l[R_SRC_FORMAT], job.planes.period, &stepLanes, &stepBytes);
    job.steps = (job.planes.count + stepLanes - 1) / stepLanes;
    // What the vector loads of a row's steps read from the row's start.
    job.directBytes = (job.steps - 1) * stepBytes + 128;

    qurt_sysenv_max_hthreads_t hardware;
    int workerCount = 4;
    if (qurt_sysenv_get_max_hw_threads(&hardware) == QURT_EOK && hardware.max_hthreads > 0)
        workerCount = hardware.max_hthreads < REMOSAIC_WORKERS ? (int)hardware.max_hthreads : REMOSAIC_WORKERS;
    job.fullWidth = l[R_BOUND_X] == 0 && l[R_BOUND_W] == width;
    job.shareCount = workerCount;
    for (int i = 0; i < workerCount; ++i) {
        const unsigned next = (unsigned)((long long)outH * i / workerCount);
        const unsigned limit = (unsigned)((long long)outH * (i + 1) / workerCount);
        job.shares[i] = ((unsigned long long)limit << 32) | next;
    }
    Carve c = {scratch, 0, scratchLength > 0 ? (size_t)scratchLength : 0};
    // The threads' state is part of the call's own memory, so the calls of a viewfinder and of a saved photo
    // can overlap.
    Worker* workers = carve(&c, sizeof(Worker) * REMOSAIC_WORKERS);
    job.unpack = carve(&c, sizeof(MosaicUnpack));
    job.classes = carve(&c, sizeof(MosaicClass) * MOSAIC_PERIOD_MAX * MOSAIC_PERIOD_MAX);
    job.edgeClasses = carve(&c, sizeof(MosaicClass) * MOSAIC_PERIOD_MAX * 2 * MOSAIC_REACH_MAX);
    job.pick = carve(&c, (size_t)outW * sizeof(uint16_t));
    const size_t rowSize = (size_t)job.rowWords * sizeof(uint16_t);
    for (int i = 0; i < workerCount; ++i) {
        uint16_t* raw = carve(&c, (size_t)job.slots * rowSize);
        uint16_t* clean = hot ? carve(&c, (size_t)job.slots * rowSize) : NULL;
        uint16_t* line = carve(&c, rowSize);
        uint16_t* marks = carve(&c, rowSize);
        uint8_t* bytes = carve(&c, (size_t)(job.directBytes > job.rowBytes ? job.directBytes : job.rowBytes) + 128);
        // Every row is worked on a thread of its own with a stack sized for the vector code.
        void* stack = carve(&c, REMOSAIC_STACK);
        if (!workers) continue;
        Worker* w = &workers[i];
        memset(w, 0, sizeof(*w));
        w->raw = raw;
        w->clean = clean;
        w->line = line;
        w->marks = marks;
        w->bytes = bytes;
        w->stack = stack;
    }
    // The caller allocates what this needs and calls again. Outputs only reach the caller on success, so the
    // call succeeds and reports the size as a negative time.
    if (c.used > c.size || !scratch) {
        *computeMicroseconds = -(int)c.used;
        return AEE_SUCCESS;
    }

    for (int i = 0; i < workerCount; ++i) {
        Worker* w = &workers[i];
        for (int s = 0; s < REMOSAIC_MAX_SLOTS; ++s) w->rawTag[s] = w->cleanTag[s] = -1;
        w->job = &job;
        w->index = i;
        w->done = 0;
        w->windowTop = -4 * MOSAIC_REACH_MAX;
        Mosaic* m = &w->mosaic;
        memset(m, 0, sizeof(*m));
        m->width = width;
        m->height = height;
        m->cfa = l[R_CFA];
        m->block = block;
        m->blockCfa = l[R_BLOCK_CFA];
        m->phaseX = l[R_PHASE_X];
        m->phaseY = l[R_PHASE_Y];
        m->identity = 1;
        for (int level = 0; level < 4; ++level) {
            m->black[level] = levels[V_BLACK + level];
            m->white[level] = levels[V_WHITE + level];
        }
        m->read = readClean;
        m->context = w;
        MosaicHot* h = &w->hot;
        memset(h, 0, sizeof(*h));
        h->block = block;
        h->cfa = l[R_CFA];
        h->blockCfa = l[R_BLOCK_CFA];
        h->phaseX = l[R_PHASE_X];
        h->phaseY = l[R_PHASE_Y];
        h->boundX = l[R_BOUND_X];
        h->boundY = l[R_BOUND_Y];
        h->boundWidth = l[R_BOUND_W];
        h->boundHeight = l[R_BOUND_H];
        for (int level = 0; level < 4; ++level) {
            h->black[level] = levels[V_BLACK + level];
            h->white[level] = levels[V_WHITE + level];
        }
        h->noiseScale = levels[V_NOISE_S];
        h->noiseOffset = levels[V_NOISE_O];
        h->read = readRaw;
        h->context = w;
    }

    // The threads start at this thread's priority, so work that can wait lowers it first.
    const qurt_thread_t self = qurt_thread_get_id();
    const int callerPriority = qurt_thread_get_priority(self);
    if (l[R_BACKGROUND]) {
        const int lowered = callerPriority + REMOSAIC_PRIORITY_DROP < 254 ? callerPriority + REMOSAIC_PRIORITY_DROP : 254;
        qurt_thread_set_priority(self, (unsigned short)lowered);
    }
    qurt_thread_t threads[REMOSAIC_WORKERS];
    Prepare prepare = {&job, &workers[0].mosaic, 0};
    int started = 0;
    if (startThread(&threads[0], prepareWorker, &prepare, workers[0].stack)) {
        joinThread(threads[0], &prepare.done);
        for (int i = 0; i < workerCount; ++i) {
            if (!startThread(&threads[i], remosaicWorker, &workers[i], workers[i].stack)) break;
            started = i + 1;
        }
        for (int i = 0; i < started; ++i) joinThread(threads[i], &workers[i].done);
    }
    if (l[R_BACKGROUND]) qurt_thread_set_priority(self, (unsigned short)callerPriority);
    if (!started) return AEE_EFAILED;
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}
