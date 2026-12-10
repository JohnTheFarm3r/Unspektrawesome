package com.unspektrawesome.settings

import android.content.Context
import android.content.res.Configuration
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

/**
 * Light or dark interface for the whole app. Auto follows the phone's dark theme setting.
 * The values are read while drawing, so every screen switches as soon as the choice or the phone's setting changes.
 */
object AppAppearance {
    /** Paints the window behind the app in the Paper background before anything is drawn, so the start does not flash. */
    fun paintWindow(activity: android.app.Activity) {
        val background = com.unspektrawesome.ui.camera.CameraColors.Background
        activity.window.setBackgroundDrawable(android.graphics.drawable.ColorDrawable(android.graphics.Color.argb(
            background.alpha, background.red, background.green, background.blue)))
    }
}
