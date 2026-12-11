package com.unspektrawesome.preview

import com.unspektrawesome.BuildConfig
import java.util.concurrent.TimeUnit

/**
 * Debug-build switch that turns off matching the camera preview's brightness to the RAW frames, to measure its cost.
 *
 * Disable with `adb shell setprop debug.unspektra.isp_match 0`, then restart the app.
 * Clear it with `adb shell setprop debug.unspektra.isp_match ""`.
 */
internal object IspMatchDebug {
    val disabled: Boolean by lazy { BuildConfig.DEBUG && readProperty("debug.unspektra.isp_match") == "0" }

    private fun readProperty(name: String): String? = runCatching {
        val process = ProcessBuilder("/system/bin/getprop", name).start()
        try {
            if (!process.waitFor(500, TimeUnit.MILLISECONDS) || process.exitValue() != 0) null
            else process.inputStream.bufferedReader().use { it.readText().trim() }
        } finally {
            process.destroy()
        }
    }.getOrNull()
}
