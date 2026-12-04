// Lossless burst frame coding on the DSP. Produces the same tile streams as the CPU realtime tile codec:
// each CFA plane is predicted from the plane row above, residuals are zigzag mapped and packed in blocks
// of 16 at the bit width of the block, and a bit stream of width codes follows the payload. The frame's
// reduced copy, which pickers and thumbnails read, is sampled and coded in the same job. Frames are decoded
// from the same tile streams.
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include "AEEStdErr.h"
#include "HAP_perf.h"
#include "qurt.h"
#include "unspektra_dsp.h"
#include "unspektra_dsp_pack.h"

#define BURST_WORKERS 8
#define BURST_STACK (16 * 1024)
#define PLANE_PADDING 16
// Burst coding runs below the viewfinder's priority so live preview cells are never held up by it.
#define BURST_PRIORITY_DROP 16
#define REDUCED_BAND_ROWS 16
#define REDUCED_MAX_SIDE 768
#define DECODE_STACK (32 * 1024)
// Plane rows of at most this many vectors, for tiles up to 512 samples wide.
#define DECODE_ROW_VECTORS 4

typedef struct {
    const uint8_t* raw;
    uint8_t* output;
    int* sizes;
    int width, height, stride, format, tileWidth, tileHeight, slotBytes, columns, tiles;
    int nextTile;
} Burst;

// The reduced copy of a frame: whole CFA periods picked from the frame at even steps.
typedef struct {
    // Codes the reduced samples as a 16-bit frame of its own.
    Burst burst;
    const Burst* source;
    uint16_t* samples;
    // The frame column of every reduced column.
    int* columns;
    int period;
    int nextRow, rowsDone;
} Reduced;

typedef struct {
    Burst* burst;
    Reduced* reduced;
    int done;
} BurstWorker;

static inline uint16_t average(uint16_t a, uint16_t b) { return (uint16_t)((a & b) + ((a ^ b) >> 1)); }

static inline uint16_t zigzag(uint16_t e) { return (uint16_t)((e << 1) ^ (uint16_t)(-(e >> 15))); }

// Splits one sensor row of the tile into its even and odd CFA plane rows.
static void unpackRow(const Burst* b, int y, int x0, int count, uint16_t* restrict even, uint16_t* restrict odd) {
    const uint8_t* line = b->raw + (size_t)y * (size_t)b->stride;
    if (b->format == 1) {
        const uint8_t* restrict group = line + (x0 >> 2) * 5;
        const int whole = count >> 2;
        for (int g = 0; g < whole; ++g, group += 5) {
            const unsigned low = group[4];
            even[2 * g] = (uint16_t)(group[0] << 2 | (low & 3));
            odd[2 * g] = (uint16_t)(group[1] << 2 | ((low >> 2) & 3));
            even[2 * g + 1] = (uint16_t)(group[2] << 2 | ((low >> 4) & 3));
            odd[2 * g + 1] = (uint16_t)(group[3] << 2 | (low >> 6));
        }
    } else if (b->format == 2) {
        const uint8_t* restrict group = line + (x0 >> 1) * 3;
        const int pairs = count >> 1;
        for (int g = 0; g < pairs; ++g, group += 3) {
            even[g] = (uint16_t)(group[0] << 4 | (group[2] & 15));
            odd[g] = (uint16_t)(group[1] << 4 | (group[2] >> 4));
        }
        if (count & 1) even[pairs] = (uint16_t)(group[0] << 4 | (group[2] & 15));
    } else if (((uintptr_t)line & 1u) != 0) {
        // 16-bit loads need an even address; a row at an odd one is read byte by byte.
        const uint8_t* restrict bytes = line + x0 * 2;
        const int pairs = count >> 1;
        for (int g = 0; g < pairs; ++g) {
            even[g] = (uint16_t)(bytes[4 * g] | bytes[4 * g + 1] << 8);
            odd[g] = (uint16_t)(bytes[4 * g + 2] | bytes[4 * g + 3] << 8);
        }
        if (count & 1) even[pairs] = (uint16_t)(bytes[4 * pairs] | bytes[4 * pairs + 1] << 8);
    } else {
        const uint16_t* restrict samples = (const uint16_t*)(line + x0 * 2);
        const int pairs = count >> 1;
        for (int g = 0; g < pairs; ++g) {
            even[g] = samples[2 * g];
            odd[g] = samples[2 * g + 1];
        }
        if (count & 1) even[pairs] = samples[2 * pairs];
    }
}

// Residuals of the first plane row, each predicted from its left neighbour.
static void residualFirstRow(const uint16_t* restrict cur, int w, unsigned s, uint16_t* restrict out) {
    if (w <= 0) return;
    out[0] = zigzag((uint16_t)(cur[0] >> s));
    for (int x = 1; x < w; ++x) out[x] = zigzag((uint16_t)((cur[x] >> s) - (cur[x - 1] >> s)));
}

// Residuals of a whole plane. Rows below the first are predicted in one long pass over the plane, then the
// two end samples of every row, whose missing neighbour is the sample above, are corrected.
static void residualPlane(const uint16_t* restrict source, int w, int h, unsigned s, uint16_t* restrict out) {
    residualFirstRow(source, w, s, out);
    if (h < 2 || w < 1) return;
    const size_t n = (size_t)w * h;
    const uint16_t* restrict up = source;
    const uint16_t* restrict cur = source + w;
    uint16_t* restrict dst = out + w;
    const size_t count = n - (size_t)w;
    for (size_t i = 1; i + 1 < count; ++i) {
        const uint16_t above = (uint16_t)(up[i] >> s);
        const uint16_t sides = average((uint16_t)(up[i - 1] >> s), (uint16_t)(up[i + 1] >> s));
        dst[i] = zigzag((uint16_t)((cur[i] >> s) - average(above, sides)));
    }
    for (int y = 1; y < h; ++y) {
        const uint16_t* above = source + (size_t)(y - 1) * w;
        const uint16_t* row = source + (size_t)y * w;
        uint16_t* o = out + (size_t)y * w;
        const uint16_t a0 = (uint16_t)(above[0] >> s);
        const uint16_t r0 = w > 1 ? (uint16_t)(above[1] >> s) : a0;
        o[0] = zigzag((uint16_t)((row[0] >> s) - average(a0, average(a0, r0))));
        if (w > 1) {
            const uint16_t a1 = (uint16_t)(above[w - 1] >> s);
            const uint16_t l1 = (uint16_t)(above[w - 2] >> s);
            o[w - 1] = zigzag((uint16_t)((row[w - 1] >> s) - average(a1, average(l1, a1))));
        }
    }
}

static inline uint16_t orSamples(const uint16_t* restrict v, size_t n) {
    uint16_t acc = 0;
    for (size_t i = 0; i < n; ++i) acc |= v[i];
    return acc;
}

// Codes one tile into its output slot and returns its size.
static size_t encodeTile(const Burst* b, int tile, uint16_t* samples, uint16_t* residuals, size_t planeStride,
                         uint8_t* staging, uint64_t* widths) {
    const int x0 = (tile % b->columns) * b->tileWidth, y0 = (tile / b->columns) * b->tileHeight;
    const int tw = b->width - x0 < b->tileWidth ? b->width - x0 : b->tileWidth;
    const int th = b->height - y0 < b->tileHeight ? b->height - y0 : b->tileHeight;
    const int planeWidth[4] = {(tw + 1) / 2, tw / 2, (tw + 1) / 2, tw / 2};
    const int planeHeight[4] = {(th + 1) / 2, (th + 1) / 2, th / 2, th / 2};

    for (int r = 0; r < th; ++r) {
        const int py = r & 1, prow = r >> 1;
        uint16_t* even = samples + planeStride * (size_t)(py * 2) + (size_t)prow * planeWidth[py * 2];
        uint16_t* odd = samples + planeStride * (size_t)(py * 2 + 1) + (size_t)prow * planeWidth[py * 2 + 1];
        unpackRow(b, y0 + r, x0, tw, even, odd);
    }
    uint16_t orValue = 0;
    for (int plane = 0; plane < 4; ++plane)
        orValue |= orSamples(samples + planeStride * (size_t)plane, (size_t)planeWidth[plane] * planeHeight[plane]);
    unsigned shift = 0;
    if (orValue) {
        shift = (unsigned)__builtin_ctz(orValue);
        if (shift > 15) shift = 15;
    }

    size_t payloadBytes = 0;
    Bits header = {widths, widths, 0, 0};
    unsigned previous = 0;
    for (int plane = 0; plane < 4; ++plane) {
        const int w = planeWidth[plane], h = planeHeight[plane];
        const size_t n = (size_t)w * h;
        if (n == 0) continue;
        const uint16_t* source = samples + planeStride * (size_t)plane;
        uint16_t* u = residuals;
        residualPlane(source, w, h, shift, u);
        // The vector packer reads whole groups of 32 blocks; the samples past the plane are zero.
        const size_t blocks = (n + BLOCK - 1) / BLOCK;
        const size_t group = (blocks + 31) / 32 * 32 * BLOCK;
        for (size_t i = n; i < group; ++i) u[i] = 0;
        packBlocks(u, blocks, staging, &payloadBytes, &header, &previous);
    }
    const size_t headerBytes = finish(&header);
    uint8_t* out = b->output + (size_t)tile * (size_t)b->slotBytes;
    const uint32_t payloadLength = (uint32_t)payloadBytes;
    memcpy(out, &payloadLength, 4);
    out[4] = (uint8_t)shift;
    memcpy(out + 5, staging, payloadBytes);
    memcpy(out + 5 + payloadBytes, widths, headerBytes);
    return 5 + payloadBytes + headerBytes;
}

static void encodeTiles(Burst* b) {
    const size_t planeStride = (size_t)((b->tileWidth + 1) / 2) * ((b->tileHeight + 1) / 2) + PLANE_PADDING;
    const size_t blocks = planeStride * 4 / BLOCK + 4;
    uint16_t* samples = memalign(128, planeStride * 4 * sizeof(uint16_t));
    uint16_t* residuals = memalign(128, (planeStride + 32 * BLOCK) * sizeof(uint16_t));
    uint8_t* staging = memalign(128, (size_t)b->slotBytes + 256);
    uint64_t* widths = memalign(128, blocks + 64);
    for (;;) {
        const int tile = __atomic_fetch_add(&b->nextTile, 1, __ATOMIC_RELAXED);
        if (tile >= b->tiles) break;
        b->sizes[tile] = samples && residuals && staging && widths ?
            (int)encodeTile(b, tile, samples, residuals, planeStride, staging, widths) : -1;
    }
    free(samples);
    free(residuals);
    free(staging);
    free(widths);
}

static inline uint16_t sampleAt(const uint8_t* line, int x, int format) {
    if (format == 1) {
        const uint8_t* group = line + (size_t)(x >> 2) * 5;
        const int index = x & 3;
        return (uint16_t)(group[index] << 2 | ((group[4] >> (index * 2)) & 3));
    }
    if (format == 2) {
        const uint8_t* pair = line + (size_t)(x >> 1) * 3;
        return x & 1 ? (uint16_t)(pair[1] << 4 | pair[2] >> 4) : (uint16_t)(pair[0] << 4 | (pair[2] & 15));
    }
    return (uint16_t)(line[(size_t)x * 2] | line[(size_t)x * 2 + 1] << 8);
}

// The frame position of a reduced position along one side: its period's place among the frame's periods,
// kept inside the frame, and its own place within the period.
static inline int reducedSource(int position, int period, int side, int reducedSide) {
    int start = (int)((unsigned)(position / period) * (unsigned)side / (unsigned)(reducedSide / period)) / period *
                period;
    if (start > side - period) start = side - period;
    return start + position % period;
}

// Samples bands of the reduced copy until none are left.
static void reduceBands(Reduced* r) {
    const Burst* frame = r->source;
    const int width = r->burst.width, height = r->burst.height;
    for (;;) {
        const int first = __atomic_fetch_add(&r->nextRow, REDUCED_BAND_ROWS, __ATOMIC_RELAXED);
        if (first >= height) return;
        const int end = first + REDUCED_BAND_ROWS < height ? first + REDUCED_BAND_ROWS : height;
        for (int y = first; y < end; ++y) {
            const uint8_t* line =
                frame->raw + (size_t)reducedSource(y, r->period, frame->height, height) * (size_t)frame->stride;
            uint16_t* out = r->samples + (size_t)y * (size_t)width;
            for (int x = 0; x < width; ++x) out[x] = sampleAt(line, r->columns[x], frame->format);
        }
        __atomic_fetch_add(&r->rowsDone, end - first, __ATOMIC_RELEASE);
    }
}

// One worker's share of a frame: the reduced copy's samples first, so that they are complete long before the
// frame's own tiles are coded and the reduced tiles can follow.
static void encodeFrame(Burst* b, Reduced* r) {
    if (r) reduceBands(r);
    encodeTiles(b);
    if (!r) return;
    while (__atomic_load_n(&r->rowsDone, __ATOMIC_ACQUIRE) < r->burst.height) __asm__ __volatile__("pause(#64)");
    encodeTiles(&r->burst);
}

static void burstWorker(void* argument) {
    BurstWorker* worker = (BurstWorker*)argument;
    encodeFrame(worker->burst, worker->reduced);
    __atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// ---- Decoding ----

typedef struct {
    const uint8_t* encoded;
    // The offset and size of every tile's stream in encoded.
    const int* tiles;
    uint16_t* output;
    int width, height, tileWidth, tileHeight, columns, rows;
    int nextRow;
    int failed;
} Decode;

typedef struct {
    Decode* decode;
    int done;
} DecodeWorker;

// Working memory of one thread: the plane of a tile's even columns, a plane's residuals, and its blocks'
// widths and places in the payload.
typedef struct {
    uint16_t* plane;
    uint16_t* residuals;
    uint32_t* widths;
    uint32_t* starts;
} DecodeScratch;

static inline uint16_t unzigzag(uint16_t u) { return (uint16_t)((u >> 1) ^ (uint16_t)(-(u & 1))); }

// The first row of a plane, each sample from its left neighbour, into row.
static void decodeFirstRow(const uint16_t* u, int w, uint16_t* row) {
    uint16_t value = 0;
    for (int x = 0; x < w; ++x) {
        value = (uint16_t)(value + unzigzag(u[x]));
        row[x] = value;
    }
}

// Marks the last sample of a plane row, which has itself as its right neighbour.
static inline HVX_VectorPred rowEdge(int w) {
    const int last = (w - 1) & 63;
    return Q6_Q_and_QQn(Q6_Q_vsetq2_R(2 * last + 2), Q6_Q_vsetq_R(2 * last));
}

// Loads a row of whole vectors. Written out vector by vector: a loop here becomes a block copy, which keeps
// the row in memory instead of in registers.
static inline __attribute__((always_inline)) void loadRow(HVX_Vector* above, const uint16_t* row, const int vectors) {
    const HVX_Vector* in = (const HVX_Vector*)row;
    above[0] = in[0];
    if (vectors > 1) above[1] = in[1];
    if (vectors > 2) above[2] = in[2];
    if (vectors > 3) above[3] = in[3];
}

// The row below the one in above, which it replaces: each sample is the average of the sample above and the
// average of that one's two neighbours, plus its residual. vectors and whole, set when the residuals of a row
// start on a vector boundary, are constants where this is inlined, so that a row stays in registers from one
// row to the next and is never read back from memory right after it was stored. The row is also written to
// store, if given.
static inline __attribute__((always_inline)) void decodeRow(HVX_Vector* above, const uint16_t* residual,
                                                             HVX_Vector* store, const int vectors, const int whole,
                                                             HVX_VectorPred edge) {
    const HVX_Vector one = Q6_Vh_vsplat_R(1), zero = Q6_V_vzero();
    // The first sample of a row has itself as its left neighbour.
    HVX_Vector before = Q6_V_vror_VR(above[0], 2);
    for (int k = 0; k < vectors; ++k) {
        const HVX_Vector up = above[k];
        const HVX_Vector left = Q6_V_vlalign_VVR(up, before, 2);
        HVX_Vector right = Q6_V_valign_VVR(k + 1 < vectors ? above[k + 1] : up, up, 2);
        if (k + 1 == vectors) right = Q6_V_vmux_QVV(edge, up, right);
        const uint16_t* in = residual + 64 * k;
        const HVX_Vector r = whole ? *(const HVX_Vector*)in : *(const HVX_UVector*)in;
        const HVX_Vector delta = Q6_V_vxor_VV(Q6_Vuh_vlsr_VuhR(r, 1), Q6_Vh_vsub_VhVh(zero, Q6_V_vand_VV(r, one)));
        const HVX_Vector row = Q6_Vh_vadd_VhVh(Q6_Vuh_vavg_VuhVuh(up, Q6_Vuh_vavg_VuhVuh(left, right)), delta);
        above[k] = row;
        if (store) store[k] = row;
        before = up;
    }
}

// Rebuilds the plane of a tile's even columns from its residuals, into rows of whole vectors.
static inline __attribute__((always_inline)) void decodeEvenPlane(const uint16_t* u, int w, int h, uint16_t* plane,
                                                                   const int vectors, const int whole) {
    const HVX_VectorPred edge = rowEdge(w);
    HVX_Vector above[DECODE_ROW_VECTORS];
    decodeFirstRow(u, w, plane);
    loadRow(above, plane, vectors);
    for (int y = 1; y < h; ++y)
        decodeRow(above, u + (size_t)y * (size_t)w, (HVX_Vector*)(plane + (size_t)y * (size_t)(64 * vectors)), vectors,
                  whole, edge);
}

// Writes one vector of a frame row at slot + at, which is a vector boundary. The row covers the bytes from
// begin to end, counted from slot; a vector reaching past either is written under a mask, as its other
// bytes belong to the neighbouring tiles.
static inline __attribute__((always_inline)) void storeRowVector(uint8_t* slot, size_t at, size_t begin, size_t end,
                                                                  HVX_Vector samples) {
    if (at >= end) return;
    if (at >= begin && at + 128 <= end) {
        *(HVX_Vector*)(slot + at) = samples;
        return;
    }
    HVX_VectorPred inside = Q6_Q_vsetq2_R(at + 128 <= end ? 128 : (int)(end - at));
    if (at < begin) inside = Q6_Q_and_QQn(inside, Q6_Q_vsetq_R((int)(begin - at)));
    Q6_vmem_QRIV(inside, (HVX_Vector*)(slot + at), samples);
}

// Rebuilds the plane of a tile's odd columns row by row and writes each row to the frame with the row of
// the even columns beside it: the two rows side by side, with the zero bits every sample of the tile shares
// put back. Rows are written as whole aligned vectors.
static inline __attribute__((always_inline)) void decodeOddPlane(const uint16_t* u, int w, int h, const uint16_t* even,
                                                                  uint16_t* out, size_t step, unsigned shift,
                                                                  const int vectors, const int whole) {
    const HVX_VectorPred edge = rowEdge(w);
    HVX_Vector above[DECODE_ROW_VECTORS];
    uint16_t start[64 * DECODE_ROW_VECTORS] __attribute__((aligned(128)));
    decodeFirstRow(u, w, start);
    loadRow(above, start, vectors);
    for (int y = 0; y < h; ++y) {
        if (y) decodeRow(above, u + (size_t)y * (size_t)w, 0, vectors, whole, edge);
        const HVX_Vector* evenRow = (const HVX_Vector*)(even + (size_t)y * (size_t)(64 * vectors));
        uint16_t* row = out + (size_t)y * step;
        const size_t begin = (size_t)row & 127, end = begin + 4 * (size_t)w;
        uint8_t* slot = (uint8_t*)row - begin;
        // The samples are moved up by the bytes between the vector boundary and the row's start.
        HVX_Vector previous = Q6_V_vzero();
        size_t at = 0;
        for (int k = 0; k < vectors; ++k) {
            const HVX_VectorPair pair = Q6_W_vshuff_VVR(above[k], evenRow[k], -2);
            const HVX_Vector low = Q6_Vh_vasl_VhR(Q6_V_lo_W(pair), (int)shift);
            const HVX_Vector high = Q6_Vh_vasl_VhR(Q6_V_hi_W(pair), (int)shift);
            storeRowVector(slot, at, begin, end, Q6_V_vlalign_VVR(low, previous, (int)begin));
            storeRowVector(slot, at + 128, begin, end, Q6_V_vlalign_VVR(high, low, (int)begin));
            previous = high;
            at += 256;
        }
        storeRowVector(slot, at, begin, end, Q6_V_vlalign_VVR(previous, previous, (int)begin));
    }
}

// A version of both for every number of vectors in a row, with and without whole rows of residuals. Each is
// a function of its own, so that the rows it works on fit the vector registers.
#define DECODE_PLANE_VERSION(vectors, whole)                                                       \
    static __attribute__((noinline)) void evenPlane##vectors##whole(const uint16_t* u, int w, int h, \
                                                                    uint16_t* plane) {             \
        decodeEvenPlane(u, w, h, plane, vectors, whole);                                           \
    }                                                                                              \
    static __attribute__((noinline)) void oddPlane##vectors##whole(const uint16_t* u, int w, int h, \
                                                                   const uint16_t* even, uint16_t* out, \
                                                                   size_t step, unsigned shift) {  \
        decodeOddPlane(u, w, h, even, out, step, shift, vectors, whole);                           \
    }
DECODE_PLANE_VERSION(1, 0)
DECODE_PLANE_VERSION(1, 1)
DECODE_PLANE_VERSION(2, 0)
DECODE_PLANE_VERSION(2, 1)
DECODE_PLANE_VERSION(3, 0)
DECODE_PLANE_VERSION(3, 1)
DECODE_PLANE_VERSION(4, 0)
DECODE_PLANE_VERSION(4, 1)
#undef DECODE_PLANE_VERSION

#define DECODE_PLANE(vectors, whole)                                                               \
    if (even) evenPlane##vectors##whole(s->residuals, w, h, s->plane);                             \
    else oddPlane##vectors##whole(s->residuals, w, h, s->plane, out, step, shift)

// Decodes one tile into the frame. Returns 0 when its stream is not a complete realtime tile.
static int decodeTile(const Decode* d, int tile, const DecodeScratch* s) {
    const int x0 = (tile % d->columns) * d->tileWidth, y0 = (tile / d->columns) * d->tileHeight;
    const int tw = d->width - x0 < d->tileWidth ? d->width - x0 : d->tileWidth;
    const int th = d->height - y0 < d->tileHeight ? d->height - y0 : d->tileHeight;
    // Frames and tiles have even sides, so the four planes of a tile are the same size.
    const int w = tw / 2, h = th / 2;
    const int rowVectors = (w + 63) / 64, wholeRows = (w & 63) == 0;
    const uint8_t* in = d->encoded + d->tiles[2 * tile];
    const size_t size = (size_t)d->tiles[2 * tile + 1];
    uint32_t payloadBytes;
    memcpy(&payloadBytes, in, 4);
    const unsigned shift = in[4];
    if (payloadBytes > size - 5 || shift > 15) return 0;
    const uint8_t* payload = in + 5;
    const uint8_t* fetched = payload;
    fetchSpan(payload + payloadBytes, size - 5 - payloadBytes);
    WidthBits header;
    widthBitsInit(&header, payload + payloadBytes, size - 5 - payloadBytes);
    size_t at = 0;
    unsigned previous = 0;
    const size_t blocks = ((size_t)w * (size_t)h + BLOCK - 1) / BLOCK;
    const size_t step = 2 * (size_t)d->width;
    for (int plane = 0; plane < 4; ++plane) {
        const int even = (plane & 1) == 0;
        uint16_t* out = d->output + (size_t)(y0 + (plane >> 1)) * (size_t)d->width + x0;
        if (!readWidths(&header, &previous, blocks, payloadBytes, &at, s->widths, s->starts)) return 0;
        unpackBlocks(payload, payload + payloadBytes, &fetched, s->widths, s->starts, blocks, s->residuals);
        switch (2 * rowVectors + wholeRows) {
            case 2: DECODE_PLANE(1, 0); break;
            case 3: DECODE_PLANE(1, 1); break;
            case 4: DECODE_PLANE(2, 0); break;
            case 5: DECODE_PLANE(2, 1); break;
            case 6: DECODE_PLANE(3, 0); break;
            case 7: DECODE_PLANE(3, 1); break;
            case 8: DECODE_PLANE(4, 0); break;
            default: DECODE_PLANE(4, 1); break;
        }
    }
    return at == payloadBytes;
}

#undef DECODE_PLANE

// Decodes rows of tiles until none are left. The samples of a finished row of tiles are written out of the
// cache, for the application to read from memory.
static void decodeRows(Decode* d) {
    const size_t w = (size_t)(d->tileWidth / 2), h = (size_t)(d->tileHeight / 2);
    const size_t blocks = (w * h + BLOCK - 1) / BLOCK + 32;
    DecodeScratch s;
    s.plane = memalign(128, h * ((w + 63) & ~(size_t)63) * sizeof(uint16_t));
    s.residuals = memalign(128, (w * h + 2 * 32 * BLOCK) * sizeof(uint16_t));
    s.widths = memalign(128, blocks * sizeof(uint32_t));
    s.starts = memalign(128, blocks * sizeof(uint32_t));
    const int ready = s.plane && s.residuals && s.widths && s.starts;
    while (!__atomic_load_n(&d->failed, __ATOMIC_RELAXED)) {
        const int row = __atomic_fetch_add(&d->nextRow, 1, __ATOMIC_RELAXED);
        if (row >= d->rows) break;
        int decoded = ready;
        for (int column = 0; decoded && column < d->columns; ++column)
            decoded = decodeTile(d, row * d->columns + column, &s);
        if (!decoded) {
            __atomic_store_n(&d->failed, 1, __ATOMIC_RELAXED);
            break;
        }
        const int y0 = row * d->tileHeight;
        const int rows = d->height - y0 < d->tileHeight ? d->height - y0 : d->tileHeight;
        qurt_mem_cache_clean((qurt_addr_t)(d->output + (size_t)y0 * (size_t)d->width),
                             (qurt_size_t)((size_t)rows * (size_t)d->width * sizeof(uint16_t)), QURT_MEM_CACHE_FLUSH,
                             QURT_MEM_DCACHE);
    }
    free(s.plane);
    free(s.residuals);
    free(s.widths);
    free(s.starts);
}

static void decodeWorker(void* argument) {
    DecodeWorker* worker = (DecodeWorker*)argument;
    decodeRows(worker->decode);
    __atomic_store_n(&worker->done, 1, __ATOMIC_RELEASE);
    qurt_thread_exit(0);
}

// Decodes a frame of realtime tiles into 16-bit samples, identical to the CPU decoder.
// layout: width, height, tile width, tile height, tile count, then the offset and size of every tile's stream
//         in encoded, in row order. encoded must be readable 128 bytes past the last tile. The frame and its
//         tiles have even sides and tiles are at most 512 samples wide.
int unspektra_dsp_burst_decode(remote_handle64 handle, const uint8_t* encoded, int encodedLength, const int* layout,
                               int layoutLength, uint16_t* output, int outputLength, int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength < 5) return AEE_EBADPARM;
    Decode d;
    memset(&d, 0, sizeof(d));
    d.encoded = encoded;
    d.tiles = layout + 5;
    d.output = output;
    d.width = layout[0];
    d.height = layout[1];
    d.tileWidth = layout[2];
    d.tileHeight = layout[3];
    const int count = layout[4];
    if (d.width < 2 || d.height < 2 || d.width > 32768 || d.height > 32768 || ((d.width | d.height) & 1) ||
        d.tileWidth < 16 || d.tileWidth > 128 * DECODE_ROW_VECTORS || d.tileHeight < 2 || d.tileHeight > 1024 ||
        ((d.tileWidth | d.tileHeight) & 1) || (long long)d.width * d.height > outputLength || ((size_t)output & 1))
        return AEE_EBADPARM;
    d.columns = (d.width + d.tileWidth - 1) / d.tileWidth;
    d.rows = (d.height + d.tileHeight - 1) / d.tileHeight;
    if (count != d.columns * d.rows || layoutLength != 5 + 2 * count) return AEE_EBADPARM;
    for (int tile = 0; tile < count; ++tile) {
        const long long offset = d.tiles[2 * tile], size = d.tiles[2 * tile + 1];
        if (offset < 0 || size < 5 || offset + size + 128 > encodedLength) return AEE_EBADPARM;
    }

    DecodeWorker workers[BURST_WORKERS];
    qurt_thread_t threads[BURST_WORKERS];
    // The host makes one decode call at a time, so the worker stacks are reused between calls.
    static void* stacks[BURST_WORKERS];
    const qurt_thread_t self = qurt_thread_get_id();
    const int callerPriority = qurt_thread_get_priority(self);
    const int lowered = callerPriority + BURST_PRIORITY_DROP < 254 ? callerPriority + BURST_PRIORITY_DROP : 254;
    qurt_thread_set_priority(self, (unsigned short)lowered);
    const unsigned short priority = (unsigned short)qurt_thread_get_priority(self);
    // One worker per hardware thread, and no more than there are rows of tiles.
    qurt_sysenv_max_hthreads_t hardware;
    int workerCount = 4;
    if (qurt_sysenv_get_max_hw_threads(&hardware) == QURT_EOK && hardware.max_hthreads > 0)
        workerCount = hardware.max_hthreads < BURST_WORKERS ? (int)hardware.max_hthreads : BURST_WORKERS;
    if (workerCount > d.rows) workerCount = d.rows;
    int started = 0;
    for (int i = 1; i < workerCount; ++i) {
        workers[i].decode = &d;
        workers[i].done = 0;
        if (!stacks[i]) stacks[i] = malloc(DECODE_STACK);
        if (!stacks[i]) break;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, stacks[i]);
        qurt_thread_attr_set_stack_size(&attributes, DECODE_STACK);
        qurt_thread_attr_set_priority(&attributes, priority);
        if (qurt_thread_create(&threads[i], &attributes, decodeWorker, &workers[i]) != QURT_EOK) break;
        started = i;
    }
    decodeRows(&d);
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&workers[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(threads[i], &status);
    }
    qurt_thread_set_priority(self, (unsigned short)callerPriority);
    if (d.failed) return AEE_EFAILED;
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);
    return AEE_SUCCESS;
}

// ---- Encoding entry ----

// layout: width, height, row stride, format (0 RAW16, 1 RAW10, 2 RAW12), tile width, tile height, slot bytes,
//         CFA period, reduced width, reduced height.
// Tile i is written at output + i * slot bytes; sizes[i] is its length, or -1 when it could not be coded.
// When the reduced size differs from the frame's, the tiles of the reduced copy follow the frame's tiles.
int unspektra_dsp_burst_encode(remote_handle64 handle, const uint8_t* raw, int rawLength, const int* layout,
                               int layoutLength, uint8_t* output, int outputLength, int* sizes, int sizesLength,
                               int* computeMicroseconds) {
    const uint64_t startedUs = HAP_perf_get_time_us();
    (void)handle;
    if (layoutLength != 10) return AEE_EBADPARM;
    Burst b;
    memset(&b, 0, sizeof(b));
    b.raw = raw;
    b.output = output;
    b.sizes = sizes;
    b.width = layout[0];
    b.height = layout[1];
    b.stride = layout[2];
    b.format = layout[3];
    b.tileWidth = layout[4];
    b.tileHeight = layout[5];
    b.slotBytes = layout[6];
    if (b.width < 2 || b.height < 2 || b.format < 0 || b.format > 2 || (b.format == 1 && b.width % 4) ||
        b.tileWidth < 4 || b.tileHeight < 2 || b.tileWidth % 4 || b.slotBytes < 64)
        return AEE_EBADPARM;
    const long long rowBytes = b.format == 1 ? (long long)b.width / 4 * 5 :
        b.format == 2 ? ((long long)b.width + 1) / 2 * 3 : (long long)b.width * 2;
    if (b.stride < rowBytes || (long long)b.stride * (b.height - 1) + rowBytes > rawLength) return AEE_EBADPARM;
    b.columns = (b.width + b.tileWidth - 1) / b.tileWidth;
    b.tiles = b.columns * ((b.height + b.tileHeight - 1) / b.tileHeight);
    // Every tile slot must hold the largest possible tile, including 8 bytes of writer slack.
    const size_t planeStride = (size_t)((b.tileWidth + 1) / 2) * ((b.tileHeight + 1) / 2);
    const size_t maximum = 5 + (planeStride * 4 / BLOCK + 4) * (2 * BLOCK + 1) + 64;
    Reduced reduced;
    memset(&reduced, 0, sizeof(reduced));
    const int period = layout[7], reducedWidth = layout[8], reducedHeight = layout[9];
    const int shrink = reducedWidth != b.width || reducedHeight != b.height;
    if (shrink) {
        if (period < 2 || period > 16 || (period & 1) || reducedWidth < period || reducedHeight < period ||
            reducedWidth > b.width || reducedHeight > b.height || reducedWidth > REDUCED_MAX_SIDE ||
            reducedHeight > REDUCED_MAX_SIDE || reducedWidth % period || reducedHeight % period ||
            b.width < period || b.height < period)
            return AEE_EBADPARM;
        reduced.burst = b;
        reduced.burst.width = reducedWidth;
        reduced.burst.height = reducedHeight;
        reduced.burst.stride = reducedWidth * 2;
        reduced.burst.format = 0;
        reduced.burst.columns = (reducedWidth + b.tileWidth - 1) / b.tileWidth;
        reduced.burst.tiles = reduced.burst.columns * ((reducedHeight + b.tileHeight - 1) / b.tileHeight);
        reduced.burst.output = output + (size_t)b.tiles * (size_t)b.slotBytes;
        reduced.burst.sizes = sizes + b.tiles;
        reduced.source = &b;
        reduced.period = period;
    }
    const int allTiles = b.tiles + reduced.burst.tiles;
    if ((size_t)b.slotBytes < maximum || (long long)allTiles * b.slotBytes > outputLength || sizesLength < allTiles)
        return AEE_EBADPARM;
    if (shrink) {
        reduced.samples = memalign(128, (size_t)reducedWidth * (size_t)reducedHeight * sizeof(uint16_t) + 128);
        reduced.columns = malloc((size_t)reducedWidth * sizeof(int));
        if (reduced.samples && reduced.columns) {
            reduced.burst.raw = (const uint8_t*)reduced.samples;
            for (int x = 0; x < reducedWidth; ++x)
                reduced.columns[x] = reducedSource(x, period, b.width, reducedWidth);
        } else {
            // Without memory for its samples the reduced copy is left to the caller.
            for (int tile = 0; tile < reduced.burst.tiles; ++tile) reduced.burst.sizes[tile] = -1;
        }
    }
    Reduced* const copy = shrink && reduced.burst.raw ? &reduced : NULL;

    BurstWorker workers[BURST_WORKERS];
    qurt_thread_t threads[BURST_WORKERS];
    // The host makes one burst call at a time, so the worker stacks are reused between calls.
    static void* stacks[BURST_WORKERS];
    const qurt_thread_t self = qurt_thread_get_id();
    const int callerPriority = qurt_thread_get_priority(self);
    const int lowered = callerPriority + BURST_PRIORITY_DROP < 254 ? callerPriority + BURST_PRIORITY_DROP : 254;
    qurt_thread_set_priority(self, (unsigned short)lowered);
    const unsigned short priority = (unsigned short)qurt_thread_get_priority(self);
    // One worker per hardware thread.
    qurt_sysenv_max_hthreads_t hardware;
    int workerCount = 4;
    if (qurt_sysenv_get_max_hw_threads(&hardware) == QURT_EOK && hardware.max_hthreads > 0)
        workerCount = hardware.max_hthreads < BURST_WORKERS ? (int)hardware.max_hthreads : BURST_WORKERS;
    int started = 0;
    for (int i = 1; i < workerCount; ++i) {
        workers[i].burst = &b;
        workers[i].reduced = copy;
        workers[i].done = 0;
        if (!stacks[i]) stacks[i] = malloc(BURST_STACK);
        if (!stacks[i]) break;
        qurt_thread_attr_t attributes;
        qurt_thread_attr_init(&attributes);
        qurt_thread_attr_set_stack_addr(&attributes, stacks[i]);
        qurt_thread_attr_set_stack_size(&attributes, BURST_STACK);
        qurt_thread_attr_set_priority(&attributes, priority);
        if (qurt_thread_create(&threads[i], &attributes, burstWorker, &workers[i]) != QURT_EOK) break;
        started = i;
    }
    encodeFrame(&b, copy);
    for (int i = 1; i <= started; ++i) {
        while (!__atomic_load_n(&workers[i].done, __ATOMIC_ACQUIRE)) __asm__ __volatile__("pause(#64)");
        int status = 0;
        qurt_thread_join(threads[i], &status);
    }
    qurt_thread_set_priority(self, (unsigned short)callerPriority);
    free(reduced.samples);
    free(reduced.columns);
    qurt_mem_cache_clean((qurt_addr_t)output, (qurt_size_t)((size_t)allTiles * b.slotBytes), QURT_MEM_CACHE_FLUSH,
                         QURT_MEM_DCACHE);
    *computeMicroseconds = (int)(HAP_perf_get_time_us() - startedUs);

    return AEE_SUCCESS;
}
