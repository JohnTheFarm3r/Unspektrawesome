package com.unspektrawesome.burst

import com.unspektrawesome.camera.Rect2d

/** Where a merge reads its frames. */
internal object MergeRegion {
    /**
     * The part of a [width] by [height] frame that a merge reads for a photo that keeps [retained]: the
     * retained area, widened to even rows and to columns in steps of [COLUMN_STEP], so every row starts on a
     * boundary the DSP reads quickly in each packed format. The whole frame when the crop saves nothing or
     * the area cannot be read on its own.
     */
    fun region(retained: Rect2d, width: Int, height: Int, rowBytes: Int, blockSize: Int): Rect2d {
        val whole = Rect2d(0, 0, width, height)
        if (blockSize > 1 || retained.left < 0 || retained.top < 0 || retained.right > width || retained.bottom > height)
            return whole
        val left = retained.left / COLUMN_STEP * COLUMN_STEP
        val right = minOf(width, (retained.right + COLUMN_STEP - 1) / COLUMN_STEP * COLUMN_STEP)
        val top = retained.top and 1.inv()
        val bottom = minOf(height, (retained.bottom + 1) and 1.inv())
        val area = Rect2d(left, top, right, bottom)
        // The merge copies whole rows from the first column on, so the last row may not end past the frame.
        val overrun = left.toLong() * 2 > (height - bottom).toLong() * rowBytes
        return if (bottom < retained.bottom || (area.width() and 1) != 0 || (area.height() and 1) != 0 ||
            area.width() < 64 || area.height() < 64 || area.width().toLong() * area.height() >= width.toLong() * height)
            whole else if (overrun) Rect2d(0, top, width, bottom) else area
    }

    /** Columns per region step: 1024, 640 and 768 bytes in RAW16, RAW10 and RAW12, all multiples of 128. */
    const val COLUMN_STEP = 512
}
