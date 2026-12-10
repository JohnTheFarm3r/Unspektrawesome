package com.unspektrawesome.preview

import com.unspektrawesome.diagnostics.InternalLogRecorder

/**
 * Leaves GPU time to photo processing when the viewfinder alone keeps the GPU almost fully busy.
 * The viewfinder's own GPU time is followed while no photo is processed. If it exceeds [HEAVY_SHARE]
 * of the frame time, every third viewfinder frame is skipped until the photos are processed.
 * Skipped frames still reach the capture features; only their drawing is skipped.
 */
internal class ProcessingGpuYield {
    private var load = 0.0
    private var active = false
    private var frames = 0
    private var skipped = 0

    /** Records the GPU time of one viewfinder frame against its frame time. */
    @Synchronized
    fun record(gpuMs: Double, frameNs: Long, processing: Boolean) {
        if (!processing) {
            if (active) {
                InternalLogRecorder.event("PreviewCadence", "processing_yield ended skipped=$skipped")
                active = false
            }
            if (gpuMs.isFinite() && gpuMs > 0.0 && frameNs > 0) {
                val share = gpuMs * 1_000_000.0 / frameNs
                load = if (load <= 0.0) share else load + (share - load) * 0.1
            }
        } else if (!active && load > HEAVY_SHARE) {
            InternalLogRecorder.event("PreviewCadence", "processing_yield started load=${"%.2f".format(load)}")
            active = true
            frames = 0
            skipped = 0
        }
    }

    /** True when this frame's drawing should be skipped. */
    @Synchronized
    fun skip(): Boolean {
        if (!active || ++frames % 3 != 0) return false
        skipped++
        return true
    }

    private companion object {
        const val HEAVY_SHARE = 0.8
    }
}
