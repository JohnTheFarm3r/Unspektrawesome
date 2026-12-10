// Packing rows of two-byte samples as RAW10 or RAW12 on the DSP, shared by the frame copy and its tests.
#ifndef UNSPEKTRA_DSP_RAWPACK_H
#define UNSPEKTRA_DSP_RAWPACK_H

#include <string.h>
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#include "unspektra_dsp_mosaic.h"

// Packing two-byte samples into RAW10 or RAW12 rows. One step reads the next samples of a row and writes their
// packed bytes: 100 samples as 125 bytes for RAW10, 84 samples as 126 bytes for RAW12. The high bytes and the
// combined low bits are built in sample order and each moved to its packed place by one delta network pass.
typedef struct {
    uint8_t high[128] __attribute__((aligned(128)));
    uint8_t low[128] __attribute__((aligned(128)));
    // 1 where a packed byte is a high byte.
    uint8_t fromHigh[128] __attribute__((aligned(128)));
    int samples, bytes;
    // Room for building and checking the plan: a DSP call runs on a thread with a small stack.
    uint16_t testSamples[128] __attribute__((aligned(128)));
    uint8_t testPacked[128] __attribute__((aligned(128)));
    uint8_t testExpected[128];
    int source[128], destination[128], position[128], holds[128];
    int vector;  // 0 when the passes cannot be routed or do not match the plain packing; rows are packed a sample at a time
} PackPlan;

// The packed form of a sample's code, a site at a time. Codes above the format's range are clipped highlights
// and are stored as the largest code.
static __attribute__((noinline)) void packSites(const uint16_t* restrict from, uint8_t* restrict to, int first,
                                                int count, int format) {
    const int largest = format == 1 ? 1023 : 4095;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (int x = first; x < first + count; ++x) {
        const int code = from[x] < largest ? from[x] : largest;
        int high, low, shift;
        mosaicSiteBytes(format, x, &high, &low, &shift);
        to[high] = (uint8_t)(code >> (format == 1 ? 2 : 4));
        const int mask = format == 1 ? 3 : 15;
        to[low] = (uint8_t)((to[low] & ~(mask << shift)) | ((code & mask) << shift));
    }
}

// Packs whole groups of sites, from a group's first site: four for RAW10, two for RAW12. Each packed byte is
// written once and never read back, which keeps the DSP from waiting on the vector stores just before.
static __attribute__((noinline)) void packGroups(const uint16_t* restrict from, uint8_t* restrict to, int first,
                                                 int count, int format) {
    if (format == 1) {
        uint8_t* out = to + first / 4 * 5;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
        for (int x = first; x < first + count; x += 4, out += 5) {
            const int a = from[x] < 1023 ? from[x] : 1023, b = from[x + 1] < 1023 ? from[x + 1] : 1023;
            const int c = from[x + 2] < 1023 ? from[x + 2] : 1023, d = from[x + 3] < 1023 ? from[x + 3] : 1023;
            out[0] = (uint8_t)(a >> 2);
            out[1] = (uint8_t)(b >> 2);
            out[2] = (uint8_t)(c >> 2);
            out[3] = (uint8_t)(d >> 2);
            out[4] = (uint8_t)((a & 3) | (b & 3) << 2 | (c & 3) << 4 | (d & 3) << 6);
        }
    } else {
        uint8_t* out = to + first / 2 * 3;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
        for (int x = first; x < first + count; x += 2, out += 3) {
            const int a = from[x] < 4095 ? from[x] : 4095, b = from[x + 1] < 4095 ? from[x + 1] : 4095;
            out[0] = (uint8_t)(a >> 4);
            out[1] = (uint8_t)(b >> 4);
            out[2] = (uint8_t)((a & 15) | (b & 15) << 4);
        }
    }
}

// One step: packs samples from[0] to from[plan->samples - 1] into 128 bytes, of which the first plan->bytes count.
static inline __attribute__((always_inline)) HVX_Vector packStep(const PackPlan* plan, const uint16_t* from,
                                                                 HVX_Vector largest, int format, HVX_VectorPred high) {
    const HVX_Vector first = Q6_Vuh_vmin_VuhVuh(*(const HVX_UVector*)from, largest);
    const HVX_Vector second = Q6_Vuh_vmin_VuhVuh(*(const HVX_UVector*)(from + 64), largest);
    const int highShift = format == 1 ? 2 : 4;
    const HVX_Vector mask = Q6_Vh_vsplat_R(format == 1 ? 3 : 15);
    const HVX_Vector highBytes = Q6_Vb_vpacke_VhVh(Q6_Vuh_vlsr_VuhR(second, highShift),
                                                   Q6_Vuh_vlsr_VuhR(first, highShift));
    HVX_Vector lowBits = Q6_Vb_vpacke_VhVh(Q6_V_vand_VV(second, mask), Q6_V_vand_VV(first, mask));
    if (format == 1) {
        // The low bits of a group's four sites are the bytes of one word: gather them into its lowest byte.
        lowBits = Q6_V_vor_VV(lowBits, Q6_Vuw_vlsr_VuwR(lowBits, 6));
        lowBits = Q6_V_vor_VV(lowBits, Q6_Vuw_vlsr_VuwR(lowBits, 12));
    } else {
        lowBits = Q6_V_vor_VV(lowBits, Q6_Vuh_vlsr_VuhR(lowBits, 4));
    }
    return Q6_V_vmux_QVV(high, Q6_V_vdelta_VV(highBytes, *(const HVX_Vector*)plan->high),
                         Q6_V_vdelta_VV(lowBits, *(const HVX_Vector*)plan->low));
}

static inline HVX_VectorPred packHighBytes(const PackPlan* plan) {
    return Q6_Q_vcmp_eq_VbVb(*(const HVX_Vector*)plan->fromHigh, Q6_Vb_vsplat_R(1));
}

// Controls for one forward delta network pass moving byte source[i] to byte destination[i], highest bit
// first. Returns 0 when two different bytes would need the same place.
static __attribute__((noinline)) int packRoute(PackPlan* plan, int count, uint8_t* controls) {
    const int* source = plan->source;
    const int* destination = plan->destination;
    int* position = plan->position;
    int* holds = plan->holds;
    memset(controls, 0, 128);
#pragma clang loop vectorize(disable) interleave(disable)
    for (int i = 0; i < count; ++i) position[i] = source[i];
    for (int bit = 64; bit >= 1; bit >>= 1) {
#pragma clang loop vectorize(disable) interleave(disable)
        for (int place = 0; place < 128; ++place) holds[place] = -1;
#pragma clang loop vectorize(disable) interleave(disable)
        for (int i = 0; i < count; ++i) {
            const int next = (position[i] & ~bit) | (destination[i] & bit);
            if (holds[next] >= 0 && holds[next] != source[i]) return 0;
            holds[next] = source[i];
            if (next != position[i]) controls[next] |= (uint8_t)bit;
            position[i] = next;
        }
    }
    return 1;
}

// Builds the passes for a format and checks a step against the plain packing on varied samples.
static __attribute__((noinline)) void packPlanInit(PackPlan* plan, int format) {
    memset(plan, 0, sizeof(*plan));
    const int groupSites = format == 1 ? 4 : 2, groupBytes = format == 1 ? 5 : 3;
    plan->samples = format == 1 ? 100 : 84;
    plan->bytes = plan->samples / groupSites * groupBytes;
    int* source = plan->source;
    int* destination = plan->destination;
#pragma clang loop vectorize(disable) interleave(disable)
    for (int s = 0; s < plan->samples; ++s) {
        int high, low, shift;
        mosaicSiteBytes(format, s, &high, &low, &shift);
        source[s] = s;
        destination[s] = high;
        plan->fromHigh[high] = 1;
    }
    if (!packRoute(plan, plan->samples, plan->high)) return;
    const int groups = plan->samples / groupSites;
#pragma clang loop vectorize(disable) interleave(disable)
    for (int g = 0; g < groups; ++g) {
        source[g] = g * groupSites;
        destination[g] = g * groupBytes + groupBytes - 1;
    }
    if (!packRoute(plan, groups, plan->low)) return;
    uint16_t* samples = plan->testSamples;
    uint8_t* packed = plan->testPacked;
    uint8_t* expected = plan->testExpected;
    for (int round = 0; round < 4; ++round) {
        // About half of the codes lie above the format's range, to check the clipping as well.
#pragma clang loop vectorize(disable) interleave(disable)
        for (int s = 0; s < 128; ++s)
            samples[s] = (uint16_t)(((s + 1) * 2654435761u + (unsigned)round * 40503u) >> 13 & (format == 1 ? 0x7ffu : 0x1fffu));
        memset(expected, 0, 128);
        packSites(samples, expected, 0, plan->samples, format);
        *(HVX_Vector*)packed = packStep(plan, samples, Q6_Vh_vsplat_R(format == 1 ? 1023 : 4095), format,
                                        packHighBytes(plan));
        if (memcmp(packed, expected, (size_t)plan->bytes) != 0) return;
    }
    plan->vector = 1;
}

#endif
