package com.unspektrawesome.diagnostics

/** Spaces out repeating diagnostic lines, writing sooner when something looks wrong. */
object DiagnosticCadence {
    const val SUMMARY_INTERVAL_MS = 5_000L
    const val ALERT_INTERVAL_MS = 1_000L

    @JvmStatic
    fun due(nowMs: Long, lastMs: Long, alert: Boolean): Boolean {
        val elapsed = nowMs - lastMs
        return lastMs == 0L || elapsed >= SUMMARY_INTERVAL_MS || (alert && elapsed >= ALERT_INTERVAL_MS)
    }
}
