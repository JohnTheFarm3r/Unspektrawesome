// Renders the small sRGB preview stored inside a saved RAW photo, in whole-number arithmetic that follows the
// application's CPU renderer to within one output level.
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#include "AEEStdErr.h"
#include "HAP_compute_res.h"
#include "HAP_perf.h"
#include "qurt.h"
#include "unspektra_dsp.h"

// Older DSP software lends its vector memory through these instead of the compute resource manager.
void* __attribute__((weak)) HAP_request_VTCM(unsigned int size, unsigned int single_page_flag);
int __attribute__((weak)) HAP_release_VTCM(void* address);
int __attribute__((weak)) HAP_query_total_VTCM(unsigned int* page_size, unsigned int* page_count);

#define PREVIEW_WORKERS 4
#define PREVIEW_STACK (32 * 1024)
// The preview runs in the time the viewfinder's DSP work leaves free.
#define PREVIEW_PRIORITY_DROP 16
#define PREVIEW_BAND_ROWS 16
#define PREVIEW_MAX_SIDE 16384
// The gamma table holds one byte per 16-bit level and one more, read with the last level's halfword.
#define PREVIEW_GAMMA_BYTES 65537
#define PREVIEW_GAMMA_ROOM (65536 + 128)
#define PREVIEW_LANES 64
// Levels are kept in sixteenths, so rounding stays well inside one step of the gamma table.
#define PREVIEW_LEVEL_BITS 4
#define PREVIEW_CLIP (65535 << PREVIEW_LEVEL_BITS)
// Brings a level up to 31 bits for a multiplication that keeps the upper half of the product.
#define PREVIEW_LEVEL_SHIFT (31 - 16 - PREVIEW_LEVEL_BITS)
#define PREVIEW_SCRATCH_VECTORS 4

enum {
    P_WIDTH, P_HEIGHT, P_STRIDE, P_FORMAT, P_COLUMNS, P_ROWS, P_CHANNEL, P_GAIN = P_CHANNEL + 4,
    P_GREEN = P_GAIN + 8, P_MATRIX, P_HEADER = P_MATRIX + 9
};

typedef struct {
    const uint8_t* raw;
    const int* rows;
    // The gamma table, in vector memory.
    const uint8_t* gamma;
    int* output;
    // For every output column, in whole vectors: the byte offsets in the copied part of a source row of the
    // two halfwords that hold its block's samples, and the shifts that bring each sample's low bits down.
    const uint16_t* first;
    const uint16_t* second;
    const uint16_t* evenShift;
    const uint16_t* oddShift;
    // The site of the 2x2 block behind red, the two greens and blue, with each channel's gain and offset.
    int site[4];
    int gain[4], offset[4];
    int green;
    int matrix[9];
    // The bytes of a source row that hold the samples, and the room a copy of them takes in vector memory.
    int spanStart, spanBytes, spanRoom;
    int stride, format, width, height;
    int nextRow;
} Preview;

typedef struct {
    Preview* preview;
    // Vector memory for copies of an output row's two source rows and for the results of the lookups.
    uint8_t* memory;
    int done;
} PreviewWorker;

typedef struct {
    uint8_t* memory;
    unsigned int context;
} VectorMemory;

// Borrows vector memory in one page, the only memory a lookup by vector reads from. A null memory means none
// was lent; supported is cleared when the DSP has none of that size to lend at all.
static VectorMemory borrowVectorMemory(unsigned int bytes, int* supported) {
    VectorMemory lent = {NULL, 0};
    compute_res_attr_t request;
    *supported = 1;
    if (HAP_compute_res_attr_init(&request) == 0) {
        if (HAP_compute_res_attr_set_vtcm_param(&request, bytes, 1) == 0) {
            lent.context = HAP_compute_res_acquire(&request, 0);
            if (lent.context) lent.memory = (uint8_t*)HAP_compute_res_attr_get_vtcm_ptr(&request);
            if (lent.context && !lent.memory) {
                HAP_compute_res_release(lent.context);
                lent.context = 0;
            }
        }
    } else if (HAP_request_VTCM && HAP_release_VTCM) {
        lent.memory = (uint8_t*)HAP_request_VTCM(bytes, 1);
    } else {
        *supported = 0;
    }
    if (!lent.memory && *supported) {
        unsigned int pageBytes = 0, pages = 0;
        if (HAP_query_total_VTCM && HAP_query_total_VTCM(&pageBytes, &pages) == 0 &&
            (unsigned long long)pageBytes * pages < bytes)
            *supported = 0;
    }
    return lent;
}

static void returnVectorMemory(VectorMemory lent) {
    if (lent.context) HAP_compute_res_release(lent.context);
    else if (lent.memory) HAP_release_VTCM(lent.memory);
}

// Background L2 fetch of a contiguous span, described as lines of 128 bytes.
static inline void fetchSpan(const uint8_t* address, size_t bytes) {
    size_t lines = (bytes + 127) / 128;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

// Copies part of a source row to vector memory.
static inline void copySpan(uint8_t* to, const uint8_t* from, int bytes) {
    int at = 0;
    for (; at + 128 <= bytes; at += 128) *(HVX_Vector*)(to + at) = *(const HVX_UVector*)(from + at);
    if (at < bytes) memcpy(to + at, from + at, (size_t)(bytes - at));
}

// The two samples of every output pixel's block in one copied source row, as 16-bit lanes.
static inline void samples(const Preview* p, const uint8_t* row, HVX_Vector* scratch, int x, HVX_Vector* even,
                           HVX_Vector* odd) {
    Q6_vgather_ARMVh(scratch, (int)row, p->spanBytes - 1, *(const HVX_Vector*)(p->first + x));
    const HVX_Vector a = scratch[0];
    Q6_vgather_ARMVh(scratch + 1, (int)row, p->spanBytes - 1, *(const HVX_Vector*)(p->second + x));
    const HVX_Vector b = scratch[1];
    if (p->format == 0) {
        *even = a;
        *odd = b;
        return;
    }
    // Packed rows: a holds the high bits of both samples, b's upper byte the low bits of the whole group.
    const int bits = p->format == 1 ? 2 : 4;
    const HVX_Vector low = Q6_Vh_vsplat_R((1 << bits) - 1), byte = Q6_Vh_vsplat_R(255);
    *even = Q6_V_vor_VV(Q6_Vh_vasl_VhR(Q6_V_vand_VV(a, byte), bits),
                        Q6_V_vand_VV(Q6_Vh_vlsr_VhVh(b, *(const HVX_Vector*)(p->evenShift + x)), low));
    *odd = Q6_V_vor_VV(Q6_Vh_vasl_VhR(Q6_Vuh_vlsr_VuhR(a, 8), bits),
                       Q6_V_vand_VV(Q6_Vh_vlsr_VhVh(b, *(const HVX_Vector*)(p->oddShift + x)), low));
}

// A channel's linear level in sixteenths, 0 to the clip level, of sensor samples in 32-bit lanes.
static inline HVX_Vector level(HVX_Vector sample, int gain, int offset) {
    const HVX_Vector scaled = Q6_Vw_vmpye_VwVuh(Q6_V_vsplat_R(gain), sample);
    const HVX_Vector value = Q6_Vw_vsub_VwVw_sat(scaled, Q6_V_vsplat_R(offset));
    return Q6_Vw_vmin_VwVw(Q6_Vw_vmax_VwVw(value, Q6_V_vzero()), Q6_V_vsplat_R(PREVIEW_CLIP));
}

// a * b / 2^31, rounded, in 32-bit lanes.
static inline HVX_Vector scale31(HVX_Vector a, HVX_Vector b) {
    return Q6_Vw_vmpyoacc_VwVwVh_s1_rnd_sat_shift(Q6_Vw_vmpye_VwVuh(a, b), a, b);
}

// One row of the colour matrix applied to levels raised to 31 bits, in 32-bit lanes.
static inline HVX_Vector mix(const int* row, HVX_Vector red, HVX_Vector green, HVX_Vector blue) {
    return Q6_Vw_vadd_VwVw(Q6_Vw_vadd_VwVw(scale31(red, Q6_V_vsplat_R(row[0])), scale31(green, Q6_V_vsplat_R(row[1]))),
                           scale31(blue, Q6_V_vsplat_R(row[2])));
}

// The output pixels of one vector of columns starting at x, from the copies of their two source rows.
static inline HVX_VectorPair renderBlock(const Preview* p, const uint8_t* upper, const uint8_t* lower,
                                         HVX_Vector* scratch, int x) {
    HVX_Vector site[4];
    samples(p, upper, scratch, x, &site[0], &site[1]);
    samples(p, lower, scratch, x, &site[2], &site[3]);
    // Even and odd pixels are worked on as two vectors of 32-bit lanes.
    HVX_Vector red[2], green[2], blue[2], mixed[3][2];
    const HVX_VectorPair r = Q6_Wuw_vzxt_Vuh(site[p->site[0]]), g1 = Q6_Wuw_vzxt_Vuh(site[p->site[1]]);
    const HVX_VectorPair g2 = Q6_Wuw_vzxt_Vuh(site[p->site[2]]), b = Q6_Wuw_vzxt_Vuh(site[p->site[3]]);
    const HVX_Vector limit = Q6_V_vsplat_R(PREVIEW_CLIP), greenGain = Q6_V_vsplat_R(p->green);
    for (int half = 0; half < 2; ++half) {
        red[half] = Q6_Vw_vasl_VwR(level(half ? Q6_V_hi_W(r) : Q6_V_lo_W(r), p->gain[0], p->offset[0]),
                                   PREVIEW_LEVEL_SHIFT);
        blue[half] = Q6_Vw_vasl_VwR(level(half ? Q6_V_hi_W(b) : Q6_V_lo_W(b), p->gain[3], p->offset[3]),
                                    PREVIEW_LEVEL_SHIFT);
        const HVX_Vector average =
            Q6_Vw_vavg_VwVw_rnd(level(half ? Q6_V_hi_W(g1) : Q6_V_lo_W(g1), p->gain[1], p->offset[1]),
                                level(half ? Q6_V_hi_W(g2) : Q6_V_lo_W(g2), p->gain[2], p->offset[2]));
        green[half] = Q6_Vw_vasl_VwR(
            Q6_Vw_vmin_VwVw(scale31(Q6_Vw_vasl_VwR(average, PREVIEW_LEVEL_SHIFT), greenGain), limit), PREVIEW_LEVEL_SHIFT);
        for (int row = 0; row < 3; ++row) mixed[row][half] = mix(p->matrix + row * 3, red[half], green[half], blue[half]);
    }
    HVX_Vector channel[3];
    const HVX_Vector byte = Q6_Vh_vsplat_R(255);
    for (int row = 0; row < 3; ++row) {
        const HVX_Vector linear = Q6_Vuh_vasr_VwVwR_rnd_sat(mixed[row][1], mixed[row][0], 12);
        Q6_vgather_ARMVh(scratch + 2, (int)p->gamma, 65535, linear);
        channel[row] = Q6_V_vand_VV(scratch[2], byte);
    }
    return Q6_W_vshuff_VVR(Q6_V_vor_VV(channel[0], Q6_Vh_vsplat_R(0xff00)),
                           Q6_V_vor_VV(channel[2], Q6_Vh_vasl_VhR(channel[1], 8)), -2);
}

static void renderBands(Preview* p, uint8_t* memory) {
    uint8_t* upper = memory;
    uint8_t* lower = memory + p->spanRoom;
    HVX_Vector* scratch = (HVX_Vector*)(memory + 2 * (size_t)p->spanRoom);
    for (;;) {
        const int first = __atomic_fetch_add(&p->nextRow, PREVIEW_BAND_ROWS, __ATOMIC_RELAXED);
        if (first >= p->height) return;
        const int end = first + PREVIEW_BAND_ROWS < p->height ? first + PREVIEW_BAND_ROWS : p->height;
        int top = p->rows[first], bottom = p->rows[first];
        for (int y = first + 1; y < end; ++y) {
            if (p->rows[y] < top) top = p->rows[y];
            if (p->rows[y] > bottom) bottom = p->rows[y];
        }
        // The application wrote the plane: drop what the cache holds of the rows this band reads.
        qurt_mem_cache_clean((qurt_addr_t)(p->raw + (size_t)top * (size_t)p->stride),
                             (qurt_size_t)((size_t)(bottom + 1 - top) * (size_t)p->stride +
                                           (size_t)(p->spanStart + p->spanBytes)),
                             QURT_MEM_CACHE_INVALIDATE, QURT_MEM_DCACHE);
        for (int y = first; y < end; ++y) {
            const uint8_t* source = p->raw + (size_t)p->rows[y] * (size_t)p->stride + p->spanStart;
            if (y + 1 < end)
                fetchSpan(p->raw + (size_t)p->rows[y + 1] * (size_t)p->stride + p->spanStart,
                          (size_t)p->stride + (size_t)p->spanBytes);
            copySpan(upper, source, p->spanBytes);
            copySpan(lower, source + p->stride, p->spanBytes);
            int* out = p->output + (size_t)y * (size_t)p->width;
            for (int x = 0; x < p->width; x += PREVIEW_LANES) {
                const HVX_VectorPair pixels = renderBlock(p, upper, lower, scratch, x);
                if (x + PREVIEW_LANES <= p->width) {
                    *(HVX_UVector*)(out + x) = Q6_V_lo_W(pixels);
                    *(HVX_UVector*)(out + x + PREVIEW_LANES / 2) = Q6_V_hi_W(pixels);
                } else {
                    HVX_Vector last[2];
                    last[0] = Q6_V_lo_W(pixels);
                    last[1] = Q6_V_hi_W(pixels);
                    memcpy(out + x, last, (size_t)(p->width - x) * sizeof(int));
                }
            }
        }
    }
}

static void previewWorker(void* argument) {
    PreviewWorker* worker = (PreviewWorker*)argument;
    renderBands(worker->preview, worker->memory);
    __atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// layout: width, height, row stride, format (0 RAW16, 1 RAW10, 2 RAW12), output columns, output rows, the
//         channel (0 red, 1 and 2 green, 3 blue) of each site of a 2x2 block, a gain and an offset for each
//         channel, the green gain, the colour matrix by rows, then the source column of every output column
//         and the source row of every output row. An output pixel is made from the 2x2 block at its source
//         column and row.
//         A channel's level in sixteenths is sample * gain / 2^16 - offset, limited to 0..65535 * 16, where
//         65535 is the clip level; the average of the two greens is multiplied by green gain / 2^20. A matrix
//         entry is its value times the clip level times 2^28.
// gamma:  the 8-bit output of every 16-bit linear level, and one more byte.
// output: one 0xAARRGGBB pixel per output column and row.
// Returns AEE_EUNSUPPORTED when the DSP has no vector memory to lend for the lookups and AEE_EITEMBUSY while
// it is lent to another program.
int unspektra_dsp_preview(remote_handle64 handle, const uint8_t* raw, int rawLength, const int* layout,
                          int layoutLength, const uint8_t* gamma, int gammaLength, int* output, int outputLength,
                          int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength < P_HEADER || gammaLength < PREVIEW_GAMMA_BYTES) return AEE_EBADPARM;
    const int width = layout[P_WIDTH], height = layout[P_HEIGHT], stride = layout[P_STRIDE];
    const int format = layout[P_FORMAT], columns = layout[P_COLUMNS], rows = layout[P_ROWS];
    if (width < 2 || height < 2 || format < 0 || format > 2 || columns <= 0 || rows <= 0 ||
        columns > PREVIEW_MAX_SIDE || rows > PREVIEW_MAX_SIDE || layoutLength != P_HEADER + columns + rows ||
        outputLength != columns * rows)
        return AEE_EBADPARM;
    const long long rowBytes = format == 1 ? ((long long)width + 3) / 4 * 5
                             : format == 2 ? ((long long)width + 1) / 2 * 3 : (long long)width * 2;
    // Samples are looked up by 16-bit offsets into their row.
    if (rowBytes > 65536 || stride < rowBytes || (long long)(height - 1) * stride + rowBytes > rawLength)
        return AEE_EBADPARM;

    Preview p;
    memset(&p, 0, sizeof(p));
    int found = 0;
    for (int site = 0; site < 4; ++site) {
        const int channel = layout[P_CHANNEL + site];
        if (channel < 0 || channel > 3) return AEE_EBADPARM;
        p.site[channel] = site;
        found |= 1 << channel;
    }
    for (int channel = 0; channel < 4; ++channel) {
        p.gain[channel] = layout[P_GAIN + channel * 2];
        p.offset[channel] = layout[P_GAIN + channel * 2 + 1];
        if (p.gain[channel] <= 0) return AEE_EBADPARM;
    }
    if (found != 15 || layout[P_GREEN] <= 0) return AEE_EBADPARM;
    p.green = layout[P_GREEN];
    memcpy(p.matrix, layout + P_MATRIX, sizeof(p.matrix));
    const int* sourceColumns = layout + P_HEADER;
    p.rows = sourceColumns + columns;
    for (int x = 0; x < columns; ++x) {
        // The two samples of a block share a group of a packed row only from an even column.
        if (sourceColumns[x] < 0 || sourceColumns[x] + 1 >= width || (format != 0 && (sourceColumns[x] & 1)))
            return AEE_EBADPARM;
    }
    for (int y = 0; y < rows; ++y)
        if (p.rows[y] < 0 || p.rows[y] + 1 >= height) return AEE_EBADPARM;

    const int padded = (columns + PREVIEW_LANES - 1) / PREVIEW_LANES * PREVIEW_LANES;
    uint16_t* tables = (uint16_t*)memalign(128, (size_t)padded * 4 * sizeof(uint16_t));
    if (!tables) return AEE_ENOMEMORY;
    uint16_t* first = tables;
    uint16_t* second = tables + padded;
    uint16_t* evenShift = tables + padded * 2;
    uint16_t* oddShift = tables + padded * 3;
    int spanStart = 65536, spanEnd = 0;
    for (int x = 0; x < padded; ++x) {
        const int column = sourceColumns[x < columns ? x : columns - 1];
        if (format == 0) {
            first[x] = (uint16_t)(column * 2);
            second[x] = (uint16_t)(column * 2 + 2);
            evenShift[x] = oddShift[x] = 0;
        } else if (format == 1) {
            const int group = (column >> 2) * 5, place = column & 3;
            first[x] = (uint16_t)(group + place);
            second[x] = (uint16_t)(group + 3);
            evenShift[x] = (uint16_t)(8 + place * 2);
            oddShift[x] = (uint16_t)(10 + place * 2);
        } else {
            const int group = (column >> 1) * 3;
            first[x] = (uint16_t)group;
            second[x] = (uint16_t)(group + 1);
            evenShift[x] = 8;
            oddShift[x] = 12;
        }
        if (first[x] < spanStart) spanStart = first[x];
        if (second[x] + 2 > spanEnd) spanEnd = second[x] + 2;
    }
    // Only the part of a row that holds samples is copied to vector memory, so offsets count from its start.
    for (int x = 0; x < padded; ++x) {
        first[x] = (uint16_t)(first[x] - spanStart);
        second[x] = (uint16_t)(second[x] - spanStart);
    }
    p.raw = raw;
    p.output = output;
    p.first = first;
    p.second = second;
    p.evenShift = evenShift;
    p.oddShift = oddShift;
    p.spanStart = spanStart;
    p.spanBytes = spanEnd - spanStart;
    p.spanRoom = (p.spanBytes + 2 + 127) / 128 * 128;
    p.stride = stride;
    p.format = format;
    p.width = columns;
    p.height = rows;

    int workerCount = PREVIEW_WORKERS;
    qurt_sysenv_max_hthreads_t hardware;
    if (qurt_sysenv_get_max_hw_threads(&hardware) == QURT_EOK && hardware.max_hthreads > 0 &&
        hardware.max_hthreads < PREVIEW_WORKERS)
        workerCount = (int)hardware.max_hthreads;
    if (rows <= PREVIEW_BAND_ROWS) workerCount = 1;
    const int workerRoom = 2 * p.spanRoom + PREVIEW_SCRATCH_VECTORS * 128;
    int supported = 1;
    const VectorMemory lent = borrowVectorMemory((unsigned int)(PREVIEW_GAMMA_ROOM + workerCount * workerRoom),
                                                 &supported);
    if (!lent.memory) {
        free(tables);
        return supported ? AEE_EITEMBUSY : AEE_EUNSUPPORTED;
    }
    memcpy(lent.memory, gamma, PREVIEW_GAMMA_BYTES);
    p.gamma = lent.memory;

    PreviewWorker workers[PREVIEW_WORKERS];
    qurt_thread_t threads[PREVIEW_WORKERS];
    // The host makes one preview call at a time, so the worker stacks are reused between calls.
    static void* stacks[PREVIEW_WORKERS];
    const qurt_thread_t self = qurt_thread_get_id();
    const int callerPriority = qurt_thread_get_priority(self);
    const int lowered = callerPriority + PREVIEW_PRIORITY_DROP < 254 ? callerPriority + PREVIEW_PRIORITY_DROP : 254;
    qurt_thread_set_priority(self, (unsigned short)lowered);
    int started = 0;
    for (int i = 1; i < workerCount; ++i) {
        workers[i].preview = &p;
        workers[i].memory = lent.memory + PREVIEW_GAMMA_ROOM + (size_t)i * (size_t)workerRoom;
        workers[i].done = 0;
        if (!stacks[i]) stacks[i] = memalign(128, PREVIEW_STACK);
        if (!stacks[i]) break;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, stacks[i]);
        qurt_thread_attr_set_stack_size(&attributes, PREVIEW_STACK);
        qurt_thread_attr_set_priority(&attributes, (unsigned short)lowered);
        if (qurt_thread_create(&threads[i], &attributes, previewWorker, &workers[i]) != QURT_EOK) break;
        started = i;
    }
    renderBands(&p, lent.memory + PREVIEW_GAMMA_ROOM);
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&workers[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(threads[i], &status);
    }
    qurt_thread_set_priority(self, (unsigned short)callerPriority);
    returnVectorMemory(lent);
    free(tables);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}
