package com.unspektrawesome.controls

import android.app.Activity
import android.os.Bundle

/**
 * Started by Android when a supported camera grip is plugged in, once the app was chosen to always handle it.
 * Android grants USB access before starting it, so the camera can read the grip on every connection without
 * asking again. It closes at once and leaves whatever is on screen as it was.
 */
class UsbGripAttachActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        finish()
    }
}
