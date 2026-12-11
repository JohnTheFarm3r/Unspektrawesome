package com.unspektrawesome.ui.onboarding

import android.content.Context
import java.util.UUID

/**
 * Remembers where each guide is. A guide starts on its own only once, the first time it appears after the app is
 * installed. After the app restarts, a guide that has been on screen counts as done, whether it was finished, skipped
 * or left open. Replaying a guide from settings follows the same rule.
 */
internal class GuideProgressStore(context: Context) {
    private val preferences = context.getSharedPreferences("onboarding", Context.MODE_PRIVATE)

    fun load(name: String, steps: Int): Int {
        val run = preferences.getString(runKey(name), null)
        return when {
            run == currentRun -> preferences.getInt(positionKey(name), 0).coerceIn(0, steps)
            // Shown in an earlier run of the app, or saved by an older version.
            run != null || preferences.contains(positionKey(name)) -> steps
            else -> 0
        }
    }

    /** Call when a guide appears on screen, so it does not start again after the app restarts. */
    fun markShown(name: String) {
        if (preferences.getString(runKey(name), null) != currentRun)
            preferences.edit().putString(runKey(name), currentRun).apply()
    }

    fun save(name: String, step: Int) {
        preferences.edit().putString(runKey(name), currentRun)
            .putInt(positionKey(name), step.coerceAtLeast(0)).apply()
    }

    private fun runKey(name: String) = "${name}_guide_run"
    private fun positionKey(name: String) = "${name}_guide_position"

    private companion object {
        /** New every time the app starts, so progress saved in an earlier run reads as seen. */
        val currentRun: String = UUID.randomUUID().toString()
    }
}
