package com.unspektrawesome.preview

import com.unspektrawesome.capture.FrameGeometrySnapshot
import com.unspektrawesome.vulkan.params.RawShaderParameters
import java.nio.ByteBuffer
import kotlin.math.ln

internal object RawSceneSampler {
    private const val COLUMNS = 12
    private const val ROWS = 8

    fun sample(bytes: ByteBuffer, raw: RawShaderParameters, geometry: FrameGeometrySnapshot): FloatArray? {
        val width = raw.rawWidth
        val height = raw.rawHeight
        if (width < 2 || height < 2 || geometry.sourceSize.width != width || geometry.sourceSize.height != height) return null
        val rowBytes = when (raw.rawFormat) {
            RawShaderParameters.RAW_FORMAT_SENSOR -> width.toLong() * 2
            RawShaderParameters.RAW_FORMAT_10 -> (width.toLong() + 3) / 4 * 5
            RawShaderParameters.RAW_FORMAT_12 -> (width.toLong() + 1) / 2 * 3
            else -> return null
        }
        if (raw.rowStrideBytes < rowBytes || (height - 1L) * raw.rowStrideBytes + rowBytes > bytes.limit()) return null
        val firstGreenX = if (raw.cfaPattern == RawShaderParameters.CFA_RGGB ||
            raw.cfaPattern == RawShaderParameters.CFA_BGGR) 1 else 0
        val firstRange = (raw.whiteLevelG1 - raw.blackLevelG1).coerceAtLeast(1f)
        val secondRange = (raw.whiteLevelG2 - raw.blackLevelG2).coerceAtLeast(1f)
        val result = FloatArray(COLUMNS * ROWS)
        val bounds = geometry.rawBounds
        val sampler = if (raw.cfaBlockSize > 1) com.unspektrawesome.vulkan.params.RemosaicSampler(raw.toByteBuffer()) { x, y -> read(bytes, raw, x, y) } else null
        fun retainedSample(x: Int, y: Int): Int {
            val minX = bounds.left + ((bounds.left xor x) and 1)
            val minY = bounds.top + ((bounds.top xor y) and 1)
            val maxX = bounds.right - 1 - (((bounds.right - 1) xor x) and 1)
            val maxY = bounds.bottom - 1 - (((bounds.bottom - 1) xor y) and 1)
            return sampler?.sample(x.coerceIn(minX, maxX), y.coerceIn(minY, maxY))
                ?: read(bytes, raw, x.coerceIn(minX, maxX), y.coerceIn(minY, maxY))
        }
        for (row in 0 until ROWS) for (column in 0 until COLUMNS) {
            var green = 0f
            for (y in 0..2) for (x in 0..2) {
                val point = geometry.sourceUv((column + .2f + x * .3f) / COLUMNS,
                    (row + .2f + y * .3f) / ROWS)
                val rawX = ((point.x * width).toInt() and -2).coerceIn(0, (width - 2) and -2)
                val rawY = ((point.y * height).toInt() and -2).coerceIn(0, (height - 2) and -2)
                green += ((retainedSample(rawX + firstGreenX, rawY) - raw.blackLevelG1) / firstRange).coerceIn(0f, 1f)
                green += ((retainedSample(rawX + 1 - firstGreenX, rawY + 1) - raw.blackLevelG2) / secondRange).coerceIn(0f, 1f)
            }
            result[row * COLUMNS + column] = ln((green / 18f).coerceAtLeast(.0001f))
        }
        return result
    }

    data class Highlights(
        /** Brightest channel of the 98th percentile 2x2 site, as a fraction of the white level. */
        val p98: Double,
        /** Share of 2x2 sites with a channel at or near the white level. */
        val clipped: Double,
        /** Center-weighted mean of the green samples, as a fraction of the white level. */
        val centerGreen: Double,
        val timeMs: Long,
    )

    /** Clipping statistics of the RAW frame used to keep the brightest areas from blowing out. */
    fun highlights(bytes: ByteBuffer, raw: RawShaderParameters, timeMs: Long): Highlights? {
        val width = raw.rawWidth
        val height = raw.rawHeight
        if (width < 4 || height < 4) return null
        val rowBytes = when (raw.rawFormat) {
            RawShaderParameters.RAW_FORMAT_SENSOR -> width.toLong() * 2
            RawShaderParameters.RAW_FORMAT_10 -> (width.toLong() + 3) / 4 * 5
            RawShaderParameters.RAW_FORMAT_12 -> (width.toLong() + 1) / 2 * 3
            else -> return null
        }
        if (raw.rowStrideBytes < rowBytes || (height - 1L) * raw.rowStrideBytes + rowBytes > bytes.limit()) return null
        val black = floatArrayOf(raw.blackLevelR, raw.blackLevelG1, raw.blackLevelG2, raw.blackLevelB).min()
        val white = floatArrayOf(raw.whiteLevelR, raw.whiteLevelG1, raw.whiteLevelG2, raw.whiteLevelB).max()
        val range = (white - black).coerceAtLeast(1f)
        val greenX = if (raw.cfaPattern == RawShaderParameters.CFA_RGGB || raw.cfaPattern == RawShaderParameters.CFA_BGGR) 1 else 0
        val grid = 48
        val peaks = DoubleArray(grid * grid)
        var clipped = 0
        var weighted = 0.0
        var weights = 0.0
        var count = 0
        for (gy in 0 until grid) for (gx in 0 until grid) {
            val x = (gx.toLong() * (width - 4) / (grid - 1)).toInt() and -2
            val y = (gy.toLong() * (height - 4) / (grid - 1)).toInt() and -2
            var peak = 0.0
            for (dy in 0..1) for (dx in 0..1)
                peak = maxOf(peak, ((read(bytes, raw, x + dx, y + dy) - black) / range).toDouble())
            peaks[count++] = peak
            if (peak >= CLIPPED_FRACTION) clipped++
            val green = ((read(bytes, raw, x + greenX, y) - black) / range).toDouble().coerceAtLeast(0.0)
            val fx = gx / (grid - 1.0) - .5
            val fy = gy / (grid - 1.0) - .5
            val weight = kotlin.math.exp(-(fx * fx + fy * fy) / .08)
            weighted += green * weight
            weights += weight
        }
        peaks.sort()
        return Highlights(peaks[((count - 1) * .98).toInt()].coerceAtLeast(0.0), clipped.toDouble() / count,
            weighted / weights, timeMs)
    }

    private const val CLIPPED_FRACTION = .97

    /** Coarse green-channel statistics of the RAW codes, used to diagnose exposure and level mismatches. */
    fun levelSummary(bytes: ByteBuffer, raw: RawShaderParameters): String? {
        val width = raw.rawWidth
        val height = raw.rawHeight
        if (width < 4 || height < 4) return null
        val rowBytes = when (raw.rawFormat) {
            RawShaderParameters.RAW_FORMAT_SENSOR -> width.toLong() * 2
            RawShaderParameters.RAW_FORMAT_10 -> (width.toLong() + 3) / 4 * 5
            RawShaderParameters.RAW_FORMAT_12 -> (width.toLong() + 1) / 2 * 3
            else -> return null
        }
        if (raw.rowStrideBytes < rowBytes || (height - 1L) * raw.rowStrideBytes + rowBytes > bytes.limit()) return null
        val greenX = if (raw.cfaPattern == RawShaderParameters.CFA_RGGB || raw.cfaPattern == RawShaderParameters.CFA_BGGR) 1 else 0
        val values = IntArray(48 * 48)
        var count = 0
        for (gy in 0 until 48) for (gx in 0 until 48) {
            val x = ((gx.toLong() * (width - 4) / 47).toInt() and -2) + greenX
            val y = (gy.toLong() * (height - 4) / 47).toInt() and -2
            values[count++] = read(bytes, raw, x, y)
        }
        values.sort()
        val black = raw.blackLevelG1
        val white = raw.whiteLevelG1
        val range = (white - black).coerceAtLeast(1f)
        val mean = values.average()
        val nearWhite = values.count { it >= white - range * .02f }
        val aboveWhite = values.count { it > white }
        fun pct(p: Double) = values[((values.size - 1) * p).toInt()]
        val normalizedMean = ((mean - black) / range).coerceAtLeast(1e-6)
        return "green_codes min=${values.first()} p10=${pct(.1)} p50=${pct(.5)} p90=${pct(.9)} p99=${pct(.99)} " +
            "max=${values.last()} mean=${"%.1f".format(java.util.Locale.ROOT, mean)} black=$black white=$white " +
            "mean_norm=${"%.4f".format(java.util.Locale.ROOT, normalizedMean)} " +
            "mean_ev_vs_white=${"%.2f".format(java.util.Locale.ROOT, kotlin.math.log2(normalizedMean))} " +
            "near_white=${nearWhite}/$count above_white=$aboveWhite " +
            "bits_used=${32 - Integer.numberOfLeadingZeros(values.last())}"
    }

    internal fun read(bytes: ByteBuffer, raw: RawShaderParameters, x: Int, y: Int): Int {
        val row = y * raw.rowStrideBytes
        return when (raw.rawFormat) {
            RawShaderParameters.RAW_FORMAT_10 -> {
                val group = row + x / 4 * 5
                ((bytes[group + x % 4].toInt() and 255) shl 2) or
                    ((bytes[group + 4].toInt() ushr (x % 4 * 2)) and 3)
            }
            RawShaderParameters.RAW_FORMAT_12 -> {
                val group = row + x / 2 * 3
                ((bytes[group + x % 2].toInt() and 255) shl 4) or
                    ((bytes[group + 2].toInt() ushr (x % 2 * 4)) and 15)
            }
            else -> (bytes[row + x * 2].toInt() and 255) or
                ((bytes[row + x * 2 + 1].toInt() and 255) shl 8)
        }
    }
}
