// Vector Quad-Bayer remosaic on the DSP, identical to unspektra_mosaic_reference.h.
//
// A sensor row is kept as one plane per position in the colour period: plane q holds sites q, q + period,
// q + 2 * period and so on. All sites of a plane share one search plan, so a plane is remosaiced 64 sites
// at a time from plain loads of the neighbouring planes.
#ifndef UNSPEKTRA_DSP_MOSAIC_H
#define UNSPEKTRA_DSP_MOSAIC_H

#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#include "unspektra_mosaic_reference.h"

#define MOSAIC_PERIOD_MAX 8
#define MOSAIC_REACH_MAX 8
// Readable sites before and after every plane.
#define MOSAIC_PAD 64

typedef struct {
    int period;  // 2 * block
    int count;   // sites per plane
    int groups;  // 64-site groups per plane
    int stride;  // sites from one plane to the next
} MosaicPlanes;

static inline void mosaicPlanesInit(MosaicPlanes* p, int width, int block) {
    p->period = 2 * block;
    p->count = mosaicBlockDiv(width + p->period - 1, block) >> 1;
    p->groups = (p->count + 63) >> 6;
    p->stride = MOSAIC_PAD + p->groups * 64 + MOSAIC_PAD;
}

static inline uint16_t* mosaicPlane(const MosaicPlanes* p, uint16_t* row, int q) {
    return row + (size_t)q * (size_t)p->stride + MOSAIC_PAD;
}

// Where site x of a row is, from the start of the row's planes.
static inline int mosaicPlaneIndex(const MosaicPlanes* p, int x, int block) {
    return mosaicPeriodMod(x, block) * p->stride + MOSAIC_PAD + (mosaicBlockDiv(x, block) >> 1);
}

// ---- Unpacking a packed camera row into planes ----

// The bytes holding a site's code: 0 two bytes a site, 1 RAW10, 2 RAW12.
static inline void mosaicSiteBytes(int format, int x, int* high, int* low, int* shift) {
    if (format == 1) {
        *high = (x >> 2) * 5 + (x & 3);
        *low = (x >> 2) * 5 + 4;
        *shift = (x & 3) * 2;
    } else if (format == 2) {
        *high = (x >> 1) * 3 + (x & 1);
        *low = (x >> 1) * 3 + 2;
        *shift = (x & 1) * 4;
    } else {
        *high = x * 2 + 1;
        *low = x * 2;
        *shift = 0;
    }
}

static inline int mosaicSiteCode(const uint8_t* row, int format, int x) {
    int high, low, shift;
    mosaicSiteBytes(format, x, &high, &low, &shift);
    if (format == 1) return row[high] * 4 + ((row[low] >> shift) & 3);
    if (format == 2) return row[high] * 16 + ((row[low] >> shift) & 15);
    return row[low] | (row[high] << 8);
}

// One step loads 128 packed bytes and moves the bytes of each plane's next sites to the front of a vector:
// the high byte of site i to byte 2 * i + 1 and its low byte to byte 2 * i.
typedef struct {
    uint8_t high[MOSAIC_PERIOD_MAX][128] __attribute__((aligned(128)));
    uint8_t low[MOSAIC_PERIOD_MAX][128] __attribute__((aligned(128)));
    // How far each site's low bits are from the bottom of its low byte.
    uint16_t shift[MOSAIC_PERIOD_MAX][64] __attribute__((aligned(128)));
    // One move brings both bytes of a plane.
    int single[MOSAIC_PERIOD_MAX];
    int lanes;      // sites of each plane per step
    int stepBytes;  // packed bytes per step
    int highShift, lowMask;
    int plain;      // the moved bytes are the finished code
    int vector;     // 0 when a move cannot be routed; rows are then unpacked a site at a time
} MosaicUnpack;

// Controls for one reverse permutation network pass moving byte source[i] to byte destination[i]. Each stage
// swaps bytes whose positions differ in one bit, lowest bit first, so a byte reaches its destination one bit
// at a time. One byte can go to several destinations: RAW10 keeps the low bits of two sites of a plane in the
// same byte. Returns 0 when two different bytes would need the same place.
static int mosaicRoute(const int* source, const int* destination, int count, uint8_t* controls) {
    int position[128];
    // The byte each place holds after a stage, -1 for none.
    int holds[128];
    memset(controls, 0, 128);
    for (int i = 0; i < count; ++i) position[i] = source[i];
    for (int bit = 1; bit < 128; bit <<= 1) {
        for (int place = 0; place < 128; ++place) holds[place] = -1;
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

// The sites of each plane one step unpacks, and the packed bytes it advances: the most sites whose bytes all
// lie in one load, in whole packed groups.
static void mosaicUnpackStep(int format, int period, int* lanes, int* stepBytes) {
    const int groupSites = format == 1 ? 4 : format == 2 ? 2 : 1;
    const int groupShift = format == 1 ? 2 : format == 2 ? 1 : 0;
    const int groupBytes = format == 1 ? 5 : format == 2 ? 3 : 2;
    int count = 64;
    for (; count > 1; --count) {
        if ((count * period) & (groupSites - 1)) continue;
        int high, low, shift;
        mosaicSiteBytes(format, count * period - 1, &high, &low, &shift);
        if (high < 128 && low < 128) break;
    }
    *lanes = count;
    *stepBytes = ((count * period) >> groupShift) * groupBytes;
}

// Kept out of its callers: a call arrives on a thread with a small stack, which the tables built here would
// otherwise be added to.
static __attribute__((noinline)) void mosaicUnpackInit(MosaicUnpack* u, int format, int period) {
    memset(u, 0, sizeof(*u));
    u->highShift = format == 1 ? 2 : format == 2 ? 4 : 8;
    u->lowMask = format == 1 ? 3 : format == 2 ? 15 : 255;
    mosaicUnpackStep(format, period, &u->lanes, &u->stepBytes);
    const int lanes = u->lanes;
    u->vector = 1;
    u->plain = format == 0;
    int source[128], destination[128];
    for (int q = 0; q < period; ++q) {
        for (int i = 0; i < lanes; ++i) {
            int shift;
            mosaicSiteBytes(format, q + period * i, &source[lanes + i], &source[i], &shift);
            destination[i] = 2 * i;
            destination[lanes + i] = 2 * i + 1;
            u->shift[q][i] = (uint16_t)shift;
        }
        if (mosaicRoute(source, destination, 2 * lanes, u->high[q])) {
            memcpy(u->low[q], u->high[q], 128);
            u->single[q] = 1;
            continue;
        }
        u->plain = 0;
        if (!mosaicRoute(source, destination, lanes, u->low[q]) ||
            !mosaicRoute(source + lanes, destination + lanes, lanes, u->high[q]))
            u->vector = 0;
    }
}

// Unpacks steps of a packed row into its planes.
static void mosaicUnpackSteps(const MosaicUnpack* u, const MosaicPlanes* p, const uint8_t* source, uint16_t* row,
                              int steps) {
    const HVX_Vector lowMask = Q6_Vh_vsplat_R(u->lowMask);
    const int highShift = u->highShift, lanes = u->lanes, stepBytes = u->stepBytes;
    for (int q = 0; q < p->period; ++q) {
        const HVX_Vector high = *(const HVX_Vector*)u->high[q], low = *(const HVX_Vector*)u->low[q];
        const HVX_Vector shift = *(const HVX_Vector*)u->shift[q];
        uint16_t* plane = mosaicPlane(p, row, q);
        const uint8_t* bytes = source;
        if (u->plain) {
            for (int s = 0; s < steps; ++s, bytes += stepBytes, plane += lanes)
                *(HVX_UVector*)plane = Q6_V_vrdelta_VV(*(const HVX_UVector*)bytes, high);
        } else if (u->single[q]) {
            for (int s = 0; s < steps; ++s, bytes += stepBytes, plane += lanes) {
                const HVX_Vector moved = Q6_V_vrdelta_VV(*(const HVX_UVector*)bytes, high);
                *(HVX_UVector*)plane = Q6_V_vor_VV(Q6_Vh_vasl_VhR(Q6_Vuh_vlsr_VuhR(moved, 8), highShift),
                                                   Q6_V_vand_VV(Q6_Vh_vlsr_VhVh(moved, shift), lowMask));
            }
        } else {
            for (int s = 0; s < steps; ++s, bytes += stepBytes, plane += lanes) {
                const HVX_Vector packed = *(const HVX_UVector*)bytes;
                const HVX_Vector highBytes = Q6_V_vrdelta_VV(packed, high), lowBytes = Q6_V_vrdelta_VV(packed, low);
                *(HVX_UVector*)plane = Q6_V_vor_VV(Q6_Vh_vasl_VhR(Q6_Vuh_vlsr_VuhR(highBytes, 8), highShift),
                                                   Q6_V_vand_VV(Q6_Vh_vlsr_VhVh(lowBytes, shift), lowMask));
            }
        }
    }
}

// Unpacks a packed row into its planes a site at a time.
static void mosaicUnpackSites(int format, const MosaicPlanes* p, const uint8_t* source, int width, uint16_t* row) {
    int q = 0, i = 0;
    for (int x = 0; x < width; ++x) {
        mosaicPlane(p, row, q)[i] = (uint16_t)mosaicSiteCode(source, format, x);
        if (++q == p->period) {
            q = 0;
            ++i;
        }
    }
}

// ---- The search plan of a plane ----

typedef struct {
    int row;           // sensor rows from the site's row
    int plane, shift;  // the plane holding the sample and how many sites along it
} MosaicTap;

// One search direction of a plane. The candidate value is (a * weightA + c * weightC) / total and its score
// is (|a - c| * scoreScale + scoreBase) / (1000 * total). A direction with a sample on one side only counts
// that sample twice over a total of 2.
typedef struct {
    MosaicTap a, c;
    int weightA, weightC, total;
    int scoreScale, scoreBase;
    // ceil(2^24 / total), for the division by total.
    int divide;
} MosaicDirection;

typedef struct {
    int copy;    // the site already has its Bayer colour
    int scalar;  // no direction has a candidate; the reference handles the plane
    int directions;
    MosaicDirection direction[4];
    int black, white;
    // The sensor rows the plane reads, as bits from MOSAIC_REACH_MAX rows above.
    unsigned rows;
} MosaicClass;

static void mosaicTap(const Mosaic* m, int q, int dx, int dy, MosaicTap* tap) {
    const int period = 2 * m->block, x = q + dx + period;
    tap->row = dy;
    tap->plane = mosaicPeriodMod(x, m->block);
    tap->shift = (mosaicBlockDiv(x, m->block) >> 1) - 1;
}

// The plan of the site x of sensor row y. Sides that would leave the frame above or below have no candidate, as
// in the reference; with sides, neither have those that would leave it to the left or right.
static void mosaicClassPlanAt(const Mosaic* m, int x, int y, int sides, MosaicClass* cls) {
    const int q = mosaicPeriodMod(x, m->block);
    MosaicPlan plan;
    mosaicPlan(m, x, y, &plan);
    const int level = mosaicLevel(x & 1, y & 1, m->cfa);
    memset(cls, 0, sizeof(*cls));
    cls->black = (int)m->black[level];
    cls->white = (int)m->white[level];
    cls->copy = plan.copy;
    cls->rows = 1u << MOSAIC_REACH_MAX;
    if (plan.copy) return;
    for (int k = 0; k < 4; ++k) {
        const int dx = kMosaicDirections[k][0], dy = kMosaicDirections[k][1];
        int dn = plan.negative[k], dp = plan.positive[k];
        if (dn && (y - dy * dn < 0 || y - dy * dn >= m->height ||
                   (sides && (x - dx * dn < 0 || x - dx * dn >= m->width))))
            dn = 0;
        if (dp && (y + dy * dp < 0 || y + dy * dp >= m->height ||
                   (sides && (x + dx * dp < 0 || x + dx * dp >= m->width))))
            dp = 0;
        if (!dn && !dp) continue;
        MosaicDirection* d = &cls->direction[cls->directions++];
        MosaicTap negative, positive;
        mosaicTap(m, q, -dx * dn, -dy * dn, &negative);
        mosaicTap(m, q, dx * dp, dy * dp, &positive);
        if (dn && dp) {
            d->a = negative;
            d->c = positive;
            d->weightA = dp;
            d->weightC = dn;
            d->total = dn + dp;
            d->scoreScale = 1000;
            d->scoreBase = 15 * d->total * d->total;
        } else {
            d->a = d->c = dn ? negative : positive;
            d->weightA = 2;
            d->weightC = 0;
            d->total = 2;
            d->scoreScale = 0;
            d->scoreBase = 2 * (256000 + 8000 * (dn ? dn : dp));
        }
        d->divide = (16777216 + d->total - 1) / d->total;
        cls->rows |= (1u << (MOSAIC_REACH_MAX + d->a.row)) | (1u << (MOSAIC_REACH_MAX + d->c.row));
    }
    if (!cls->directions) cls->scalar = 1;
}

// The plan of plane q of sensor row y, for sites further than the search radius from the left and right edges.
static void mosaicClassPlan(const Mosaic* m, int q, int y, MosaicClass* cls) {
    mosaicClassPlanAt(m, q + 4 * m->block, y, 0, cls);
}

static inline __attribute__((always_inline)) HVX_Vector mosaicClamp16(HVX_Vector value, HVX_Vector black, HVX_Vector white) {
    return Q6_Vuh_vmin_VuhVuh(Q6_Vuh_vmax_VuhVuh(value, black), white);
}

// Remosaics a plane with a fixed number of directions. Scores and weighted sums are 32 bits wide, so the even
// and the odd sites of a group are worked as two vectors of words.
static inline __attribute__((always_inline)) void mosaicClassGroups(const MosaicClass* cls, int groups,
                                                                    const uint16_t* const* tapA,
                                                                    const uint16_t* const* tapC, uint16_t* out,
                                                                    const int directions) {
    const HVX_Vector black = Q6_Vh_vsplat_R(cls->black), white = Q6_Vh_vsplat_R(cls->white);
    const HVX_Vector one = Q6_V_vsplat_R(1);
    for (int g = 0; g < groups; ++g) {
        const int i = g * 64;
        HVX_Vector bestScore[2], bestTotal[2], bestSum[2], bestDivide[2];
        for (int k = 0; k < directions; ++k) {
            const MosaicDirection* d = &cls->direction[k];
            const HVX_Vector a = mosaicClamp16(*(const HVX_UVector*)(tapA[k] + i), black, white);
            const HVX_Vector c = mosaicClamp16(*(const HVX_UVector*)(tapC[k] + i), black, white);
            const HVX_Vector base = Q6_V_vsplat_R(d->scoreBase);
            const HVX_VectorPair score = Q6_Wuw_vmpyacc_WuwVuhRuh(Q6_W_vcombine_VV(base, base),
                                                                  Q6_Vuh_vabsdiff_VuhVuh(a, c), d->scoreScale * 0x00010001);
            const HVX_VectorPair sum = Q6_Wuw_vmpyacc_WuwVuhRuh(Q6_Wuw_vmpy_VuhRuh(a, d->weightA * 0x00010001), c,
                                                                d->weightC * 0x00010001);
            const HVX_Vector total = Q6_V_vsplat_R(d->total), divide = Q6_V_vsplat_R(d->divide);
            for (int half = 0; half < 2; ++half) {
                const HVX_Vector halfScore = half ? Q6_V_hi_W(score) : Q6_V_lo_W(score);
                const HVX_Vector halfSum = half ? Q6_V_hi_W(sum) : Q6_V_lo_W(sum);
                if (k == 0) {
                    bestScore[half] = halfScore;
                    bestTotal[half] = total;
                    bestSum[half] = halfSum;
                    bestDivide[half] = divide;
                    continue;
                }
                // score / total is lower than the best so far; the first of equal scores stays.
                const HVX_VectorPred lower = Q6_Q_vcmp_gt_VuwVuw(Q6_Vw_vmpyi_VwRh(bestScore[half], d->total * 0x00010001),
                                                                 Q6_Vw_vmpyie_VwVuh(halfScore, bestTotal[half]));
                bestScore[half] = Q6_V_vmux_QVV(lower, halfScore, bestScore[half]);
                bestTotal[half] = Q6_V_vmux_QVV(lower, total, bestTotal[half]);
                bestSum[half] = Q6_V_vmux_QVV(lower, halfSum, bestSum[half]);
                bestDivide[half] = Q6_V_vmux_QVV(lower, divide, bestDivide[half]);
            }
        }
        HVX_Vector result[2];
        for (int half = 0; half < 2; ++half) {
            // sum / total, exact for sums below 2^20: the multiplier's upper and lower halves are applied apart.
            const HVX_Vector sum = bestSum[half], total = bestTotal[half], divide = bestDivide[half];
            const HVX_Vector quotient = Q6_Vuw_vlsr_VuwR(
                Q6_Vw_vadd_VwVw(Q6_Vw_vmpyio_VwVh(sum, divide), Q6_Vw_vmpye_VwVuh(sum, divide)), 8);
            // Rounded to the nearest code, halves to even.
            const HVX_Vector twice = Q6_Vw_vasl_VwR(Q6_Vw_vsub_VwVw(sum, Q6_Vw_vmpyie_VwVuh(quotient, total)), 1);
            const HVX_VectorPred up = Q6_Q_vcmp_gt_VwVw(Q6_Vw_vadd_VwVw(twice, Q6_V_vand_VV(quotient, one)), total);
            result[half] = Q6_Vw_condacc_QVwVw(up, quotient, one);
        }
        *(HVX_Vector*)(out + i) = Q6_Vh_vshuffe_VhVh(result[1], result[0]);
    }
}

// Remosaics plane q of a row, for equal whole-number levels. rows[MOSAIC_REACH_MAX + d] is the planes of the
// sensor row d rows below, for every row in the plan. Sites within the search radius of the left and right
// edges are left to the caller.
static void mosaicClassRow(const MosaicClass* cls, const MosaicPlanes* p, uint16_t* const* rows, int q, uint16_t* out) {
    if (cls->copy) {
        const HVX_Vector black = Q6_Vh_vsplat_R(cls->black), white = Q6_Vh_vsplat_R(cls->white);
        const uint16_t* center = mosaicPlane(p, rows[MOSAIC_REACH_MAX], q);
        for (int g = 0; g < p->groups; ++g)
            *(HVX_Vector*)(out + g * 64) = mosaicClamp16(*(const HVX_Vector*)(center + g * 64), black, white);
        return;
    }
    const uint16_t* tapA[4];
    const uint16_t* tapC[4];
    for (int k = 0; k < cls->directions; ++k) {
        const MosaicDirection* d = &cls->direction[k];
        tapA[k] = mosaicPlane(p, rows[MOSAIC_REACH_MAX + d->a.row], d->a.plane) + d->a.shift;
        tapC[k] = mosaicPlane(p, rows[MOSAIC_REACH_MAX + d->c.row], d->c.plane) + d->c.shift;
    }
    switch (cls->directions) {
        case 1: mosaicClassGroups(cls, p->groups, tapA, tapC, out, 1); break;
        case 2: mosaicClassGroups(cls, p->groups, tapA, tapC, out, 2); break;
        case 3: mosaicClassGroups(cls, p->groups, tapA, tapC, out, 3); break;
        default: mosaicClassGroups(cls, p->groups, tapA, tapC, out, 4); break;
    }
}

// One site of plane q by a plan of its own, worked as mosaicClassGroups works a group: for the sites near the
// left and right edges.
static inline int mosaicClassSite(const MosaicClass* cls, const MosaicPlanes* p, uint16_t* const* rows, int q, int index) {
    const unsigned black = (unsigned)cls->black, white = (unsigned)cls->white;
    if (cls->copy) {
        const unsigned value = mosaicPlane(p, rows[MOSAIC_REACH_MAX], q)[index];
        return (int)(value < black ? black : value > white ? white : value);
    }
    unsigned bestScore = 0, bestTotal = 1, bestSum = 0;
    for (int k = 0; k < cls->directions; ++k) {
        const MosaicDirection* d = &cls->direction[k];
        unsigned a = mosaicPlane(p, rows[MOSAIC_REACH_MAX + d->a.row], d->a.plane)[index + d->a.shift];
        unsigned c = mosaicPlane(p, rows[MOSAIC_REACH_MAX + d->c.row], d->c.plane)[index + d->c.shift];
        a = a < black ? black : a > white ? white : a;
        c = c < black ? black : c > white ? white : c;
        const unsigned score = (a > c ? a - c : c - a) * (unsigned)d->scoreScale + (unsigned)d->scoreBase;
        // score / total is lower than the best so far; the first of equal scores stays.
        if (k == 0 || bestScore * (unsigned)d->total > score * bestTotal) {
            bestScore = score;
            bestTotal = (unsigned)d->total;
            bestSum = a * (unsigned)d->weightA + c * (unsigned)d->weightC;
        }
    }
    // Rounded to the nearest code, halves to even.
    const unsigned quotient = bestSum / bestTotal;
    const unsigned twice = 2 * (bestSum - quotient * bestTotal);
    return (int)(quotient + (twice + (quotient & 1u) > bestTotal ? 1u : 0u));
}

// ---- Planes back to sites ----

// Four planes of 64 sites into 256 sites.
static inline __attribute__((always_inline)) void mosaicInterleave4(HVX_Vector p0, HVX_Vector p1, HVX_Vector p2,
                                                                    HVX_Vector p3, HVX_Vector* out) {
    const HVX_VectorPair even = Q6_W_vshuff_VVR(p2, p0, -2), odd = Q6_W_vshuff_VVR(p3, p1, -2);
    const HVX_VectorPair first = Q6_W_vshuff_VVR(Q6_V_lo_W(odd), Q6_V_lo_W(even), -2);
    const HVX_VectorPair second = Q6_W_vshuff_VVR(Q6_V_hi_W(odd), Q6_V_hi_W(even), -2);
    out[0] = Q6_V_lo_W(first);
    out[1] = Q6_V_hi_W(first);
    out[2] = Q6_V_lo_W(second);
    out[3] = Q6_V_hi_W(second);
}

// One group of every plane into period * 64 sites.
static inline void mosaicInterleaveGroup(const MosaicPlanes* p, const uint16_t* row, int group, uint16_t* out) {
    const uint16_t* base = row + MOSAIC_PAD + group * 64;
    const int stride = p->stride;
    if (p->period == 4) {
        HVX_Vector sites[4];
        mosaicInterleave4(*(const HVX_Vector*)base, *(const HVX_Vector*)(base + stride),
                          *(const HVX_Vector*)(base + 2 * stride), *(const HVX_Vector*)(base + 3 * stride), sites);
        for (int i = 0; i < 4; ++i) *(HVX_UVector*)(out + i * 64) = sites[i];
    } else if (p->period == 8) {
        // Planes q and q + 4 pair up into the four planes of a period of 4, twice as long.
        HVX_VectorPair pairs[4];
        for (int q = 0; q < 4; ++q)
            pairs[q] = Q6_W_vshuff_VVR(*(const HVX_Vector*)(base + (q + 4) * stride),
                                       *(const HVX_Vector*)(base + q * stride), -2);
        HVX_Vector sites[4];
        mosaicInterleave4(Q6_V_lo_W(pairs[0]), Q6_V_lo_W(pairs[1]), Q6_V_lo_W(pairs[2]), Q6_V_lo_W(pairs[3]), sites);
        for (int i = 0; i < 4; ++i) *(HVX_UVector*)(out + i * 64) = sites[i];
        mosaicInterleave4(Q6_V_hi_W(pairs[0]), Q6_V_hi_W(pairs[1]), Q6_V_hi_W(pairs[2]), Q6_V_hi_W(pairs[3]), sites);
        for (int i = 0; i < 4; ++i) *(HVX_UVector*)(out + 256 + i * 64) = sites[i];
    } else {
        for (int i = 0; i < 64; ++i)
            for (int q = 0; q < p->period; ++q) *out++ = base[q * stride + i];
    }
}

// Writes the first width sites of a row of planes in site order.
static void mosaicInterleave(const MosaicPlanes* p, const uint16_t* row, int width, uint16_t* out) {
    const int groupSites = p->period * 64;
    int group = 0;
    for (; (group + 1) * groupSites <= width; ++group) mosaicInterleaveGroup(p, row, group, out + group * groupSites);
    if (group * groupSites < width) {
        uint16_t tail[MOSAIC_PERIOD_MAX * 64] __attribute__((aligned(128)));
        mosaicInterleaveGroup(p, row, group, tail);
        memcpy(out + group * groupSites, tail, (size_t)(width - group * groupSites) * sizeof(uint16_t));
    }
}

// ---- Hot pixel removal ----

// Whether any byte of a vector is set.
static inline __attribute__((always_inline)) int mosaicAnyByte(HVX_Vector v) {
    v = Q6_V_vor_VV(v, Q6_V_vror_VR(v, 64));
    v = Q6_V_vor_VV(v, Q6_V_vror_VR(v, 32));
    v = Q6_V_vor_VV(v, Q6_V_vror_VR(v, 16));
    v = Q6_V_vor_VV(v, Q6_V_vror_VR(v, 8));
    v = Q6_V_vor_VV(v, Q6_V_vror_VR(v, 4));
    return Q6_R_vextract_VR(v, 0) != 0;
}

// Marks the sites of a plane bright enough against their same-colour neighbours to need the full hot pixel
// check; every other site keeps its code in the reference too. With up and down, the same plane of the
// same-colour rows above and below, a site is compared with the brightest of its eight neighbours, which the
// reference requires it to exceed; without them only with the one on its left. A neighbour that reads as zero
// drops out of the comparison. low and high are the black level rounded down and up, margin the brightness
// step the reference requires, rounded down. Returns the marks of all groups together.
static inline __attribute__((always_inline)) HVX_Vector mosaicHotPlane(const uint16_t* in, const uint16_t* up,
                                                                       const uint16_t* down, uint16_t* marks,
                                                                       int groups, int low, int high, int margin) {
    const HVX_Vector lowLevel = Q6_Vh_vsplat_R(low), highLevel = Q6_Vh_vsplat_R(high), step = Q6_Vh_vsplat_R(margin);
    HVX_Vector any = Q6_V_vzero();
    for (int g = 0; g < groups; ++g) {
        const HVX_Vector value = *(const HVX_Vector*)(in + g * 64);
        HVX_Vector neighbor = *(const HVX_UVector*)(in + g * 64 - 1);
        if (up) {
            neighbor = Q6_Vuh_vmax_VuhVuh(neighbor, *(const HVX_UVector*)(in + g * 64 + 1));
            neighbor = Q6_Vuh_vmax_VuhVuh(neighbor, Q6_Vuh_vmax_VuhVuh(*(const HVX_UVector*)(up + g * 64 - 1),
                Q6_Vuh_vmax_VuhVuh(*(const HVX_Vector*)(up + g * 64), *(const HVX_UVector*)(up + g * 64 + 1))));
            neighbor = Q6_Vuh_vmax_VuhVuh(neighbor, Q6_Vuh_vmax_VuhVuh(*(const HVX_UVector*)(down + g * 64 - 1),
                Q6_Vuh_vmax_VuhVuh(*(const HVX_Vector*)(down + g * 64), *(const HVX_UVector*)(down + g * 64 + 1))));
        }
        // The reference changes a site only when it exceeds its neighbour by more than the step, and its signal
        // exceeds twice the neighbour's signal by more than the step. Rounding the levels and the step this way
        // can only add marks.
        const HVX_VectorPred brighter = Q6_Q_vcmp_gt_VuhVuh(Q6_Vuh_vsub_VuhVuh_sat(value, neighbor), step);
        const HVX_Vector other = Q6_Vuh_vsub_VuhVuh_sat(neighbor, highLevel);
        const HVX_VectorPred doubled = Q6_Q_vcmp_gt_VuhVuh(
            Q6_Vuh_vsub_VuhVuh_sat(value, lowLevel), Q6_Vuh_vadd_VuhVuh_sat(Q6_Vuh_vadd_VuhVuh_sat(other, other), step));
        const HVX_Vector mark = Q6_V_vand_QR(Q6_Q_and_QQ(brighter, doubled), -1);
        *(HVX_Vector*)(marks + g * 64) = mark;
        any = Q6_V_vor_VV(any, mark);
    }
    return any;
}

// The test of mosaicHotPlane for a single site against the brightest of its neighbours.
static inline int mosaicHotMarked(int value, int neighbor, int low, int high, int margin) {
    const int other = neighbor > high ? neighbor - high : 0;
    return value - neighbor > margin && (value > low ? value - low : 0) > 2 * other + margin;
}

#endif
