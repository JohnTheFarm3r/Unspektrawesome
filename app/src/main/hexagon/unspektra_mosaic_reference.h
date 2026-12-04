// Quad-Bayer remosaic reference, matching the GPU remosaic program: a site whose block colour already matches its
// Bayer colour is copied; otherwise the nearest same-colour sites along four directions are interpolated,
// the direction with the smallest difference wins, and a border site with no candidate falls back to an
// inverse-distance average. Shared by the DSP remosaic, the DSP meter and CPU checks of DSP output.
// Plain C, so the phone's CPU can check DSP output with the same code.
#ifndef UNSPEKTRA_MOSAIC_REFERENCE_H
#define UNSPEKTRA_MOSAIC_REFERENCE_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int width, height;  // sensor sites
    int cfa;            // Bayer CFA of the output
    int block;          // colour block size, 2 to 4
    int blockCfa, phaseX, phaseY;
    int identity;       // equal integer levels: values are only clamped, not rescaled
    float black[4], white[4];
    // A sensor code, after hot pixel removal when it is enabled.
    int (*read)(const void* context, int x, int y);
    const void* context;
} Mosaic;

// Rounds to the nearest whole number, halves to even, as the GPU's round() does.
static inline float mosaicRoundEven(float x) {
    const float low = floorf(x), fraction = x - low;
    if (fraction > 0.5f) return low + 1.0f;
    if (fraction < 0.5f) return low;
    return ((int)low & 1) ? low + 1.0f : low;
}

static inline float mosaicClamp(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

// Division by a block size of 1 to 4 without the DSP's slow software divide, for values from 0 to 98303.
static inline int mosaicBlockDiv(int value, int block) {
    return block == 2 ? value >> 1 : block == 4 ? value >> 2 :
        block == 3 ? (int)(((unsigned)value * 43691u) >> 17) : value;
}

// value % (2 * block), for values from 0 to 98303.
static inline int mosaicPeriodMod(int value, int block) {
    return value - (mosaicBlockDiv(value, block) >> 1) * 2 * block;
}

// 0 red, 1 green, 2 blue.
static inline int mosaicColor(int siteX, int siteY, int pattern) {
    const int index = siteY * 2 + siteX;
    return index == pattern ? 0 : index == (pattern ^ 3) ? 2 : 1;
}

static inline int mosaicLevel(int siteX, int siteY, int pattern) {
    const int index = siteY * 2 + siteX;
    return index == pattern ? 0 : index == (pattern ^ 3) ? 3 : siteY + 1;
}

static inline int mosaicBinColor(const Mosaic* m, int x, int y) {
    return mosaicColor(mosaicBlockDiv(x + m->phaseX, m->block) & 1, mosaicBlockDiv(y + m->phaseY, m->block) & 1,
                       m->blockCfa);
}

static inline int mosaicSearchRadius(const Mosaic* m) { return 2 * m->block < 8 ? 2 * m->block : 8; }

// How far from a site the remosaic reads, in sites.
static inline int mosaicReach(const Mosaic* m) {
    const int search = mosaicSearchRadius(m);
    return search > 2 * m->block - 1 ? search : 2 * m->block - 1;
}

static float mosaicEncode(const Mosaic* m, int x, int y, int level) {
    const float value = (float)m->read(m->context, x, y);
    const float black = m->black[level], white = m->white[level];
    if (m->identity) return mosaicClamp(value, black, white);
    int source = mosaicLevel(mosaicBlockDiv(x + m->phaseX, m->block) & 1, mosaicBlockDiv(y + m->phaseY, m->block) & 1,
                             m->blockCfa);
    if (source == 1 || source == 2) source = ((source - 1) ^ (m->phaseY & 1)) + 1;
    const float sourceBlack = m->black[source], sourceWhite = m->white[source];
    const float normalized = mosaicClamp((value - sourceBlack) / fmaxf(1.0f, sourceWhite - sourceBlack), 0.0f, 1.25f);
    return mosaicClamp(mosaicRoundEven(normalized * (white - black) + black), black, white);
}

static inline uint32_t mosaicColorMask(uint32_t xMask, uint32_t yMask, int target) {
    if (target == 0) return ~(xMask | yMask);
    if (target == 2) return xMask & yMask;
    return xMask ^ yMask;
}

// The search plan of a site: whether it is copied, and for each direction the distance of the nearest
// same-colour site on the negative and positive side (0 when there is none within reach). Depends only on
// the site's position, not on the picture.
typedef struct {
    int copy;
    int negative[4], positive[4];
} MosaicPlan;

static const int kMosaicDirections[4][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}};

static void mosaicPlan(const Mosaic* m, int x, int y, MosaicPlan* plan) {
    const int cx = x < m->width - 1 ? x : m->width - 1, cy = y < m->height - 1 ? y : m->height - 1;
    const int target = mosaicColor(x & 1, y & 1, m->cfa);
    plan->copy = mosaicBinColor(m, cx, cy) == target;
    if (plan->copy) return;
    const int b = m->block, period = 2 * b;
    const int redX = (m->blockCfa & 1) * b, redY = (m->blockCfa >> 1) * b;
    const int px = mosaicPeriodMod(cx + m->phaseX + redX, b), py = mosaicPeriodMod(cy + m->phaseY + redY, b);
    uint32_t wave = ((1u << b) - 1u) << b;
    wave |= (wave << period) | (wave << (2 * period));
    const uint32_t xp = wave >> (px + 1), yp = wave >> (py + 1);
    const uint32_t xn = ~(wave >> (period - px)), yn = ~(wave >> (period - py));
    const uint32_t xc = px < b ? 0u : 0xffu, yc = py < b ? 0u : 0xffu;
    const uint32_t masks[4][2] = {{mosaicColorMask(xn, yc, target), mosaicColorMask(xp, yc, target)},
                                  {mosaicColorMask(xc, yn, target), mosaicColorMask(xc, yp, target)},
                                  {mosaicColorMask(xn, yn, target), mosaicColorMask(xp, yp, target)},
                                  {mosaicColorMask(xn, yp, target), mosaicColorMask(xp, yn, target)}};
    const uint32_t limit = (1u << mosaicSearchRadius(m)) - 1u;
    for (int k = 0; k < 4; ++k) {
        const uint32_t negative = masks[k][0] & limit, positive = masks[k][1] & limit;
        plan->negative[k] = negative ? __builtin_ctz(negative) + 1 : 0;
        plan->positive[k] = positive ? __builtin_ctz(positive) + 1 : 0;
    }
}

static inline int mosaicInside(const Mosaic* m, int x, int y) {
    return x >= 0 && y >= 0 && x < m->width && y < m->height;
}

// One output site, exactly as the GPU program computes it.
static int mosaicSite(const Mosaic* m, int x, int y) {
    const int cfa = m->cfa;
    const int level = mosaicLevel(x & 1, y & 1, cfa);
    const int cx = x < m->width - 1 ? x : m->width - 1, cy = y < m->height - 1 ? y : m->height - 1;
    const float black = m->black[level], white = m->white[level];
    MosaicPlan plan;
    mosaicPlan(m, x, y, &plan);
    if (plan.copy) return (int)mosaicEncode(m, cx, cy, level);
    float bestValue = -1.0f, bestScore = 1e9f;
    for (int k = 0; k < 4; ++k) {
        const int dx = kMosaicDirections[k][0], dy = kMosaicDirections[k][1];
        const int dn = plan.negative[k], dp = plan.positive[k];
        const int hasNegative = dn && mosaicInside(m, cx - dx * dn, cy - dy * dn);
        const int hasPositive = dp && mosaicInside(m, cx + dx * dp, cy + dy * dp);
        float value, score;
        if (hasNegative && hasPositive) {
            const float a = mosaicEncode(m, cx - dx * dn, cy - dy * dn, level);
            const float c = mosaicEncode(m, cx + dx * dp, cy + dy * dp, level);
            const float total = (float)(dn + dp);
            value = (a * (float)dp + c * (float)dn) / total;
            score = fabsf(c - a) / total + 0.015f * total;
        } else if (hasNegative || hasPositive) {
            value = hasNegative ? mosaicEncode(m, cx - dx * dn, cy - dy * dn, level)
                                : mosaicEncode(m, cx + dx * dp, cy + dy * dp, level);
            score = 256.0f + (float)(hasNegative ? dn : dp) * 8.0f;
        } else {
            continue;
        }
        if (score < bestScore) {
            bestScore = score;
            bestValue = value;
        }
    }
    if (bestValue >= 0.0f) return (int)mosaicClamp(mosaicRoundEven(bestValue), black, white);
    const int reach = 2 * m->block - 1 > 1 ? 2 * m->block - 1 : 1;
    const int target = mosaicColor(x & 1, y & 1, cfa);
    float weighted = 0.0f, weights = 0.0f;
    for (int dy = -reach; dy <= reach; ++dy) {
        const int sy = cy + dy;
        if (sy < 0 || sy >= m->height) continue;
        for (int dx = -reach; dx <= reach; ++dx) {
            const int sx = cx + dx;
            if ((dx == 0 && dy == 0) || sx < 0 || sx >= m->width || mosaicBinColor(m, sx, sy) != target) continue;
            const float w = 1.0f / (float)(dx * dx + dy * dy);
            weighted += mosaicEncode(m, sx, sy, level) * w;
            weights += w;
        }
    }
    return (int)(weights > 1e-6f ? mosaicClamp(mosaicRoundEven(weighted / weights), black, white)
                                 : mosaicClamp(mosaicRoundEven(black), 0.0f, white));
}

// ---- Hot pixel removal, matching the GPU hot pixel program ----

typedef struct {
    int block, cfa, blockCfa, phaseX, phaseY;
    int boundX, boundY, boundWidth, boundHeight;
    float black[4], white[4], noiseScale, noiseOffset;
    // A sensor code before hot pixel removal.
    int (*read)(const void* context, int x, int y);
    const void* context;
} MosaicHot;

// The same-colour site offset whole colour periods away, mirrored back inside the bounds. A site already
// inside the bounds is returned unchanged.
static inline int mosaicSameSite(int position, int offset, int block, int start, int length) {
    const int period = 2 * block;
    const int requested = position + offset * period;
    const int phase = mosaicPeriodMod(position, block);
    const int minimum = start + mosaicPeriodMod(phase - mosaicPeriodMod(start, block) + period, block);
    const int last = start + length - 1;
    const int maximum = last - mosaicPeriodMod(mosaicPeriodMod(last, block) - phase + period, block);
    int sample = minimum + abs(requested - minimum);
    sample = maximum - abs(maximum - sample);
    const int high = maximum > minimum ? maximum : minimum;
    return sample < minimum ? minimum : sample > high ? high : sample;
}

// An isolated bright site is replaced by the trimmed mean of its same-colour neighbours.
static int mosaicHotSite(const MosaicHot* h, int x, int y) {
    const int original = h->read(h->context, x, y);
    if (x < h->boundX || y < h->boundY || x >= h->boundX + h->boundWidth || y >= h->boundY + h->boundHeight)
        return original;
    const int block = h->block > 1 ? h->block : 1;
    const int pattern = block > 1 ? h->blockCfa : h->cfa;
    int level = mosaicLevel(mosaicBlockDiv(x + h->phaseX, block) & 1, mosaicBlockDiv(y + h->phaseY, block) & 1, pattern);
    if (block > 1 && (level == 1 || level == 2)) level = ((level - 1) ^ (h->phaseY & 1)) + 1;
    const float black = h->black[level];
    const float range = fmaxf(h->white[level] - black, 1.0f);
    const float value = (float)original;
    const float minimumMargin = fmaxf(range * 0.002f, 6.0f * sqrtf(fmaxf(h->noiseOffset, 0.0f)) * range);
#define MOSAIC_SAME(ox, oy) h->read(h->context, mosaicSameSite(x, ox, block, h->boundX, h->boundWidth), \
                                    mosaicSameSite(y, oy, block, h->boundY, h->boundHeight))
    const float neighbor = (float)MOSAIC_SAME(-1, 0);
    if (value <= neighbor + minimumMargin || value - black <= 2.0f * fmaxf(neighbor - black, 0.0f) + minimumMargin)
        return original;
    float maximum = neighbor, minimum = neighbor, sum = neighbor;
    for (int oy = -1; oy <= 1; ++oy)
        for (int ox = -1; ox <= 1; ++ox) {
            if (oy == 0 && ox <= 0) continue;
            const float sample = (float)MOSAIC_SAME(ox, oy);
            maximum = fmaxf(maximum, sample);
            minimum = fminf(minimum, sample);
            sum += sample;
        }
#undef MOSAIC_SAME
    const float replacement = (sum - maximum - minimum) / 6.0f;
    const float signal = fmaxf(replacement - black, 0.0f) / range;
    const float sigma = sqrtf(fmaxf(h->noiseScale * signal + h->noiseOffset, 0.0f)) * range;
    const float margin = fmaxf(range * 0.002f, 6.0f * sigma);
    const int isolated = value > maximum + margin && value - black > 2.0f * fmaxf(maximum - black, 0.0f) + margin;
    return isolated ? (int)mosaicRoundEven(mosaicClamp(replacement, 0.0f, 65535.0f)) : original;
}

// ---- Output positions of the smaller remosaic outputs ----

static inline int mosaicClampParity(int position, int start, int length) {
    const int low = start + ((start & 1) ^ (position & 1));
    int high = start + length - 1;
    high -= (high & 1) ^ (position & 1);
    return position < low ? low : position > high ? high : position;
}

// The sensor position a preview-size output position is resized from, keeping its Bayer colour.
static inline int mosaicPreviewSite(int position, int cropOrigin, int cropSize, int outputSize, int start, int length) {
    const int center = (position * 2 + 1) * cropSize / outputSize;
    const int site = (cropOrigin * 2 + center + 1 - (position & 1) * 2) / 4 * 2 + (position & 1);
    return mosaicClampParity(site, start, length);
}

// The sensor site near position * block whose Bayer colour and block colour both match the reduced site.
static inline int mosaicReducedSite(int position, int block) {
    const int start = position * block;
    for (int offset = 0; offset < 4; ++offset) {
        const int site = start + offset;
        if ((site & 1) == (position & 1) && (mosaicBlockDiv(site, block) & 1) == (position & 1)) return site;
    }
    return start;
}

#endif
