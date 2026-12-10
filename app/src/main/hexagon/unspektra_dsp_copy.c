// Copies the rows of a camera RAW plane into closely packed rows, for the frames that burst mode, multi-frame
// photos and recording keep in memory, and a region of a plane as 16-bit samples, for the viewfinder's focus
// magnifier.
#include <stdlib.h>
#include <string.h>
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#include "AEEStdErr.h"
#include "HAP_perf.h"
#include "qurt.h"
#include "unspektra_dsp.h"
#include "unspektra_dsp_mosaic.h"
#include "unspektra_dsp_rawpack.h"

// Two threads leave hardware threads to the viewfinder's DSP work, which runs at the same priority.
#define COPY_WORKERS 2
#define COPY_STACK (8 * 1024)
// Rows are handed out in bands of about this many bytes.
#define COPY_BAND_BYTES (256 * 1024)
// A plane without row padding is copied as rows of this many bytes.
#define COPY_SPAN_BYTES 4096
#define COPY_FETCH_BYTES (16 * 1024)

typedef struct {
    const uint8_t* source;
    uint8_t* output;
    size_t total;
    int rowBytes, rows, stride, bandRows, contiguous;
    // 0 copies the rows; 1 and 2 pack rows of two-byte samples as RAW10 or RAW12.
    int format, width;
    const PackPlan* plan;
    int nextRow;
} Copy;

typedef struct {
    Copy* copy;
    int done;
} CopyWorker;

// Background L2 fetch of a contiguous span, described as lines of 128 bytes.
static inline void fetchSpan(const uint8_t* address, size_t bytes) {
    size_t lines = (bytes + 127) / 128;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

// Copies a span in whole vectors: the first and last one unaligned, the ones between to aligned addresses.
static void copySpan(const uint8_t* restrict from, uint8_t* restrict to, size_t bytes) {
    if (bytes < 256) {
        memcpy(to, from, bytes);
        return;
    }
    *(HVX_UVector*)to = *(const HVX_UVector*)from;
    size_t done = 128 - ((size_t)to & 127);
    while (done + 128 <= bytes) {
        size_t end = done + COPY_FETCH_BYTES;
        if (end + COPY_FETCH_BYTES <= bytes) fetchSpan(from + end, COPY_FETCH_BYTES);
        else if (end < bytes) fetchSpan(from + end, bytes - end);
        if (end > bytes) end = bytes;
        for (; done + 128 <= end; done += 128) *(HVX_Vector*)(to + done) = *(const HVX_UVector*)(from + done);
    }
    if (done < bytes) *(HVX_UVector*)(to + bytes - 128) = *(const HVX_UVector*)(from + bytes - 128);
}

// Packs one row of width samples. Steps stop where their load or store would pass the end of the row; the rest
// is packed a group of sites at a time. Two steps per pass keep the DSP's vector units busier.
static void packRow(const Copy* c, const uint16_t* restrict from, uint8_t* restrict to) {
    int x = 0;
    if (c->plan->vector) {
        const PackPlan* plan = c->plan;
        const HVX_Vector largest = Q6_Vh_vsplat_R(c->format == 1 ? 1023 : 4095);
        const HVX_VectorPred high = packHighBytes(plan);
        const int samples = plan->samples;
        const size_t bytes = (size_t)plan->bytes;
        size_t out = 0;
        for (; x + samples + 128 <= c->width && out + bytes + 128 <= (size_t)c->rowBytes; x += 2 * samples, out += 2 * bytes) {
            const HVX_Vector first = packStep(plan, from + x, largest, c->format, high);
            const HVX_Vector second = packStep(plan, from + x + samples, largest, c->format, high);
            *(HVX_UVector*)(to + out) = first;
            *(HVX_UVector*)(to + out + bytes) = second;
        }
        for (; x + 128 <= c->width && out + 128 <= (size_t)c->rowBytes; x += samples, out += bytes)
            *(HVX_UVector*)(to + out) = packStep(plan, from + x, largest, c->format, high);
    }
    if (x < c->width) packGroups(from, to, x, c->width - x, c->format);
}

// The plan for a format, built on first use and kept. NULL when memory is short.
static __attribute__((noinline)) const PackPlan* packPlan(int format) {
    static PackPlan* plans[3];
    PackPlan* ready = __atomic_load_n(&plans[format], __ATOMIC_ACQUIRE);
    if (ready) return ready;
    PackPlan* built = memalign(128, sizeof(PackPlan));
    if (!built) return NULL;
    packPlanInit(built, format);
    if (__atomic_compare_exchange_n(&plans[format], &ready, built, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE))
        return built;
    free(built);
    return ready;
}

static void copyBands(Copy* c) {
    for (;;) {
        const int first = __atomic_fetch_add(&c->nextRow, c->bandRows, __ATOMIC_RELAXED);
        if (first >= c->rows) return;
        const int end = first + c->bandRows < c->rows ? first + c->bandRows : c->rows;
        const size_t from = (size_t)first * (size_t)c->stride, to = (size_t)first * (size_t)c->rowBytes;
        const size_t sourceRowBytes = c->format ? (size_t)c->width * 2 : (size_t)c->rowBytes;
        size_t sourceBytes = (size_t)(end - 1 - first) * (size_t)c->stride + sourceRowBytes;
        size_t outputBytes = (size_t)(end - first) * (size_t)c->rowBytes;
        if (c->contiguous) sourceBytes = outputBytes = (to + outputBytes < c->total ? to + outputBytes : c->total) - to;
        // The camera writes the plane by DMA: drop what the cache holds of these rows.
        qurt_mem_cache_clean((qurt_addr_t)(c->source + from), (qurt_size_t)sourceBytes, QURT_MEM_CACHE_INVALIDATE,
                             QURT_MEM_DCACHE);
        if (c->format) {
            for (int y = first; y < end; ++y) {
                if (y + 2 < c->rows) fetchSpan(c->source + (size_t)(y + 2) * (size_t)c->stride, (size_t)c->width * 2);
                packRow(c, (const uint16_t*)(c->source + (size_t)y * (size_t)c->stride),
                        c->output + (size_t)y * (size_t)c->rowBytes);
            }
        } else if (c->contiguous) {
            copySpan(c->source + from, c->output + to, outputBytes);
        } else {
            // Rows are shorter than a fetch span, so each row is fetched while the two before it are copied.
            fetchSpan(c->source + from, (size_t)c->rowBytes);
            if (first + 1 < c->rows) fetchSpan(c->source + from + (size_t)c->stride, (size_t)c->rowBytes);
            for (int y = first; y < end; ++y) {
                if (y + 2 < c->rows) fetchSpan(c->source + (size_t)(y + 2) * (size_t)c->stride, (size_t)c->rowBytes);
                copySpan(c->source + (size_t)y * (size_t)c->stride, c->output + (size_t)y * (size_t)c->rowBytes,
                         (size_t)c->rowBytes);
            }
        }
        // The application reads the copy from memory.
        qurt_mem_cache_clean((qurt_addr_t)(c->output + to), (qurt_size_t)outputBytes, QURT_MEM_CACHE_FLUSH,
                             QURT_MEM_DCACHE);
    }
}

static void copyWorker(void* argument) {
    CopyWorker* worker = (CopyWorker*)argument;
    copyBands(worker->copy);
    __atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// layout: row bytes, rows, source row stride, and optionally a format and the samples of a row. Row y is read
// at source + y * stride and written at output + y * row bytes. Format 0 copies the rows; 1 and 2 pack rows of
// two-byte samples as RAW10 or RAW12, clipping codes above the format's range.
int unspektra_dsp_copy_rows(remote_handle64 handle, const uint8_t* source, int sourceLength, const int* layout,
                            int layoutLength, uint8_t* output, int outputLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength != 3 && layoutLength != 5) return AEE_EBADPARM;
    const int rowBytes = layout[0], rows = layout[1], stride = layout[2];
    const int format = layoutLength == 5 ? layout[3] : 0, width = layoutLength == 5 ? layout[4] : 0;
    const int sourceRowBytes = format ? width * 2 : rowBytes;
    if (rowBytes <= 0 || rows <= 0 || format < 0 || format > 2 || (format == 0 && layoutLength == 5 && width != 0) ||
        (format && (width <= 0 || width > 32768 || width % (format == 1 ? 4 : 2) != 0 ||
                    rowBytes != width / (format == 1 ? 4 : 2) * (format == 1 ? 5 : 3))) ||
        stride < sourceRowBytes || (long long)stride * (rows - 1) + sourceRowBytes > sourceLength ||
        (long long)rowBytes * rows > outputLength)
        return AEE_EBADPARM;
    Copy c;
    memset(&c, 0, sizeof(c));
    c.source = source;
    c.output = output;
    c.total = (size_t)rowBytes * (size_t)rows;
    c.rowBytes = rowBytes;
    c.rows = rows;
    c.stride = stride;
    c.format = format;
    c.width = width;
    if (format && !(c.plan = packPlan(format))) return AEE_ENOMEMORY;
    if (!format && (stride == rowBytes || rows == 1)) {
        c.contiguous = 1;
        c.rowBytes = c.stride = COPY_SPAN_BYTES;
        c.rows = (int)((c.total + COPY_SPAN_BYTES - 1) / COPY_SPAN_BYTES);
    }
    c.bandRows = COPY_BAND_BYTES / c.rowBytes > 0 ? COPY_BAND_BYTES / c.rowBytes : 1;

    CopyWorker workers[COPY_WORKERS];
    qurt_thread_t threads[COPY_WORKERS];
    // The host makes one copy call at a time, so the worker stacks are reused between calls.
    static void* stacks[COPY_WORKERS];
    const unsigned short priority = (unsigned short)qurt_thread_get_priority(qurt_thread_get_id());
    int started = 0;
    for (int i = 1; i < COPY_WORKERS && c.rows > c.bandRows; ++i) {
        workers[i].copy = &c;
        workers[i].done = 0;
        if (!stacks[i]) stacks[i] = malloc(COPY_STACK);
        if (!stacks[i]) break;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, stacks[i]);
        qurt_thread_attr_set_stack_size(&attributes, COPY_STACK);
        qurt_thread_attr_set_priority(&attributes, priority);
        if (qurt_thread_create(&threads[i], &attributes, copyWorker, &workers[i]) != QURT_EOK) break;
        started = i;
    }
    copyBands(&c);
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&workers[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(threads[i], &status);
    }
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}

// ---- A region of a plane as 16-bit samples ----

enum {
    REGION_STRIDE, REGION_FORMAT, REGION_LOW_X, REGION_HIGH_X, REGION_LOW_Y, REGION_HIGH_Y, REGION_PERIOD,
    REGION_X, REGION_Y, REGION_WIDTH, REGION_HEIGHT, REGION_OUT_STRIDE, REGION_LAYOUT
};

static inline int regionMod(int value, int period) {
    const int remainder = value % period;
    return remainder < 0 ? remainder + period : remainder;
}

// Keeps the colour filter position of value while bringing it into [low, high].
static int regionClamp(int value, int low, int high, int period) {
    if (value >= low && value <= high) return value;
    const int phase = regionMod(value, period);
    if (value < low) {
        const int candidate = low + regionMod(phase - regionMod(low, period), period);
        return candidate <= high ? candidate : low;
    }
    const int candidate = high - regionMod(regionMod(high, period) - phase, period);
    return candidate >= low ? candidate : high;
}

// The tables that unpack a RAW10 or RAW12 row as two planes, of its even and of its odd samples. They depend
// on the format alone, so they are built on first use and kept. NULL when memory is short.
static __attribute__((noinline)) const MosaicUnpack* regionTables(int format) {
    static MosaicUnpack* tables[3];
    MosaicUnpack* ready = __atomic_load_n(&tables[format], __ATOMIC_ACQUIRE);
    if (ready) return ready;
    MosaicUnpack* built = memalign(128, sizeof(MosaicUnpack));
    if (!built) return NULL;
    mosaicUnpackInit(built, format, 2);
    if (__atomic_compare_exchange_n(&tables[format], &ready, built, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE))
        return built;
    // Another call built them meanwhile.
    free(built);
    return ready;
}

// One of the two planes a step unpacks: every second sample of the step, from its first or its second on.
static inline __attribute__((always_inline)) HVX_Vector regionPlane(HVX_Vector packed, HVX_Vector high,
                                                                    HVX_Vector low, HVX_Vector shift, int single,
                                                                    int highShift, HVX_Vector lowMask) {
    const HVX_Vector highBytes = Q6_V_vrdelta_VV(packed, high);
    const HVX_Vector lowBytes = single ? highBytes : Q6_V_vrdelta_VV(packed, low);
    return Q6_V_vor_VV(Q6_Vh_vasl_VhR(Q6_Vuh_vlsr_VuhR(highBytes, 8), highShift),
                       Q6_V_vand_VV(Q6_Vh_vlsr_VhVh(lowBytes, shift), lowMask));
}

// Writes samples first to first + count - 1 of a RAW10 or RAW12 row to out. A step unpacks whole packed groups
// as two planes and puts their samples back in order. It loads 128 bytes, which must lie before end; samples
// it cannot reach are unpacked one at a time.
static __attribute__((noinline)) void regionUnpack(const MosaicUnpack* u, int format, const uint8_t* line,
                                                   const uint8_t* end, int first, int count, uint16_t* out) {
    const int groupSites = format == 1 ? 4 : 2, groupBytes = format == 1 ? 5 : 3;
    const int last = first + count, stepSites = 2 * u->lanes, stepBytes = u->stepBytes, highShift = u->highShift;
    const int evenSingle = u->single[0], oddSingle = u->single[1];
    const HVX_Vector lowMask = Q6_Vh_vsplat_R(u->lowMask);
    const HVX_Vector evenHigh = *(const HVX_Vector*)u->high[0], evenLow = *(const HVX_Vector*)u->low[0];
    const HVX_Vector oddHigh = *(const HVX_Vector*)u->high[1], oddLow = *(const HVX_Vector*)u->low[1];
    const HVX_Vector evenShift = *(const HVX_Vector*)u->shift[0], oddShift = *(const HVX_Vector*)u->shift[1];
    int x = first;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (; x < last && (x & (groupSites - 1)); ++x) *out++ = (uint16_t)mosaicSiteCode(line, format, x);
    const uint8_t* bytes = line + (size_t)(x / groupSites) * (size_t)groupBytes;
    while (x < last && u->vector && bytes + 128 <= end) {
        const HVX_Vector packed = *(const HVX_UVector*)bytes;
        const HVX_Vector even = regionPlane(packed, evenHigh, evenLow, evenShift, evenSingle, highShift, lowMask);
        const HVX_Vector odd = regionPlane(packed, oddHigh, oddLow, oddShift, oddSingle, highShift, lowMask);
        const HVX_VectorPair sites = Q6_W_vshuff_VVR(odd, even, -2);
        const int left = last - x, done = left < stepSites ? left : stepSites;
        if (left >= 128) {
            // The samples written after the step's own are replaced by the steps that follow.
            *(HVX_UVector*)out = Q6_V_lo_W(sites);
            *(HVX_UVector*)(out + 64) = Q6_V_hi_W(sites);
        } else {
            uint16_t step[128] __attribute__((aligned(128)));
            *(HVX_Vector*)step = Q6_V_lo_W(sites);
            *(HVX_Vector*)(step + 64) = Q6_V_hi_W(sites);
            memcpy(out, step, (size_t)done * sizeof(uint16_t));
        }
        x += done;
        out += done;
        bytes += stepBytes;
    }
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (; x < last; ++x) *out++ = (uint16_t)mosaicSiteCode(line, format, x);
}

// Writes samples from up to to - 1 of a region row, each from the plane column listed for it. These are the few
// samples beside the usable columns, so the loop stays as plain as it is written.
static __attribute__((noinline)) void regionEdge(const uint8_t* line, int format, const int* columns, int from,
                                                 int to, uint16_t* target) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (int x = from; x < to; ++x) target[x] = (uint16_t)mosaicSiteCode(line, format, columns[x]);
}

// The plane column each column of the region is read from.
static __attribute__((noinline)) void regionColumns(int* columns, int width, int origin, int low, int high,
                                                    int period) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (int x = 0; x < width; ++x) columns[x] = regionClamp(origin + x, low, high, period);
}

// The first and the last plane row the rows of the region are read from.
static __attribute__((noinline)) void regionRows(int height, int origin, int low, int high, int period, int* first,
                                                 int* last) {
    int firstRow = high, lastRow = low;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (int y = 0; y < height; ++y) {
        const int row = regionClamp(origin + y, low, high, period);
        if (row < firstRow) firstRow = row;
        if (row > lastRow) lastRow = row;
    }
    *first = firstRow;
    *last = lastRow;
}

// Writes count two-byte samples to out.
static __attribute__((noinline)) void regionCopy(const uint8_t* from, int count, uint16_t* out) {
    int x = 0;
    for (; x + 64 <= count; x += 64) *(HVX_UVector*)(out + x) = *(const HVX_UVector*)(from + 2 * (size_t)x);
    if (x < count) memcpy(out + x, from + 2 * (size_t)x, (size_t)(count - x) * sizeof(uint16_t));
}

// Copies a region of a camera RAW plane as 16-bit samples, row by row. Samples outside the usable columns and
// rows repeat the nearest usable sample of the same colour filter position.
// layout: source row stride, format (0 two bytes a sample, 1 RAW10, 2 RAW12), first and last usable column,
//         first and last usable row, colour filter period, the region's first column and row, which may lie
//         outside the usable ones, its width and height, and the output's row stride in samples. When the
//         stride is wider than the region, the sample after a row repeats the row's last.
int unspektra_dsp_region(remote_handle64 handle, const uint8_t* source, int sourceLength, const int* layout,
                         int layoutLength, uint16_t* output, int outputLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength != REGION_LAYOUT) return AEE_EBADPARM;
    const int stride = layout[REGION_STRIDE], format = layout[REGION_FORMAT];
    const int lowX = layout[REGION_LOW_X], highX = layout[REGION_HIGH_X];
    const int lowY = layout[REGION_LOW_Y], highY = layout[REGION_HIGH_Y];
    const int period = layout[REGION_PERIOD], originX = layout[REGION_X], originY = layout[REGION_Y];
    const int width = layout[REGION_WIDTH], height = layout[REGION_HEIGHT], outStride = layout[REGION_OUT_STRIDE];
    if (stride <= 0 || format < 0 || format > 2 || lowX < 0 || highX < lowX || highX > 65535 || lowY < 0 ||
        highY < lowY || highY > 65535 || period < 1 || period > 16 || originX < -65536 || originX > 65535 ||
        originY < -65536 || originY > 65535 || width < 1 || width > 4096 || height < 1 || height > 4096 ||
        outStride < width || (long long)outStride * height > outputLength)
        return AEE_EBADPARM;
    // The bytes of a row up to its last usable sample.
    int high, low, shift;
    mosaicSiteBytes(format, highX, &high, &low, &shift);
    const int rowBytes = (high > low ? high : low) + 1;
    if ((long long)highY * stride + rowBytes > sourceLength) return AEE_EBADPARM;

    // Columns xa up to xb of the region are usable columns of the plane, one after the other.
    int xa = lowX - originX, xb = highX + 1 - originX;
    if (xa < 0) xa = 0;
    if (xa > width) xa = width;
    if (xb > width) xb = width;
    if (xb < xa) xb = xa;
    int* columns = malloc((size_t)width * sizeof(int));
    const MosaicUnpack* unpack = format ? regionTables(format) : NULL;
    if (!columns || (format && !unpack)) {
        free(columns);
        return AEE_ENOMEMORY;
    }
    regionColumns(columns, width, originX, lowX, highX, period);
    int firstRow, lastRow;
    regionRows(height, originY, lowY, highY, period, &firstRow, &lastRow);
    // The camera writes the plane by DMA: drop what the cache holds of the rows read.
    qurt_mem_cache_clean((qurt_addr_t)(source + (size_t)firstRow * (size_t)stride),
                         (qurt_size_t)((size_t)(lastRow - firstRow) * (size_t)stride + (size_t)rowBytes),
                         QURT_MEM_CACHE_INVALIDATE, QURT_MEM_DCACHE);

    // The bytes of a row that hold the run of usable columns, for fetching rows ahead.
    int runFrom = 0, runBytes = 0;
    if (xb > xa) {
        mosaicSiteBytes(format, originX + xa, &high, &low, &shift);
        runFrom = high < low ? high : low;
        mosaicSiteBytes(format, originX + xb - 1, &high, &low, &shift);
        runBytes = (high > low ? high : low) + 1 - runFrom;
    }
    const uint8_t* end = source + sourceLength;
    for (int y = 0; y < height; ++y) {
        if (runBytes > 0 && y + 2 < height)
            fetchSpan(source + (size_t)regionClamp(originY + y + 2, lowY, highY, period) * (size_t)stride + runFrom,
                      (size_t)runBytes);
        const uint8_t* line = source + (size_t)regionClamp(originY + y, lowY, highY, period) * (size_t)stride;
        uint16_t* target = output + (size_t)y * (size_t)outStride;
        if (xa > 0) regionEdge(line, format, columns, 0, xa, target);
        if (xb > xa) {
            if (format == 0) regionCopy(line + 2 * (size_t)(originX + xa), xb - xa, target + xa);
            else regionUnpack(unpack, format, line, end, originX + xa, xb - xa, target + xa);
        }
        if (xb < width) regionEdge(line, format, columns, xb, width, target);
        if (outStride > width) target[width] = target[width - 1];
    }
    free(columns);
    // The graphics processor reads the region from memory.
    qurt_mem_cache_clean((qurt_addr_t)output, (qurt_size_t)((size_t)outStride * (size_t)height * sizeof(uint16_t)),
                         QURT_MEM_CACHE_FLUSH, QURT_MEM_DCACHE);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}
