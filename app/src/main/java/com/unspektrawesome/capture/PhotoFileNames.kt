package com.unspektrawesome.capture

import java.time.Instant
import java.time.ZoneId
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter
import java.util.Locale

internal object PhotoFileNames {
    private val dateFormat = DateTimeFormatter.ofPattern("yyyyMMdd_HHmmss_SSS", Locale.US)

    fun baseName(capturedAtMillis: Long, utcOffsetSeconds: Int?): String {
        val instant = Instant.ofEpochMilli(capturedAtMillis)
        val offset = utcOffsetSeconds?.let(ZoneOffset::ofTotalSeconds)
            ?: ZoneId.systemDefault().rules.getOffset(instant)
        return "Unspektrawesome_${dateFormat.format(instant.atOffset(offset))}"
    }

    /** Photo name with the preset name after the time, so names still sort by capture time. */
    fun photoName(capturedAtMillis: Long, utcOffsetSeconds: Int?, preset: String?): String {
        val clean = preset?.trim()
            ?.replace(Regex("[\\\\/:*?\"<>|\\p{Cntrl}]"), "")
            ?.replace(Regex("\\s+"), "-")
            ?.trim('.', '-', '_')
        val base = baseName(capturedAtMillis, utcOffsetSeconds)
        return if (clean.isNullOrEmpty()) base else "${base}_$clean"
    }
}
