// Block packing for the burst tile coder: blocks of 16 residuals are written at the bit width of the
// block, LSB first, with a bit stream of width codes alongside. Unpacking reverses each step.
#ifndef UNSPEKTRA_DSP_PACK_H
#define UNSPEKTRA_DSP_PACK_H

#include <stddef.h>
#include <stdint.h>
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>

#define BLOCK 16

static inline unsigned bitWidth(uint32_t v) { return v ? 32u - (unsigned)__builtin_clz(v) : 0u; }

// LSB-first bit writer into 8-byte aligned words: the DSP has no unaligned 64-bit store, so whole
// words are written and the finished stream is copied to its place afterwards.
typedef struct {
    uint64_t* start;
    uint64_t* word;
    uint64_t acc;
    unsigned n;
} Bits;

// Appends 1 to 32 bits without branches: the word is always stored and only kept once it is full.
static inline void put(Bits* b, uint64_t code, unsigned length) {
    const uint64_t acc = b->acc | (code << b->n);
    const unsigned total = b->n + length;
    const unsigned full = total >> 6;
    *b->word = acc;
    b->word += full;
    b->acc = full ? code >> (length - (total & 63)) : acc;
    b->n = total & 63;
}

// Bytes written, including a partly filled last byte.
static inline size_t finish(Bits* b) {
    if (b->n) *b->word = b->acc;
    return (size_t)(b->word - b->start) * 8 + (b->n + 7) / 8;
}

static inline void putWidth(Bits* b, unsigned w, unsigned* previous) {
    if (w == *previous) put(b, 1, 1);
    else if (w == *previous + 1) put(b, 2, 2);
    else if (w + 1 == *previous) put(b, 4, 3);
    else put(b, (uint64_t)w << 3, 8);
    *previous = w;
}

// 16 values of w bits become exactly 2w bytes, written as pairs. Inlined with a constant width.
static inline __attribute__((always_inline)) void pack16(const uint16_t* v, const unsigned w, Bits* b) {
    for (unsigned j = 0; j < BLOCK; j += 2) put(b, (uint64_t)v[j] | ((uint64_t)v[j + 1] << w), 2 * w);
}

// Packs one block, with code specialised for each width.
static inline void packBlock(const uint16_t* v, unsigned w, Bits* b) {
    switch (w) {
#define PACK_WIDTH(n) case n: pack16(v, n, b); return;
        PACK_WIDTH(1) PACK_WIDTH(2) PACK_WIDTH(3) PACK_WIDTH(4) PACK_WIDTH(5) PACK_WIDTH(6) PACK_WIDTH(7)
        PACK_WIDTH(8) PACK_WIDTH(9) PACK_WIDTH(10) PACK_WIDTH(11) PACK_WIDTH(12) PACK_WIDTH(13) PACK_WIDTH(14)
        PACK_WIDTH(15) PACK_WIDTH(16)
#undef PACK_WIDTH
        default: return;
    }
}

// Vector packing of 32 blocks at a time. The blocks are first rearranged so that each 32-bit vector lane
// holds one block, value j of every block in vector j. Each lane then assembles its block's packed bits in
// eight 32-bit words, and the words are rearranged back so each block's bytes are contiguous.

// Rearranges 32 blocks (eight vectors, four blocks each) into sixteen vectors of one value per block.
static inline void blocksToLanes(const HVX_Vector* in, HVX_Vector* values) {
    HVX_Vector even[4], odd[4];
    for (int i = 0; i < 4; ++i) {
        const HVX_VectorPair d = Q6_W_vdeal_VVR(in[2 * i + 1], in[2 * i], -2);
        even[i] = Q6_V_lo_W(d);
        odd[i] = Q6_V_hi_W(d);
    }
    // Values grouped by j modulo 4, for blocks 0 to 15 and 16 to 31.
    const HVX_VectorPair x = Q6_W_vdeal_VVR(even[1], even[0], -2);
    const HVX_VectorPair y = Q6_W_vdeal_VVR(even[3], even[2], -2);
    const HVX_VectorPair z = Q6_W_vdeal_VVR(odd[1], odd[0], -2);
    const HVX_VectorPair t = Q6_W_vdeal_VVR(odd[3], odd[2], -2);
    // Values grouped by j modulo 8 for all 32 blocks, two values per block.
    HVX_VectorPair groups[4];
    groups[0] = Q6_W_vdeal_VVR(Q6_V_lo_W(y), Q6_V_lo_W(x), -2);  // j = 0, 4 (+8)
    groups[1] = Q6_W_vdeal_VVR(Q6_V_lo_W(t), Q6_V_lo_W(z), -2);  // j = 1, 5
    groups[2] = Q6_W_vdeal_VVR(Q6_V_hi_W(y), Q6_V_hi_W(x), -2);  // j = 2, 6
    groups[3] = Q6_W_vdeal_VVR(Q6_V_hi_W(t), Q6_V_hi_W(z), -2);  // j = 3, 7
    for (int c = 0; c < 4; ++c) {
        const HVX_VectorPair low = Q6_Wuw_vzxt_Vuh(Q6_V_lo_W(groups[c]));
        const HVX_VectorPair high = Q6_Wuw_vzxt_Vuh(Q6_V_hi_W(groups[c]));
        values[c] = Q6_V_lo_W(low);
        values[c + 8] = Q6_V_hi_W(low);
        values[c + 4] = Q6_V_lo_W(high);
        values[c + 12] = Q6_V_hi_W(high);
    }
}

// Rearranges eight vectors of one packed word per block back into eight vectors of four blocks each.
static inline void lanesToBlocks(const HVX_Vector* words, HVX_Vector* blocks) {
    HVX_VectorPair s[4];
    for (int m = 0; m < 4; ++m) s[m] = Q6_W_vshuff_VVR(words[m + 4], words[m], -4);
    for (int half = 0; half < 2; ++half) {
        HVX_Vector t[2][2];
        for (int m = 0; m < 2; ++m) {
            const HVX_Vector a = half ? Q6_V_hi_W(s[m]) : Q6_V_lo_W(s[m]);
            const HVX_Vector b = half ? Q6_V_hi_W(s[m + 2]) : Q6_V_lo_W(s[m + 2]);
            const HVX_VectorPair pair = Q6_W_vshuff_VVR(b, a, -4);
            t[m][0] = Q6_V_lo_W(pair);
            t[m][1] = Q6_V_hi_W(pair);
        }
        for (int part = 0; part < 2; ++part) {
            const HVX_VectorPair r = Q6_W_vshuff_VVR(t[1][part], t[0][part], -4);
            blocks[half * 4 + part * 2] = Q6_V_lo_W(r);
            blocks[half * 4 + part * 2 + 1] = Q6_V_hi_W(r);
        }
    }
}

// Packs value j of every lane at bit position j * width into the lane's eight words.
#define PACK_VALUE(j)                                                                              \
    do {                                                                                           \
        const HVX_Vector offset = Q6_V_vand_VV(position, mask31);                                  \
        const HVX_Vector word = Q6_Vuw_vlsr_VuwR(position, 5);                                     \
        const HVX_Vector low = Q6_Vw_vasl_VwVw(values[j], offset);                                 \
        const HVX_Vector spill =                                                                   \
            Q6_Vw_vlsr_VwVw(Q6_Vuw_vlsr_VuwR(values[j], 1), Q6_Vw_vsub_VwVw(mask31, offset));      \
        for (int m = 0; m <= ((j) / 2 < 7 ? (j) / 2 : 7); ++m) {                                   \
            const HVX_VectorPred here = Q6_Q_vcmp_eq_VwVw(word, index[m]);                         \
            packed[m] = Q6_Vw_condacc_QVwVw(here, packed[m], low);                                 \
            if (m < 7) packed[m + 1] = Q6_Vw_condacc_QVwVw(here, packed[m + 1], spill);            \
        }                                                                                          \
        position = Q6_Vw_vadd_VwVw(position, width);                                               \
    } while (0)

// Packs blocks of residuals u, which must be 128-byte aligned and readable, and zero past the last block,
// up to the next multiple of 512 values. Packed bytes are written from payload + *offset onwards with
// whole-vector stores, so payload needs 128 bytes of slack; width codes go to header.
static void packBlocks(const uint16_t* u, size_t blocks, uint8_t* payload, size_t* offset, Bits* header,
                       unsigned* previous) {
    const HVX_Vector mask31 = Q6_V_vsplat_R(31);
    HVX_Vector index[8];
    for (int m = 0; m < 8; ++m) index[m] = Q6_V_vsplat_R(m);
    size_t at = *offset;
    for (size_t first = 0; first < blocks; first += 32) {
        HVX_Vector values[16];
        blocksToLanes((const HVX_Vector*)(u + first * BLOCK), values);
        HVX_Vector all = values[0];
        for (int j = 1; j < 16; ++j) all = Q6_V_vor_VV(all, values[j]);
        const HVX_Vector width = Q6_Vw_vsub_VwVw(Q6_V_vsplat_R(32), Q6_Vuw_vcl0_Vuw(all));
        HVX_Vector packed[8];
        for (int m = 0; m < 8; ++m) packed[m] = Q6_V_vzero();
        HVX_Vector position = Q6_V_vzero();
        PACK_VALUE(0); PACK_VALUE(1); PACK_VALUE(2); PACK_VALUE(3);
        PACK_VALUE(4); PACK_VALUE(5); PACK_VALUE(6); PACK_VALUE(7);
        PACK_VALUE(8); PACK_VALUE(9); PACK_VALUE(10); PACK_VALUE(11);
        PACK_VALUE(12); PACK_VALUE(13); PACK_VALUE(14); PACK_VALUE(15);
        HVX_Vector out[8];
        lanesToBlocks(packed, out);
        uint32_t widths[32] __attribute__((aligned(128)));
        *(HVX_Vector*)widths = width;
        const size_t count = blocks - first < 32 ? blocks - first : 32;
        for (size_t b = 0; b < count; ++b) {
            const unsigned w = widths[b];
            putWidth(header, w, previous);
            *(HVX_UVector*)(payload + at) = Q6_V_vror_VR(out[b >> 2], (int)(b & 3) * 32);
            at += 2 * w;
        }
    }
    *offset = at;
}

#undef PACK_VALUE

// Background L2 fetch of a span, described as lines of 128 bytes.
static inline void fetchSpan(const uint8_t* address, size_t bytes) {
    size_t lines = (bytes + 127) / 128;
    if (lines == 0) return;
    if (lines > 255) lines = 255;
    const uint32_t box = (128u << 16) | (128u << 8) | (uint32_t)lines;
    __asm__ __volatile__("l2fetch(%0,%1)" : : "r"(address), "r"(box) : "memory");
}

// LSB-first reader of the width codes, in whole words from the stream's first word boundary on. It reads up
// to 16 bytes past the stream's end.
typedef struct {
    const uint8_t* next;
    uint64_t acc;
    unsigned n;
    // Bits of the stream not taken yet; negative once codes ran past its end.
    int left;
} WidthBits;

typedef uint32_t __attribute__((may_alias)) StreamWord;

static inline void widthBitsInit(WidthBits* b, const uint8_t* start, size_t bytes) {
    b->acc = 0;
    b->n = 0;
    b->left = (int)bytes * 8;
    while ((size_t)start & 3) {
        b->acc |= (uint64_t)*start++ << b->n;
        b->n += 8;
    }
    b->next = start;
}

// Reads the widths of a plane's blocks and where each block's bytes start in the payload, from *offset
// onwards. Both lists are filled up to the next multiple of 32 blocks, with empty blocks. Returns 0 for a
// stream that does not hold the blocks. A function of its own, so that its state stays in registers.
static __attribute__((noinline)) int readWidths(WidthBits* bits, unsigned* previous, size_t blocks, size_t payloadBytes,
                                                size_t* offset, uint32_t* widths, uint32_t* starts) {
    const StreamWord* next = (const StreamWord*)__builtin_assume_aligned(bits->next, 4);
    uint64_t acc = bits->acc;
    unsigned n = bits->n, w = *previous;
    int left = bits->left;
    uint32_t at = (uint32_t)*offset;
    for (size_t b = 0; b < blocks; ++b) {
        if (n < 32) {
            // Codes past the stream's end are noticed here, within the bytes readable after it.
            if (left < 0) return 0;
            acc |= (uint64_t)*next++ << n;
            n += 32;
        }
        // The lowest three bits tell the codes apart: "1" keeps the width, "01" adds one to it, "001" takes
        // one off, and "000" has the width itself in the next five bits. Their lengths and steps are looked
        // up in two constants instead of branching.
        const unsigned code = (unsigned)acc;
        const unsigned kind = code & 7;
        const unsigned used = (0x12131218u >> (4 * kind)) & 15;
        const unsigned step = ((0x6465u >> (2 * kind)) & 3) - 1;
        w = kind ? w + step : (code >> 3) & 31;
        if (w > 16) return 0;
        acc >>= used;
        n -= used;
        left -= (int)used;
        widths[b] = w;
        starts[b] = at;
        at += 2 * w;
    }
    if (left < 0 || at > payloadBytes) return 0;
    for (size_t b = blocks; b < ((blocks + 31) & ~(size_t)31); ++b) {
        widths[b] = 0;
        starts[b] = at;
    }
    bits->next = (const uint8_t*)next;
    bits->acc = acc;
    bits->n = n;
    bits->left = left;
    *previous = w;
    *offset = at;
    return 1;
}

// Rearranges eight vectors of four packed blocks each into eight vectors of one packed word per block.
static inline __attribute__((always_inline)) void lanesFromBlocks(const HVX_Vector* blocks, HVX_Vector* words) {
    HVX_Vector s[4][2];
    for (int half = 0; half < 2; ++half) {
        HVX_Vector t[2][2];
        for (int part = 0; part < 2; ++part) {
            const HVX_VectorPair r = Q6_W_vdeal_VVR(blocks[half * 4 + part * 2 + 1], blocks[half * 4 + part * 2], -4);
            t[0][part] = Q6_V_lo_W(r);
            t[1][part] = Q6_V_hi_W(r);
        }
        for (int m = 0; m < 2; ++m) {
            const HVX_VectorPair pair = Q6_W_vdeal_VVR(t[m][1], t[m][0], -4);
            s[m][half] = Q6_V_lo_W(pair);
            s[m + 2][half] = Q6_V_hi_W(pair);
        }
    }
    for (int m = 0; m < 4; ++m) {
        const HVX_VectorPair d = Q6_W_vdeal_VVR(s[m][1], s[m][0], -4);
        words[m] = Q6_V_lo_W(d);
        words[m + 4] = Q6_V_hi_W(d);
    }
}

// Rearranges sixteen vectors of one value per block into 32 blocks, eight vectors of four blocks each.
static inline __attribute__((always_inline)) void lanesToValues(const HVX_Vector* values, HVX_Vector* out) {
    HVX_Vector low[4], high[4];
    for (int c = 0; c < 4; ++c) {
        low[c] = Q6_Vh_vshuffe_VhVh(values[c + 8], values[c]);
        high[c] = Q6_Vh_vshuffe_VhVh(values[c + 12], values[c + 4]);
    }
    // Values grouped by j modulo 4, for blocks 0 to 15 and 16 to 31.
    const HVX_VectorPair a = Q6_W_vshuff_VVR(high[0], low[0], -2);
    const HVX_VectorPair b = Q6_W_vshuff_VVR(high[1], low[1], -2);
    const HVX_VectorPair c = Q6_W_vshuff_VVR(high[2], low[2], -2);
    const HVX_VectorPair d = Q6_W_vshuff_VVR(high[3], low[3], -2);
    // The even and the odd values of eight blocks each.
    HVX_VectorPair even[2], odd[2];
    even[0] = Q6_W_vshuff_VVR(Q6_V_lo_W(c), Q6_V_lo_W(a), -2);
    even[1] = Q6_W_vshuff_VVR(Q6_V_hi_W(c), Q6_V_hi_W(a), -2);
    odd[0] = Q6_W_vshuff_VVR(Q6_V_lo_W(d), Q6_V_lo_W(b), -2);
    odd[1] = Q6_W_vshuff_VVR(Q6_V_hi_W(d), Q6_V_hi_W(b), -2);
    for (int i = 0; i < 4; ++i) {
        const HVX_Vector e = (i & 1) ? Q6_V_hi_W(even[i >> 1]) : Q6_V_lo_W(even[i >> 1]);
        const HVX_Vector o = (i & 1) ? Q6_V_hi_W(odd[i >> 1]) : Q6_V_lo_W(odd[i >> 1]);
        const HVX_VectorPair pair = Q6_W_vshuff_VVR(o, e, -2);
        out[2 * i] = Q6_V_lo_W(pair);
        out[2 * i + 1] = Q6_V_hi_W(pair);
    }
}

// Takes values 2 * p and 2 * p + 1 of every lane, which lie side by side from bit position 2 * p * width of
// the lane's eight words on and fit one word together. Bits of the word after the last one are never theirs.
#define UNPACK_PAIR(p)                                                                             \
    do {                                                                                           \
        const HVX_Vector offset = Q6_V_vand_VV(position, mask31);                                  \
        const HVX_Vector word = Q6_Vuw_vlsr_VuwR(position, 5);                                     \
        HVX_Vector low = packed[0], high = packed[1];                                              \
        for (int m = 1; m <= ((p) < 7 ? (p) : 7); ++m) {                                           \
            const HVX_VectorPred here = Q6_Q_vcmp_eq_VwVw(word, index[m]);                         \
            low = Q6_V_vmux_QVV(here, packed[m], low);                                             \
            if (m < 7) high = Q6_V_vmux_QVV(here, packed[m + 1], high);                            \
        }                                                                                          \
        const HVX_Vector spill =                                                                   \
            Q6_Vw_vasl_VwVw(Q6_Vw_vasl_VwR(high, 1), Q6_Vw_vsub_VwVw(mask31, offset));             \
        const HVX_Vector window = Q6_V_vor_VV(Q6_Vw_vlsr_VwVw(low, offset), spill);                \
        values[2 * (p)] = Q6_V_vand_VV(window, mask);                                              \
        values[2 * (p) + 1] = Q6_V_vand_VV(Q6_Vw_vlsr_VwVw(window, width), mask);                  \
        position = Q6_Vw_vadd_VwVw(position, pairWidth);                                           \
    } while (0)

#define UNPACK_FETCH_BYTES (8 * 1024)

// Unpacks blocks of residuals into u, which must be 128-byte aligned with room up to the next multiple of 512
// values. widths, 128-byte aligned, and starts come from readWidths. Each block's bytes are read with a
// whole-vector load, so payload must be readable 128 bytes past its end. The payload is fetched ahead of the
// loads, up to limit; *fetched is how far.
static __attribute__((noinline)) void unpackBlocks(const uint8_t* payload, const uint8_t* limit,
                                                   const uint8_t** fetched, const uint32_t* widths,
                                                   const uint32_t* starts, size_t blocks, uint16_t* u) {
    const HVX_Vector mask31 = Q6_V_vsplat_R(31), one = Q6_V_vsplat_R(1);
    const HVX_VectorPred first = Q6_Q_vsetq_R(32), second = Q6_Q_vsetq_R(64), third = Q6_Q_vsetq_R(96);
    HVX_Vector index[8];
    for (int m = 0; m < 8; ++m) index[m] = Q6_V_vsplat_R(m);
    const uint8_t* ahead = *fetched;
    for (size_t group = 0; group < blocks; group += 32) {
        const uint32_t* start = starts + group;
        if (payload + start[0] + UNPACK_FETCH_BYTES > ahead && ahead < limit) {
            const size_t rest = (size_t)(limit - ahead);
            const size_t span = rest < UNPACK_FETCH_BYTES ? rest : UNPACK_FETCH_BYTES;
            fetchSpan(ahead, span);
            ahead += span;
        }
        // Each block's bytes, 32 at most, side by side.
        HVX_Vector in[8];
        for (int k = 0; k < 8; ++k) {
            const HVX_Vector a = *(const HVX_UVector*)(payload + start[4 * k]);
            const HVX_Vector b = *(const HVX_UVector*)(payload + start[4 * k + 1]);
            const HVX_Vector c = *(const HVX_UVector*)(payload + start[4 * k + 2]);
            const HVX_Vector d = *(const HVX_UVector*)(payload + start[4 * k + 3]);
            in[k] = Q6_V_vmux_QVV(first, a, Q6_V_vmux_QVV(second, Q6_V_vror_VR(b, 96),
                Q6_V_vmux_QVV(third, Q6_V_vror_VR(c, 64), Q6_V_vror_VR(d, 32))));
        }
        HVX_Vector packed[8];
        lanesFromBlocks(in, packed);
        const HVX_Vector width = *(const HVX_Vector*)(widths + group);
        const HVX_Vector pairWidth = Q6_Vw_vasl_VwR(width, 1);
        const HVX_Vector mask = Q6_Vw_vsub_VwVw(Q6_Vw_vasl_VwVw(one, width), one);
        HVX_Vector values[16];
        HVX_Vector position = Q6_V_vzero();
        UNPACK_PAIR(0); UNPACK_PAIR(1); UNPACK_PAIR(2); UNPACK_PAIR(3);
        UNPACK_PAIR(4); UNPACK_PAIR(5); UNPACK_PAIR(6); UNPACK_PAIR(7);
        lanesToValues(values, (HVX_Vector*)(u + group * BLOCK));
    }
    *fetched = ahead;
}

#undef UNPACK_PAIR

#endif
