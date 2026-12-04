// Frame matching for the multi-frame merge, in whole numbers.
//
// A frame is matched to the reference frame on gray pyramids. Level 0 holds one value per colour period of
// the sensor and every further level is half the size. A search over whole-frame shifts at the top level is
// followed, from the top level down, by a search around every 16x16 tile that starts from the offsets found
// one level above. A frame is matched band by band. The bands, levels, tiles, search windows and the order
// in which equal distances rank are those of the merge's GPU stages, which this stands in for.
//
// A gray value is the mean of its period's sensor codes, each less its black level and divided by its range,
// times 16384 and the frame's exposure scale. It is kept within -8192..24575, so a difference fits 15 bits.
#include <stdlib.h>
#include <string.h>
#include "AEEStdErr.h"
#include "HAP_perf.h"
#include "qurt.h"
#include "unspektra_dsp.h"
#include "unspektra_dsp_mosaic.h"

#define ALIGN_WORKERS 4
#define ALIGN_STACK (32 * 1024)
// Matching runs below the viewfinder's priority so live preview cells are never held up by it.
#define ALIGN_PRIORITY_DROP 16
#define ALIGN_TILE 16
#define ALIGN_LEVELS 5
#define ALIGN_BANDS 64
// Level 0 rows a thread takes at a time, with the rows of the levels above that they alone decide.
#define ALIGN_STRIP 64
// Readable values after every pyramid level, for the vector loads that start inside it.
#define ALIGN_PAD 192
#define ALIGN_GLOBAL_RADIUS 32
#define ALIGN_GRAY_MIN (-8192)
#define ALIGN_GRAY_MAX 24575
// Squared differences count up to this difference, so the sum over a tile fits 31 bits.
#define ALIGN_SQUARE_LIMIT 2896
#define ALIGN_RADIUS_MAX 8
#define ALIGN_WINDOW (ALIGN_TILE + 2 * ALIGN_RADIUS_MAX)
#define ALIGN_CENTRES 3
// The vectors of candidate sums a tile search keeps, one for every centre, row offset and four column
// offsets: three centres of radius 4 or one of the largest radius.
#define ALIGN_FOUND 96
#define ALIGN_RANKS ((2 + ALIGN_FOUND) * 32)

// layout: the frame, then B_SIZE values per band.
enum {
    A_WIDTH,
    A_HEIGHT,
    A_STRIDE,
    A_FORMAT,  // 0 RAW16, 1 RAW10, 2 RAW12
    A_BLOCK,   // CFA block size; the colour period is twice that
    // A gray value is (the sum over its period of code * gain - A_BIAS + half) >> A_SHIFT.
    A_SHIFT,
    A_BIAS,
    A_BANDS,
    A_GAIN,  // 64 gains: row within the period * 8 + column within the period
    A_HEADER = A_GAIN + 64,
};
// B_CENTRE_X and B_CENTRE_Y are the frame's expected shift at the band's top level; align_frame searches
// around it. B_PYRAMID is where the band's gray pyramid starts in pyramid, in values.
enum { B_FIRST, B_ROWS, B_CENTRE_X, B_CENTRE_Y, B_PYRAMID, B_SIZE };
// What align_frame reports for a band: M_BEST is the whole-frame shift that matched best, counted along the
// rows of the search window, or -1 when no shift keeps half of the band in view. M_USABLE counts the shifts
// that do. Then for every shift its summed difference / 64 and the values it was summed over, 0 for a shift
// that is not usable, and T_SIZE values for every tile of level 0: its offset, the summed difference there
// and at the offsets one step to each side, -1 for a side the search did not cover.
enum { M_BEST, M_USABLE, M_HEAD };
enum { T_X, T_Y, T_BEST, T_LEFT, T_RIGHT, T_UP, T_DOWN, T_SIZE };
// align_reference reports S_SIZE values for every tile of a band's level 0: the sum of its values and of
// the differences between neighbouring values, along rows and columns.
enum { S_SUM, S_GRADIENT, S_SIZE };

typedef struct {
    int width, height, tilesX, tilesY, radius;
    int16_t* gray;
    const int16_t* reference;
} Level;

typedef struct {
    int first, rows, centreX, centreY, pyramid;
    int count;
    Level level[ALIGN_LEVELS];
    size_t entries;  // values of all levels
    int tiles;       // tiles of all levels
} Band;

typedef struct {
    int16_t* row;      // one sensor row, a plane per position in the colour period
    uint8_t* bytes;    // a packed sensor row with room after it
    HVX_Vector* sums;  // level 0 sums of the even and the odd values of a row
    void* stack;
    // The reference tile, each row four times over.
    HVX_Vector rows[ALIGN_TILE];
    // The rows of the search window at four neighbouring column offsets, a quarter of a vector each.
    HVX_Vector quads[ALIGN_WINDOW];
    // The summed differences of a tile's candidates: 32 values for every centre, row offset and four column
    // offsets, with a candidate's sum in every eighth value.
    int found[ALIGN_FOUND * 32] __attribute__((aligned(128)));
    int16_t tile[ALIGN_TILE * ALIGN_TILE + 64] __attribute__((aligned(128)));
    int16_t window[ALIGN_WINDOW * ALIGN_WINDOW + 64] __attribute__((aligned(128)));
    int lanes[32] __attribute__((aligned(128)));
} Worker;

typedef struct {
    const uint8_t* raw;
    int rawLength;
    const int* bands;
    int bandCount;
    int width, height, stride, format, block, period, shift, bias, rowBytes;
    int gain[64];
    MosaicPlanes planes;
    MosaicUnpack* unpack;
    int steps, directBytes;
    Worker* workers[ALIGN_WORKERS];
    int workerCount;
    unsigned short priority;
} Call;

// Work the threads of a call share: items are taken until none are left.
typedef struct Task {
    void (*run)(struct Task*, Worker*, int);
    const Call* call;
    int count;
    int next;
    const Band* band;
    // A level of the reference and of the frame.
    const int16_t* reference;
    const int16_t* frame;
    int width, height, tilesX, tilesY, radius;
    // The tile offsets one level above, or the whole-frame shift at the top level.
    const int* coarse;
    int coarseX, coarseY;
    int centreX, centreY;
    int absolute;
    // What buildRanks wrote for the level.
    const int* ranks;
    int* offsets;
    int* results;
    uint64_t* sums;
    int* counts;
} Task;

typedef struct {
    Task* task;
    Worker* worker;
    int done;
} Thread;

typedef struct {
    uint8_t* base;
    size_t used, size;
} Carve;

static void* carve(Carve* c, size_t bytes) {
    const size_t start = (c->used + 127) & ~(size_t)127;
    c->used = start + bytes;
    return c->used <= c->size && c->base ? c->base + start : NULL;
}

static inline int smaller(int a, int b) { return a < b ? a : b; }
static inline int larger(int a, int b) { return a > b ? a : b; }
static inline int within(int value, int low, int high) { return value < low ? low : value > high ? high : value; }

static size_t levelEntries(int width, int height) {
    return (((size_t)width * (size_t)height + 63) & ~(size_t)63) + ALIGN_PAD;
}

// The levels of a band. Returns 0 for a band too small to match.
static int bandLevels(Band* b, int width, int period) {
    int w = width / period, h = b->rows / period;
    b->count = 0;
    b->entries = 0;
    b->tiles = 0;
    while (b->count < ALIGN_LEVELS && w >= 32 && h >= 32) {
        Level* l = &b->level[b->count++];
        l->width = w;
        l->height = h;
        l->tilesX = (w + ALIGN_TILE - 1) / ALIGN_TILE;
        l->tilesY = (h + ALIGN_TILE - 1) / ALIGN_TILE;
        l->gray = NULL;
        l->reference = NULL;
        b->entries += levelEntries(w, h);
        b->tiles += l->tilesX * l->tilesY;
        w /= 2;
        h /= 2;
    }
    for (int i = 0; i < b->count; ++i) b->level[i].radius = i + 1 == b->count ? ALIGN_RADIUS_MAX : i >= 2 ? 4 : 3;
    return b->count;
}

static int bandAt(const Call* c, int index, Band* b) {
    const int* values = c->bands + index * B_SIZE;
    b->first = values[B_FIRST];
    b->rows = values[B_ROWS];
    b->centreX = values[B_CENTRE_X];
    b->centreY = values[B_CENTRE_Y];
    b->pyramid = values[B_PYRAMID];
    if (b->pyramid < 0 || b->first < 0 || b->rows < c->period || b->first % c->period || b->rows % c->period ||
        b->first > c->height - b->rows || b->centreX < -16384 || b->centreX > 16384 || b->centreY < -16384 ||
        b->centreY > 16384)
        return 0;
    return bandLevels(b, c->width, c->period) > 0;
}

// The radius of the whole-frame search at a band's top level.
static int globalRadius(const Band* b) {
    const Level* top = &b->level[b->count - 1];
    return within(smaller(top->width, top->height) / 4, 4, ALIGN_GLOBAL_RADIUS);
}

static int parse(Call* c, const uint8_t* raw, int rawLength, const int* layout, int layoutLength) {
    memset(c, 0, sizeof(*c));
    if (layoutLength < A_HEADER) return 0;
    c->raw = raw;
    c->rawLength = rawLength;
    c->width = layout[A_WIDTH];
    c->height = layout[A_HEIGHT];
    c->stride = layout[A_STRIDE];
    c->format = layout[A_FORMAT];
    c->block = layout[A_BLOCK];
    c->period = 2 * c->block;
    c->shift = layout[A_SHIFT];
    c->bias = layout[A_BIAS];
    c->bandCount = layout[A_BANDS];
    c->bands = layout + A_HEADER;
    if (c->bandCount < 1 || c->bandCount > ALIGN_BANDS || layoutLength != A_HEADER + c->bandCount * B_SIZE) return 0;
    if (c->width < 64 || c->height < 64 || c->width > 16384 || c->height > 16384 || (c->width & 1) || c->format < 0 ||
        c->format > 2 || (c->format == 1 && c->width % 4) || c->block < 1 || c->block > 4 ||
        c->height % c->period || c->shift < 1 || c->shift > 30 || c->bias < 0)
        return 0;
    c->rowBytes = c->format == 1 ? c->width / 4 * 5 : c->format == 2 ? c->width / 2 * 3 : c->width * 2;
    if (c->stride < c->rowBytes || (long long)c->stride * (c->height - 1) + c->rowBytes > rawLength) return 0;
    // The sum over a period has to fit 31 bits for any codes.
    const long long largest = c->format == 1 ? 1023 : c->format == 2 ? 4095 : 65535;
    long long reach = 0;
    for (int y = 0; y < c->period; ++y) {
        for (int x = 0; x < c->period; ++x) {
            const int gain = layout[A_GAIN + y * 8 + x];
            if (gain < 1 || gain > 65535) return 0;
            c->gain[y * 8 + x] = gain;
            reach += gain * largest;
        }
    }
    if (reach > 0x7fffffffLL) return 0;
    Band band;
    for (int i = 0; i < c->bandCount; ++i) {
        if (!bandAt(c, i, &band)) return 0;
    }
    mosaicPlanesInit(&c->planes, c->width, c->block);
    int lanes, stepBytes;
    mosaicUnpackStep(c->format, c->period, &lanes, &stepBytes);
    c->steps = (c->planes.count + lanes - 1) / lanes;
    // What the vector loads of a row's steps read from the row's start.
    c->directBytes = (c->steps - 1) * stepBytes + 128;
    return 1;
}

// The threads' memory is part of the call's own, so calls can overlap.
static void carveWorkers(Call* c, Carve* k) {
    qurt_sysenv_max_hthreads_t hardware;
    c->workerCount = ALIGN_WORKERS;
    if (qurt_sysenv_get_max_hw_threads(&hardware) == QURT_EOK && hardware.max_hthreads > 0 &&
        hardware.max_hthreads < ALIGN_WORKERS)
        c->workerCount = (int)hardware.max_hthreads;
    const size_t groups = (size_t)((c->width / c->period + 63) >> 6);
    for (int i = 0; i < c->workerCount; ++i) {
        Worker* w = carve(k, sizeof(Worker));
        int16_t* row = carve(k, (size_t)c->period * (size_t)c->planes.stride * sizeof(int16_t));
        uint8_t* bytes = carve(k, (size_t)larger(c->directBytes, c->rowBytes) + 128);
        HVX_Vector* sums = carve(k, 2 * groups * sizeof(HVX_Vector));
        void* stack = carve(k, ALIGN_STACK);
        if (!w) continue;
        w->row = row;
        w->bytes = bytes;
        w->sums = sums;
        w->stack = stack;
        c->workers[i] = w;
    }
    c->unpack = carve(k, sizeof(MosaicUnpack));
}

static void work(Task* t, Worker* w) {
    for (;;) {
        const int item = __atomic_fetch_add(&t->next, 1, __ATOMIC_RELAXED);
        if (item >= t->count) return;
        t->run(t, w, item);
    }
}

static void threadMain(void* argument) {
    Thread* thread = (Thread*)argument;
    work(thread->task, thread->worker);
    __atomic_store_n(&thread->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// Works through a task on the call's threads and returns when it is done.
static void runTask(const Call* c, Task* t) {
    Thread threads[ALIGN_WORKERS];
    qurt_thread_t ids[ALIGN_WORKERS];
    t->call = c;
    t->next = 0;
    const int wanted = smaller(t->count, c->workerCount);
    int started = 0;
    for (int i = 1; i < wanted; ++i) {
        threads[i].task = t;
        threads[i].worker = c->workers[i];
        threads[i].done = 0;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, c->workers[i]->stack);
        qurt_thread_attr_set_stack_size(&attributes, ALIGN_STACK);
        qurt_thread_attr_set_priority(&attributes, c->priority);
        if (qurt_thread_create(&ids[i], &attributes, threadMain, &threads[i]) != QURT_EOK) break;
        started = i;
    }
    work(t, c->workers[0]);
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&threads[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(ids[i], &status);
    }
}

// ---- The gray pyramid ----

// Background L2 fetch of a contiguous span, described as lines of 128 bytes.
static inline void fetchSpan(const uint8_t* address, size_t bytes) {
    size_t lines = (bytes + 127) / 128;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

static void unpackRow(const Call* c, Worker* w, int y) {
    const long long offset = (long long)y * c->stride;
    const uint8_t* packed = c->raw + offset;
    uint16_t* row = (uint16_t*)w->row;
    if (!c->unpack->vector) {
        mosaicUnpackSites(c->format, &c->planes, packed, c->width, row);
    } else if (offset + c->directBytes <= c->rawLength) {
        mosaicUnpackSteps(c->unpack, &c->planes, packed, row, c->steps);
    } else {
        // The vector loads would run past the end of the frame: unpack a copy with room after it.
        const int copied = smaller(c->rowBytes, c->directBytes);
        memcpy(w->bytes, packed, (size_t)copied);
        memset(w->bytes + copied, 0, (size_t)(c->directBytes - copied));
        mosaicUnpackSteps(c->unpack, &c->planes, w->bytes, row, c->steps);
    }
}

// One row of level 0 from the sensor rows of its colour period, the first of which is row y.
static void grayRow(const Call* c, Worker* w, int y, int16_t* out, int count) {
    const int groups = (count + 63) >> 6;
    HVX_Vector* even = w->sums;
    HVX_Vector* odd = w->sums + groups;
    for (int g = 0; g < groups; ++g) even[g] = odd[g] = Q6_V_vzero();
    // The sensor rows of the row after the next one are fetched while this one is worked on.
    if (y + 3 * c->period <= c->height)
        fetchSpan(c->raw + (size_t)(y + 2 * c->period) * (size_t)c->stride, (size_t)c->period * (size_t)c->stride);
    for (int py = 0; py < c->period; ++py) {
        unpackRow(c, w, y + py);
        for (int q = 0; q < c->period; ++q) {
            const unsigned gain = (unsigned)c->gain[py * 8 + q];
            const int gains = (int)(gain | gain << 16);
            const HVX_Vector* plane = (const HVX_Vector*)mosaicPlane(&c->planes, (uint16_t*)w->row, q);
            for (int g = 0; g < groups; ++g) {
                const HVX_VectorPair sum =
                    Q6_Wuw_vmpyacc_WuwVuhRuh(Q6_W_vcombine_VV(odd[g], even[g]), plane[g], gains);
                even[g] = Q6_V_lo_W(sum);
                odd[g] = Q6_V_hi_W(sum);
            }
        }
    }
    const HVX_Vector bias = Q6_V_vsplat_R(c->bias - (1 << (c->shift - 1)));
    const HVX_Vector low = Q6_V_vsplat_R(ALIGN_GRAY_MIN), high = Q6_V_vsplat_R(ALIGN_GRAY_MAX);
    for (int g = 0; g < groups; ++g) {
        HVX_Vector e = Q6_Vw_vasr_VwR(Q6_Vw_vsub_VwVw(even[g], bias), c->shift);
        HVX_Vector o = Q6_Vw_vasr_VwR(Q6_Vw_vsub_VwVw(odd[g], bias), c->shift);
        e = Q6_Vw_vmin_VwVw(Q6_Vw_vmax_VwVw(e, low), high);
        o = Q6_Vw_vmin_VwVw(Q6_Vw_vmax_VwVw(o, low), high);
        const HVX_Vector gray = Q6_Vh_vshuffe_VhVh(o, e);
        if ((g + 1) * 64 <= count) {
            *(HVX_UVector*)(out + g * 64) = gray;
        } else {
            *(HVX_Vector*)w->lanes = gray;
            memcpy(out + g * 64, w->lanes, (size_t)(count - g * 64) * sizeof(int16_t));
        }
    }
}

// One row of a level: the rounded means of the 2x2 values below it.
static void halveRow(Worker* w, const int16_t* above, const int16_t* below, int16_t* out, int count) {
    const HVX_Vector two = Q6_V_vsplat_R(2);
    const int ones = 0x01010101;
    for (int x = 0; x < count; x += 64, above += 128, below += 128) {
        const HVX_Vector first = Q6_Vw_vadd_VwVw(Q6_Vw_vdmpy_VhRb(*(const HVX_UVector*)above, ones),
                                                 Q6_Vw_vdmpy_VhRb(*(const HVX_UVector*)below, ones));
        const HVX_Vector second = Q6_Vw_vadd_VwVw(Q6_Vw_vdmpy_VhRb(*(const HVX_UVector*)(above + 64), ones),
                                                  Q6_Vw_vdmpy_VhRb(*(const HVX_UVector*)(below + 64), ones));
        const HVX_Vector means = Q6_Vh_vpacke_VwVw(Q6_Vw_vasr_VwR(Q6_Vw_vadd_VwVw(second, two), 2),
                                                   Q6_Vw_vasr_VwR(Q6_Vw_vadd_VwVw(first, two), 2));
        if (x + 64 <= count) {
            *(HVX_UVector*)(out + x) = means;
        } else {
            *(HVX_Vector*)w->lanes = means;
            memcpy(out + x, w->lanes, (size_t)(count - x) * sizeof(int16_t));
        }
    }
}

// A strip of a band's pyramid: rows of level 0 and the rows of every level above that they decide.
static void pyramidStrip(Task* t, Worker* w, int item) {
    const Call* c = t->call;
    const Band* b = t->band;
    const Level* base = &b->level[0];
    const int first = item * ALIGN_STRIP, end = smaller(first + ALIGN_STRIP, base->height);
    // The application wrote the frame: drop what the cache holds of the sensor rows this strip reads.
    qurt_mem_cache_clean((qurt_addr_t)(c->raw + (size_t)(b->first + first * c->period) * (size_t)c->stride),
                         (qurt_size_t)((size_t)((end - first) * c->period - 1) * (size_t)c->stride +
                                       (size_t)c->rowBytes),
                         QURT_MEM_CACHE_INVALIDATE, QURT_MEM_DCACHE);
    for (int r = first; r < end; ++r)
        grayRow(c, w, b->first + r * c->period, base->gray + (size_t)r * (size_t)base->width, base->width);
    for (int l = 1; l < b->count; ++l) {
        const Level* from = &b->level[l - 1];
        const Level* to = &b->level[l];
        const int last = end == base->height ? to->height : smaller((first + ALIGN_STRIP) >> l, to->height);
        for (int r = first >> l; r < last; ++r) {
            const int16_t* above = from->gray + (size_t)(2 * r) * (size_t)from->width;
            halveRow(w, above, above + from->width, to->gray + (size_t)r * (size_t)to->width, to->width);
        }
    }
}

static void buildPyramid(const Call* c, const Band* b) {
    Task task;
    memset(&task, 0, sizeof(task));
    task.run = pyramidStrip;
    task.band = b;
    task.count = (b->level[0].height + ALIGN_STRIP - 1) / ALIGN_STRIP;
    runTask(c, &task);
}

// ---- Tiles ----

// A 16x16 tile of a level; outside the level its nearest value repeats.
static void loadTile(const int16_t* gray, int width, int height, int x0, int y0, int16_t* tile) {
    if (x0 + ALIGN_TILE <= width && y0 + ALIGN_TILE <= height) {
        const int16_t* source = gray + (size_t)y0 * (size_t)width + x0;
        for (int y = 0; y < ALIGN_TILE; ++y, source += width)
            *(HVX_UVector*)(tile + y * ALIGN_TILE) = *(const HVX_UVector*)source;
        return;
    }
    for (int y = 0; y < ALIGN_TILE; ++y) {
        const int16_t* source = gray + (size_t)smaller(y0 + y, height - 1) * (size_t)width;
        for (int x = 0; x < ALIGN_TILE; ++x) tile[y * ALIGN_TILE + x] = source[smaller(x0 + x, width - 1)];
    }
}

// The texture of a row of reference tiles.
static void statsRow(Task* t, Worker* w, int item) {
    int* out = t->results + (size_t)item * (size_t)t->tilesX * S_SIZE;
    for (int tx = 0; tx < t->tilesX; ++tx, out += S_SIZE) {
        loadTile(t->reference, t->width, t->height, tx * ALIGN_TILE, item * ALIGN_TILE, w->tile);
        const int16_t* tile = w->tile;
        int sum = 0, gradient = 0;
        for (int y = 0; y < ALIGN_TILE; ++y) {
            for (int x = 0; x < ALIGN_TILE; ++x) {
                const int value = tile[y * ALIGN_TILE + x];
                sum += value;
                if (x + 1 < ALIGN_TILE) gradient += abs(tile[y * ALIGN_TILE + x + 1] - value);
                if (y + 1 < ALIGN_TILE) gradient += abs(tile[(y + 1) * ALIGN_TILE + x] - value);
            }
        }
        out[S_SUM] = sum;
        out[S_GRADIENT] = gradient;
    }
}

// Twice the offset of a tile one level above, the nearest tile for one outside the level.
static inline void coarseCentre(const Task* t, int cx, int cy, int* x, int* y) {
    const int* offset =
        t->coarse + 2 * (within(cy, 0, t->coarseY - 1) * t->coarseX + within(cx, 0, t->coarseX - 1));
    *x = 2 * offset[0];
    *y = 2 * offset[1];
}

// What the tile searches of a level read next to their candidates' sums, 32 values each. First what marks
// the values that hold no candidate, for four column offsets and for the last ones of a row. Then, for every
// centre, row offset and four column offsets, the candidates' ranks: equal distances rank as on the GPU,
// whose 64 threads each take every 64th candidate. Values that hold no candidate rank last.
static void buildRanks(int* table, int radius, int centres) {
    const int span = 2 * radius + 1, groups = (span + 3) >> 2;
    for (int value = 0; value < 32; ++value) {
        const int candidate = (value & 7) == 0;
        table[value] = candidate ? 0 : -1;
        table[32 + value] = candidate && 4 * (groups - 1) + (value >> 3) < span ? 0 : -1;
    }
    int* rank = table + 64;
    for (int c = 0; c < centres; ++c) {
        for (int dy = 0; dy < span; ++dy) {
            for (int g = 0; g < groups; ++g, rank += 32) {
                for (int value = 0; value < 32; ++value) {
                    const int dx = 4 * g + (value >> 3);
                    const int index = (c * span + dy) * span + dx;
                    rank[value] = (value & 7) == 0 && dx < span ? ((index & 63) << 16) | index : 0x7fffffff;
                }
            }
        }
    }
}

// The summed difference of one of a centre's candidates, from what the tile search kept.
static inline int foundAt(const int* found, int groups, int dy, int dx) {
    return found[(dy * groups + (dx >> 2)) * 32 + (dx & 3) * 8];
}

// Searches the offsets around a tile's centres for the one where the frame differs least from the reference.
// Four column offsets are compared at a time, a quarter of a vector each, and the best one is picked from
// vectors as well: a load that follows a store of the same values would wait for it.
static void matchTile(const Task* t, Worker* w, int tx, int ty) {
    const int width = t->width, height = t->height, radius = t->radius;
    const int span = 2 * radius + 1, window = ALIGN_TILE + 2 * radius, groups = (span + 3) >> 2;
    const int x0 = tx * ALIGN_TILE, y0 = ty * ALIGN_TILE;
    const HVX_VectorPred quarter = Q6_Q_vsetq_R(32), half = Q6_Q_vsetq_R(64), most = Q6_Q_vsetq_R(96);
    {
        const int16_t* source = t->reference + (size_t)y0 * (size_t)width + x0;
        int stride = width;
        if (x0 + ALIGN_TILE > width || y0 + ALIGN_TILE > height) {
            loadTile(t->reference, width, height, x0, y0, w->tile);
            source = w->tile;
            stride = ALIGN_TILE;
        }
        for (int y = 0; y < ALIGN_TILE; ++y, source += stride) {
            HVX_Vector row = Q6_V_vand_QV(quarter, *(const HVX_UVector*)source);
            row = Q6_V_vor_VV(row, Q6_V_vror_VR(row, 96));
            w->rows[y] = Q6_V_vor_VV(row, Q6_V_vror_VR(row, 64));
        }
    }

    int centreX[ALIGN_CENTRES], centreY[ALIGN_CENTRES], centres = 1;
    if (!t->coarse) {
        centreX[0] = t->centreX;
        centreY[0] = t->centreY;
    } else {
        // The offset of the tile above and of its two nearest neighbours, each searched once.
        const int cx = tx >> 1, cy = ty >> 1;
        int sideX, sideY, aboveX, aboveY;
        coarseCentre(t, cx, cy, &centreX[0], &centreY[0]);
        coarseCentre(t, (tx & 1) == 0 ? cx - 1 : cx + 1, cy, &sideX, &sideY);
        coarseCentre(t, cx, (ty & 1) == 0 ? cy - 1 : cy + 1, &aboveX, &aboveY);
        if (sideX != centreX[0] || sideY != centreY[0]) {
            centreX[centres] = sideX;
            centreY[centres++] = sideY;
        }
        if ((aboveX != centreX[0] || aboveY != centreY[0]) &&
            (centres < 2 || aboveX != centreX[1] || aboveY != centreY[1])) {
            centreX[centres] = aboveX;
            centreY[centres++] = aboveY;
        }
    }
    if (centres * span * groups > ALIGN_FOUND) centres = 1;

    const HVX_Vector limit = Q6_Vh_vsplat_R(ALIGN_SQUARE_LIMIT);
    const HVX_Vector last = Q6_V_vsplat_R(0x7fffffff);
    for (int c = 0; c < centres; ++c) {
        const int left = x0 + centreX[c] - radius, top = y0 + centreY[c] - radius;
        const int16_t* source;
        int stride;
        if (left >= 0 && top >= 0 && left + window <= width && top + window <= height) {
            source = t->frame + (size_t)top * (size_t)width + left;
            stride = width;
        } else {
            for (int y = 0; y < window; ++y) {
                const int16_t* line = t->frame + (size_t)within(top + y, 0, height - 1) * (size_t)width;
                for (int x = 0; x < window; ++x) w->window[y * window + x] = line[within(left + x, 0, width - 1)];
            }
            source = w->window;
            stride = window;
        }
        for (int g = 0; g < groups; ++g) {
            // Every row of the window from four neighbouring columns on, 16 values in a quarter each.
            const int first = 8 * g, second = (8 * g + 2 - 32) & 127, third = (8 * g + 4 - 64) & 127,
                      fourth = (8 * g + 6 - 96) & 127;
            const int16_t* line = source;
            for (int y = 0; y < window; ++y, line += stride) {
                const HVX_Vector row = *(const HVX_UVector*)line;
                w->quads[y] = Q6_V_vmux_QVV(
                    quarter, Q6_V_vror_VR(row, first),
                    Q6_V_vmux_QVV(half, Q6_V_vror_VR(row, second),
                                  Q6_V_vmux_QVV(most, Q6_V_vror_VR(row, third), Q6_V_vror_VR(row, fourth))));
            }
            const HVX_VectorPred holds =
                Q6_Q_vcmp_eq_VwVw(*(const HVX_Vector*)(t->ranks + (g + 1 == groups ? 32 : 0)), Q6_V_vzero());
            int* found = w->found + (c * span * groups + g) * 32;
            for (int dy = 0; dy < span; ++dy, found += groups * 32) {
                const HVX_Vector* rows = w->quads + dy;
                HVX_VectorPair sums = Q6_W_vcombine_VV(Q6_V_vzero(), Q6_V_vzero());
                if (t->absolute) {
                    for (int y = 0; y < ALIGN_TILE; y += 2)
                        sums = Q6_Ww_vaddacc_WwVuhVuh(sums, Q6_Vuh_vabsdiff_VhVh(w->rows[y], rows[y]),
                                                      Q6_Vuh_vabsdiff_VhVh(w->rows[y + 1], rows[y + 1]));
                } else {
                    for (int y = 0; y < ALIGN_TILE; ++y) {
                        const HVX_Vector a = Q6_Vuh_vmin_VuhVuh(Q6_Vuh_vabsdiff_VhVh(w->rows[y], rows[y]), limit);
                        sums = Q6_Wuw_vmpyacc_WuwVuhVuh(sums, a, a);
                    }
                }
                // A quarter's sum ends up in the quarter's first value.
                HVX_Vector sum = Q6_Vw_vadd_VwVw(Q6_V_lo_W(sums), Q6_V_hi_W(sums));
                sum = Q6_Vw_vadd_VwVw(sum, Q6_V_vror_VR(sum, 4));
                sum = Q6_Vw_vadd_VwVw(sum, Q6_V_vror_VR(sum, 8));
                sum = Q6_Vw_vadd_VwVw(sum, Q6_V_vror_VR(sum, 16));
                *(HVX_Vector*)found = Q6_V_vmux_QVV(holds, sum, last);
            }
        }
    }

    // The least sum, then the first in rank of the candidates that have it.
    const int count = centres * span * groups;
    HVX_Vector least = *(const HVX_Vector*)w->found;
    for (int k = 1; k < count; ++k) least = Q6_Vw_vmin_VwVw(least, *(const HVX_Vector*)(w->found + k * 32));
    for (int step = 4; step < 128; step <<= 1) least = Q6_Vw_vmin_VwVw(least, Q6_V_vror_VR(least, step));
    const int* ranks = t->ranks + 64;
    HVX_Vector winner = last;
    for (int k = 0; k < count; ++k) {
        const HVX_VectorPred here = Q6_Q_vcmp_eq_VwVw(*(const HVX_Vector*)(w->found + k * 32), least);
        winner = Q6_Vw_vmin_VwVw(winner, Q6_V_vmux_QVV(here, *(const HVX_Vector*)(ranks + k * 32), last));
    }
    for (int step = 4; step < 128; step <<= 1) winner = Q6_Vw_vmin_VwVw(winner, Q6_V_vror_VR(winner, step));
    *(HVX_Vector*)w->lanes = winner;
    const int bestAt = w->lanes[0] & 0xffff;

    const int perCentre = span * span;
    const int centre = bestAt / perCentre, place = bestAt - centre * perCentre;
    const int dy = place / span, dx = place - dy * span;
    const int tile = ty * t->tilesX + tx;
    const int x = centreX[centre] + dx - radius, y = centreY[centre] + dy - radius;
    t->offsets[2 * tile] = x;
    t->offsets[2 * tile + 1] = y;
    if (!t->results) return;
    const int* found = w->found + centre * span * groups * 32;
    int* out = t->results + (size_t)tile * T_SIZE;
    const int sideways = dx > 0 && dx < span - 1, upright = dy > 0 && dy < span - 1;
    out[T_X] = x;
    out[T_Y] = y;
    out[T_BEST] = foundAt(found, groups, dy, dx);
    out[T_LEFT] = sideways ? foundAt(found, groups, dy, dx - 1) : -1;
    out[T_RIGHT] = sideways ? foundAt(found, groups, dy, dx + 1) : -1;
    out[T_UP] = upright ? foundAt(found, groups, dy - 1, dx) : -1;
    out[T_DOWN] = upright ? foundAt(found, groups, dy + 1, dx) : -1;
}

static void matchRow(Task* t, Worker* w, int item) {
    for (int tx = 0; tx < t->tilesX; ++tx) matchTile(t, w, tx, item);
}

// ---- The whole-frame search ----

// One row of the search window: the summed difference of every shift over the part of the level where the
// frame and the reference overlap. A shift that keeps less than half of the level in view is not usable.
static void globalRow(Task* t, Worker* w, int item) {
    const int width = t->width, height = t->height, span = 2 * t->radius + 1;
    const int shiftY = t->centreY + item - t->radius;
    const int top = larger(0, -shiftY), bottom = smaller(height, height - shiftY);
    for (int i = 0; i < span; ++i) {
        const int shiftX = t->centreX + i - t->radius;
        const int left = larger(0, -shiftX), right = smaller(width, width - shiftX);
        const int columns = right - left, rows = bottom - top;
        const int id = item * span + i;
        t->sums[id] = 0;
        t->counts[id] = 0;
        if (columns <= 0 || rows <= 0 || columns * 2 < width || rows * 2 < height) continue;
        HVX_Vector total = Q6_V_vzero();
        const int whole = columns >> 6, rest = columns & 63;
        const HVX_VectorPred tail = Q6_Q_vsetq_R(rest * 2);
        for (int y = top; y < bottom; ++y) {
            const int16_t* r = t->reference + (size_t)y * (size_t)width + left;
            const int16_t* f = t->frame + (size_t)(y + shiftY) * (size_t)width + left + shiftX;
            for (int v = 0; v < whole; ++v, r += 64, f += 64)
                total = Q6_Vw_vdmpyacc_VwVhRb(
                    total, Q6_Vuh_vabsdiff_VhVh(*(const HVX_UVector*)r, *(const HVX_UVector*)f), 0x01010101);
            if (rest)
                total = Q6_Vw_vdmpyacc_VwVhRb(
                    total,
                    Q6_V_vand_QV(tail, Q6_Vuh_vabsdiff_VhVh(*(const HVX_UVector*)r, *(const HVX_UVector*)f)),
                    0x01010101);
        }
        *(HVX_Vector*)w->lanes = total;
        uint64_t sum = 0;
        for (int lane = 0; lane < 32; ++lane) sum += (uint32_t)w->lanes[lane];
        t->sums[id] = sum;
        t->counts[id] = columns * rows;
    }
}

static unsigned short lowerPriority(void) {
    const qurt_thread_t self = qurt_thread_get_id();
    const int caller = qurt_thread_get_priority(self);
    qurt_thread_set_priority(self, (unsigned short)smaller(caller + ALIGN_PRIORITY_DROP, 254));
    return (unsigned short)caller;
}

// layout: see the enums above. pyramid receives the gray pyramid of every band at the band's B_PYRAMID, level
// after level, each level padded to whole groups of 64 values plus ALIGN_PAD. tiles receives S_SIZE
// values for every tile of each band's level 0. scratch is the call's working memory: when it is too small
// the call succeeds and reports the bytes it needs as a negative time.
int unspektra_dsp_align_reference(remote_handle64 handle, const uint8_t* raw, int rawLength, const int* layout,
                                  int layoutLength, uint16_t* pyramid, int pyramidLength, int* tiles,
                                  int tilesLength, uint8_t* scratch, int scratchLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    Call c;
    if (!parse(&c, raw, rawLength, layout, layoutLength)) return AEE_EBADPARM;
    Band band;
    long long values = 0;
    for (int i = 0; i < c.bandCount; ++i) {
        bandAt(&c, i, &band);
        if ((size_t)band.pyramid + band.entries > (size_t)larger(pyramidLength, 0)) return AEE_EBADPARM;
        values += (long long)band.level[0].tilesX * band.level[0].tilesY * S_SIZE;
    }
    if (values > tilesLength) return AEE_EBADPARM;
    Carve k = {scratch, 0, scratchLength > 0 ? (size_t)scratchLength : 0};
    carveWorkers(&c, &k);
    if (k.used > k.size || !scratch) {
        *computeMicroseconds = -(int)k.used;
        return AEE_SUCCESS;
    }
    mosaicUnpackInit(c.unpack, c.format, c.period);
    const unsigned short caller = lowerPriority();
    c.priority = (unsigned short)qurt_thread_get_priority(qurt_thread_get_id());
    int* out = tiles;
    for (int i = 0; i < c.bandCount; ++i) {
        bandAt(&c, i, &band);
        int16_t* gray = (int16_t*)pyramid + band.pyramid;
        for (int l = 0; l < band.count; ++l) {
            band.level[l].gray = gray;
            gray += levelEntries(band.level[l].width, band.level[l].height);
        }
        buildPyramid(&c, &band);
        const Level* base = &band.level[0];
        Task task;
        memset(&task, 0, sizeof(task));
        task.run = statsRow;
        task.reference = base->gray;
        task.width = base->width;
        task.height = base->height;
        task.tilesX = base->tilesX;
        task.count = base->tilesY;
        task.results = out;
        runTask(&c, &task);
        out += base->tilesX * base->tilesY * S_SIZE;
        qurt_mem_cache_clean((qurt_addr_t)(pyramid + band.pyramid), (qurt_size_t)(band.entries * sizeof(int16_t)),
                             QURT_MEM_CACHE_FLUSH, QURT_MEM_DCACHE);
    }
    qurt_thread_set_priority(qurt_thread_get_id(), caller);
    qurt_mem_cache_clean((qurt_addr_t)tiles, (qurt_size_t)((size_t)values * sizeof(int)), QURT_MEM_CACHE_FLUSH,
                         QURT_MEM_DCACHE);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}

// pyramid is what align_reference wrote for the bands. matches receives, for every band, M_HEAD values,
// two values for each shift of the whole-frame search and T_SIZE values for every tile of level 0. scratch
// is used as in align_reference.
int unspektra_dsp_align_frame(remote_handle64 handle, const uint8_t* raw, int rawLength, const int* layout,
                              int layoutLength, const uint16_t* pyramid, int pyramidLength, int* matches,
                              int matchesLength, uint8_t* scratch, int scratchLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    Call c;
    if (!parse(&c, raw, rawLength, layout, layoutLength)) return AEE_EBADPARM;
    Band band;
    size_t largestEntries = 0;
    int largestTiles = 0;
    long long values = 0;
    for (int i = 0; i < c.bandCount; ++i) {
        bandAt(&c, i, &band);
        if ((size_t)band.pyramid + band.entries > (size_t)larger(pyramidLength, 0)) return AEE_EBADPARM;
        const int span = 2 * globalRadius(&band) + 1;
        if (band.entries > largestEntries) largestEntries = band.entries;
        largestTiles = larger(largestTiles, band.tiles);
        values += M_HEAD + 2LL * span * span + (long long)band.level[0].tilesX * band.level[0].tilesY * T_SIZE;
    }
    if (values > matchesLength) return AEE_EBADPARM;
    Carve k = {scratch, 0, scratchLength > 0 ? (size_t)scratchLength : 0};
    carveWorkers(&c, &k);
    const int shifts = (2 * ALIGN_GLOBAL_RADIUS + 1) * (2 * ALIGN_GLOBAL_RADIUS + 1);
    int16_t* gray = carve(&k, largestEntries * sizeof(int16_t));
    int* offsets = carve(&k, (size_t)largestTiles * 2 * sizeof(int));
    uint64_t* sums = carve(&k, (size_t)shifts * sizeof(uint64_t));
    int* counts = carve(&k, (size_t)shifts * sizeof(int));
    int* ranks = carve(&k, ALIGN_RANKS * sizeof(int));
    if (k.used > k.size || !scratch) {
        *computeMicroseconds = -(int)k.used;
        return AEE_SUCCESS;
    }
    mosaicUnpackInit(c.unpack, c.format, c.period);
    const unsigned short caller = lowerPriority();
    c.priority = (unsigned short)qurt_thread_get_priority(qurt_thread_get_id());
    int* out = matches;
    for (int i = 0; i < c.bandCount; ++i) {
        bandAt(&c, i, &band);
        const int16_t* reference = (const int16_t*)pyramid + band.pyramid;
        int16_t* level = gray;
        for (int l = 0; l < band.count; ++l) {
            const size_t size = levelEntries(band.level[l].width, band.level[l].height);
            band.level[l].gray = level;
            band.level[l].reference = reference;
            level += size;
            reference += size;
        }
        buildPyramid(&c, &band);

        const Level* top = &band.level[band.count - 1];
        const int radius = globalRadius(&band), span = 2 * radius + 1;
        Task search;
        memset(&search, 0, sizeof(search));
        search.run = globalRow;
        search.reference = top->reference;
        search.frame = top->gray;
        search.width = top->width;
        search.height = top->height;
        search.radius = radius;
        search.centreX = band.centreX;
        search.centreY = band.centreY;
        search.sums = sums;
        search.counts = counts;
        search.count = span;
        runTask(&c, &search);
        int best = -1, usable = 0;
        for (int id = 0; id < span * span; ++id) {
            out[M_HEAD + 2 * id] = (int)(sums[id] >> 6);
            out[M_HEAD + 2 * id + 1] = counts[id];
            if (!counts[id]) continue;
            ++usable;
            // The smallest mean difference; the first of equal ones.
            if (best < 0 || sums[id] * (uint64_t)counts[best] < sums[best] * (uint64_t)counts[id]) best = id;
        }
        out[M_BEST] = best;
        out[M_USABLE] = usable;
        out += M_HEAD + 2 * span * span;

        const Level* base = &band.level[0];
        const int baseTiles = base->tilesX * base->tilesY;
        if (best < 0) {
            memset(out, 0, (size_t)baseTiles * T_SIZE * sizeof(int));
        } else {
            // Tile offsets of the levels, the finest first.
            int* levelOffsets[ALIGN_LEVELS];
            int* next = offsets;
            for (int l = 0; l < band.count; ++l) {
                levelOffsets[l] = next;
                next += 2 * band.level[l].tilesX * band.level[l].tilesY;
            }
            for (int l = band.count - 1; l >= 0; --l) {
                const Level* at = &band.level[l];
                Task match;
                memset(&match, 0, sizeof(match));
                match.run = matchRow;
                match.reference = at->reference;
                match.frame = at->gray;
                match.width = at->width;
                match.height = at->height;
                match.tilesX = at->tilesX;
                match.tilesY = at->tilesY;
                match.radius = at->radius;
                if (l + 1 == band.count) {
                    match.centreX = band.centreX + best % span - radius;
                    match.centreY = band.centreY + best / span - radius;
                } else {
                    match.coarse = levelOffsets[l + 1];
                    match.coarseX = band.level[l + 1].tilesX;
                    match.coarseY = band.level[l + 1].tilesY;
                }
                buildRanks(ranks, at->radius, match.coarse ? ALIGN_CENTRES : 1);
                match.ranks = ranks;
                match.offsets = levelOffsets[l];
                // The finest level compares by absolute difference and reports its tiles.
                match.absolute = l == 0;
                match.results = l == 0 ? out : NULL;
                match.count = at->tilesY;
                runTask(&c, &match);
            }
        }
        out += baseTiles * T_SIZE;
    }
    qurt_thread_set_priority(qurt_thread_get_id(), caller);
    qurt_mem_cache_clean((qurt_addr_t)matches, (qurt_size_t)((size_t)values * sizeof(int)), QURT_MEM_CACHE_FLUSH,
                         QURT_MEM_DCACHE);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}

// ---- Pairing feature descriptors ----
//
// A panorama pairs the features of two frames by their descriptors: 128 values of 0 to 1, which arrive here
// times 16384. For every descriptor of either frame it needs the two nearest descriptors of the other frame,
// by the sum of the squared differences of their values. A descriptor's squared values sum to no more than
// 1.05 * 2^28, so a distance fits 32 bits.

#define MATCH_VALUES 128
// A step compares one descriptor with a group of 256: four vectors of 64.
#define MATCH_BLOCKS 4
#define MATCH_GROUP (64 * MATCH_BLOCKS)
#define MATCH_NONE 0x7fffffff
#define MATCH_MOST 4096
// What is kept for every descriptor of a frame, one array each: its distance to the descriptor in hand, the
// nearest and the second nearest distance so far, and the descriptors those two belong to.
enum { MATCH_DISTANCE, MATCH_BEST, MATCH_SECOND, MATCH_WINNER, MATCH_RUNNER, MATCH_KEPT };
// What a descriptor's result holds: the nearest descriptor of the other frame, its distance, the second nearest
// distance and its descriptor.
#define MATCH_RESULT 4

// Stores 32 distances and brings what is kept for their descriptors up to date. Of two descriptors at the same
// distance the earlier one ranks first.
static inline __attribute__((always_inline)) void matchKeep(HVX_Vector distance, int32_t* kept, int lanes,
                                                            HVX_Vector from) {
    HVX_Vector* const best = (HVX_Vector*)(kept + MATCH_BEST * lanes);
    HVX_Vector* const second = (HVX_Vector*)(kept + MATCH_SECOND * lanes);
    HVX_Vector* const winner = (HVX_Vector*)(kept + MATCH_WINNER * lanes);
    HVX_Vector* const runner = (HVX_Vector*)(kept + MATCH_RUNNER * lanes);
    const HVX_Vector nearest = *best, next = *second, first = *winner;
    const HVX_VectorPred nearer = Q6_Q_vcmp_gt_VwVw(nearest, distance);
    const HVX_VectorPred closer = Q6_Q_vcmp_gt_VwVw(next, distance);
    *(HVX_Vector*)kept = distance;
    *second = Q6_V_vmux_QVV(nearer, nearest, Q6_Vw_vmin_VwVw(next, distance));
    *runner = Q6_V_vmux_QVV(nearer, first, Q6_V_vmux_QVV(closer, from, *runner));
    *winner = Q6_V_vmux_QVV(nearer, from, first);
    *best = Q6_V_vmux_QVV(nearer, distance, nearest);
}

static inline __attribute__((always_inline)) void matchBlock(HVX_VectorPair sum, int32_t* kept, int lanes,
                                                             HVX_Vector from) {
    // The sums of the even descriptors are in one half of the pair and those of the odd ones in the other.
    const HVX_VectorPair order = Q6_W_vshuff_VVR(Q6_V_hi_W(sum), Q6_V_lo_W(sum), -4);
    matchKeep(Q6_V_lo_W(order), kept, lanes, from);
    matchKeep(Q6_V_hi_W(order), kept + 32, lanes, from);
}

// Compares descriptor index of one frame with a group of 256 of the other. group holds, for each of the 128
// values in turn, that value of the 256 descriptors. kept is what is kept for the group's descriptors, in
// arrays lanes apart.
static __attribute__((noinline)) void matchStep(const int16_t* one, const HVX_Vector* group, int32_t* kept,
                                                int lanes, int index) {
    HVX_VectorPair sum0 = Q6_W_vcombine_VV(Q6_V_vzero(), Q6_V_vzero());
    HVX_VectorPair sum1 = sum0, sum2 = sum0, sum3 = sum0;
    for (int k = 0; k < MATCH_VALUES; ++k, group += MATCH_BLOCKS) {
        const HVX_Vector value = Q6_Vh_vsplat_R(one[k]);
        const HVX_Vector d0 = Q6_Vh_vsub_VhVh(group[0], value), d1 = Q6_Vh_vsub_VhVh(group[1], value);
        const HVX_Vector d2 = Q6_Vh_vsub_VhVh(group[2], value), d3 = Q6_Vh_vsub_VhVh(group[3], value);
        sum0 = Q6_Ww_vmpyacc_WwVhVh(sum0, d0, d0);
        sum1 = Q6_Ww_vmpyacc_WwVhVh(sum1, d1, d1);
        sum2 = Q6_Ww_vmpyacc_WwVhVh(sum2, d2, d2);
        sum3 = Q6_Ww_vmpyacc_WwVhVh(sum3, d3, d3);
    }
    const HVX_Vector from = Q6_V_vsplat_R(index);
    matchBlock(sum0, kept, lanes, from);
    matchBlock(sum1, kept + 64, lanes, from);
    matchBlock(sum2, kept + 128, lanes, from);
    matchBlock(sum3, kept + 192, lanes, from);
}

// The two nearest of count distances, the earlier of two that are equal first.
static __attribute__((noinline)) void matchNearest(const int32_t* distances, int count, int* nearest) {
    int best = MATCH_NONE, second = MATCH_NONE, winner = -1, runner = -1;
#pragma clang loop vectorize(disable) interleave(disable)
    for (int i = 0; i < count; ++i) {
        const int distance = distances[i];
        if (distance < best) {
            second = best;
            runner = winner;
            best = distance;
            winner = i;
        } else if (distance < second) {
            second = distance;
            runner = i;
        }
    }
    nearest[0] = winner;
    nearest[1] = best;
    nearest[2] = second;
    nearest[3] = runner;
}

static __attribute__((noinline)) void matchStart(int32_t* kept, int lanes) {
#pragma clang loop vectorize(disable) interleave(disable)
    for (int i = 0; i < lanes; ++i) {
        kept[MATCH_BEST * lanes + i] = MATCH_NONE;
        kept[MATCH_SECOND * lanes + i] = MATCH_NONE;
        kept[MATCH_WINNER * lanes + i] = -1;
        kept[MATCH_RUNNER * lanes + i] = -1;
    }
}

static __attribute__((noinline)) void matchKept(const int32_t* kept, int lanes, int count, int* nearest) {
#pragma clang loop vectorize(disable) interleave(disable)
    for (int i = 0; i < count; ++i) {
        nearest[MATCH_RESULT * i] = kept[MATCH_WINNER * lanes + i];
        nearest[MATCH_RESULT * i + 1] = kept[MATCH_BEST * lanes + i];
        nearest[MATCH_RESULT * i + 2] = kept[MATCH_SECOND * lanes + i];
        nearest[MATCH_RESULT * i + 3] = kept[MATCH_RUNNER * lanes + i];
    }
}

// before: the descriptors of one frame in groups of 256, the last group filled up with zeros. A group holds,
//         for each of the 128 values in turn, that value of its 256 descriptors. It starts at a vector boundary.
// after: the descriptors of the other frame, one after the other.
// layout: how many before and how many after descriptors there are.
// nearest: four values for every after descriptor and then for every before descriptor: the nearest
//          descriptor of the other frame, its distance, the second nearest distance and its descriptor.
//          Without a second nearest those two are MATCH_NONE and -1.
int unspektra_dsp_match(remote_handle64 handle, const short* before, int beforeLength, const short* after,
                        int afterLength, const int* layout, int layoutLength, int* nearest, int nearestLength,
                        int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength != 2) return AEE_EBADPARM;
    const int beforeCount = layout[0], afterCount = layout[1];
    if (beforeCount < 1 || beforeCount > MATCH_MOST || afterCount < 1 || afterCount > MATCH_MOST) return AEE_EBADPARM;
    const int groups = (beforeCount + MATCH_GROUP - 1) / MATCH_GROUP, lanes = groups * MATCH_GROUP;
    if (beforeLength != lanes * MATCH_VALUES || afterLength != afterCount * MATCH_VALUES ||
        nearestLength != MATCH_RESULT * (beforeCount + afterCount) || ((size_t)before & 127) != 0)
        return AEE_EBADPARM;
    int32_t* kept = memalign(128, (size_t)lanes * MATCH_KEPT * sizeof(int32_t));
    if (!kept) return AEE_ENOMEMORY;
    matchStart(kept, lanes);
    const unsigned short caller = lowerPriority();
    for (int a = 0; a < afterCount; ++a) {
        const int16_t* one = after + (size_t)a * MATCH_VALUES;
        for (int g = 0; g < groups; ++g)
            matchStep(one, (const HVX_Vector*)before + (size_t)g * MATCH_VALUES * MATCH_BLOCKS,
                      kept + g * MATCH_GROUP, lanes, a);
        matchNearest(kept, beforeCount, nearest + MATCH_RESULT * a);
    }
    qurt_thread_set_priority(qurt_thread_get_id(), caller);
    matchKept(kept, lanes, beforeCount, nearest + MATCH_RESULT * afterCount);
    free(kept);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}
