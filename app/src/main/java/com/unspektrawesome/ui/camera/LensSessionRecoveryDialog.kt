package com.unspektrawesome.ui.camera

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material3.CircularProgressIndicator
import com.unspektrawesome.language.LanguageText as Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.DialogProperties
import com.unspektrawesome.R
import com.unspektrawesome.preview.LensSessionRecovery
import com.unspektrawesome.preview.LensSessionRecoveryPhase
import com.unspektrawesome.preview.LensSessionRecoveryStatus

private val RingSize = 76.dp
private val RingStroke = 4.5.dp

@Composable
internal fun LensSessionRecoveryDialog(
    status: LensSessionRecoveryStatus,
    onCancel: () -> Unit,
    onRetry: () -> Unit,
    onLensSettings: () -> Unit,
    onClose: () -> Unit = {},
) {
    CameraCenteredDialog(onDismiss = { if (status.busy) onCancel() else onClose() },
        properties = DialogProperties(dismissOnClickOutside = !status.busy),
        modifier = Modifier.testTag("Lens session recovery dialog")) {
        RecoveryRing(status)
        if (status.busy) RetryPips(status)
        Text("Camera {lensName} failed to start", Modifier.padding(top = 6.dp),
            arguments = mapOf("lensName" to status.lensName), color = CameraColors.Text, fontSize = 18.sp, lineHeight = 23.sp,
            fontWeight = FontWeight.Bold, textAlign = TextAlign.Center)
        if (status.busy) {
            Text(when {
                status.phase == LensSessionRecoveryPhase.WAITING ->
                    "Retry ${status.retriesStarted + 1} of 3 in ${status.retryInSeconds} " +
                        if (status.retryInSeconds == 1) "second…" else "seconds…"
                status.manual -> "Configuring lens session…"
                else -> "Retry ${status.retriesStarted} of 3: configuring…"
            }, modifier = Modifier.fillMaxWidth().testTag("Lens session progress text"),
                color = CameraColors.Accent, fontSize = 12.5.sp, lineHeight = 17.sp, fontWeight = FontWeight.Bold,
                textAlign = TextAlign.Center)
            Text("Trying again with this lens profile’s settings.", color = CameraColors.Muted,
                fontSize = 13.sp, lineHeight = 19.sp, textAlign = TextAlign.Center)
        } else {
            Text("Lens session configuration failed", color = CameraColors.Text,
                fontSize = 14.sp, lineHeight = 20.sp, fontWeight = FontWeight.Medium, textAlign = TextAlign.Center)
            Text("Try again, adjust this lens in Lens Profiles, or close this dialog to choose another lens.",
                color = CameraColors.Muted, fontSize = 13.sp, lineHeight = 19.sp, textAlign = TextAlign.Center)
        }
        status.detail?.let {
            Text(it, color = CameraColors.Muted, fontSize = 12.sp, lineHeight = 17.sp, textAlign = TextAlign.Center)
            Text("Check the custom vendor overrides in this lens profile, or turn them off to use the regular session.",
                color = CameraColors.Muted, fontSize = 12.sp, lineHeight = 17.sp, textAlign = TextAlign.Center)
        }
        Box(Modifier.padding(top = 12.dp)) {
            if (status.busy) {
                CameraDialogButtonRow {
                    CameraDialogButton("Cancel", primary = false, onClick = onCancel, modifier = Modifier.weight(1f))
                    CameraDialogButton("Lens Settings", primary = false, onClick = onLensSettings,
                        modifier = Modifier.weight(1f), filled = true)
                }
            } else {
                androidx.compose.foundation.layout.Column(verticalArrangement =
                    androidx.compose.foundation.layout.Arrangement.spacedBy(8.dp)) {
                    CameraDialogButton("Retry", primary = true, onClick = onRetry, modifier = Modifier.fillMaxWidth())
                    CameraDialogButtonRow {
                        CameraDialogButton("Lens Settings", primary = false, onClick = onLensSettings,
                            modifier = Modifier.weight(1f))
                        CameraDialogButton("Close", primary = false, onClick = onClose, modifier = Modifier.weight(1f))
                    }
                }
            }
        }
    }
}

/** Countdown to the next attempt, a spinner while the lens is configured, and a closed red ring once it failed. */
@Composable
private fun RecoveryRing(status: LensSessionRecoveryStatus) {
    val waiting = status.phase == LensSessionRecoveryPhase.WAITING
    val remaining by animateFloatAsState(
        if (waiting) status.retryInSeconds * 1000f / LensSessionRecovery.RETRY_DELAY_MS else 1f,
        tween(if (waiting) 1000 else 0), label = "Retry countdown")
    Box(Modifier.size(RingSize).then(if (status.busy) Modifier.testTag("Lens session progress") else Modifier)
        .clearAndSetSemantics { }, contentAlignment = Alignment.Center) {
        when {
            status.phase == LensSessionRecoveryPhase.CONFIGURING -> {
                Canvas(Modifier.fillMaxSize()) { ringTrack(CameraColors.Track) }
                CircularProgressIndicator(Modifier.fillMaxSize(), color = CameraColors.Accent, strokeWidth = RingStroke,
                    strokeCap = StrokeCap.Round)
                CameraIcon(R.drawable.ic_sleek_camera, Modifier.size(20.dp), color = CameraColors.Faint)
            }
            waiting -> {
                Canvas(Modifier.fillMaxSize()) {
                    ringTrack(CameraColors.Track)
                    val stroke = RingStroke.toPx()
                    drawArc(CameraColors.Accent, -90f, 360f * remaining, false, Offset(stroke / 2, stroke / 2),
                        Size(size.width - stroke, size.height - stroke), style = Stroke(stroke, cap = StrokeCap.Round))
                }
                androidx.compose.material3.Text(status.retryInSeconds.toString(), color = CameraColors.Text,
                    fontSize = 28.sp, lineHeight = 32.sp, fontWeight = FontWeight.Bold,
                    style = androidx.compose.ui.text.TextStyle(fontFeatureSettings = "tnum"))
            }
            else -> {
                Canvas(Modifier.fillMaxSize()) { ringTrack(CameraColors.FocusFailed) }
                CameraIcon(R.drawable.ic_sleek_x, Modifier.size(24.dp), color = CameraColors.FocusFailed)
            }
        }
    }
}

/** Three short bars under the ring: the attempts made so far in grey, and the one that is coming in orange. */
@Composable
private fun RetryPips(status: LensSessionRecoveryStatus) {
    val current = if (status.phase == LensSessionRecoveryPhase.WAITING) status.retriesStarted + 1
        else status.retriesStarted.coerceAtLeast(1)
    androidx.compose.foundation.layout.Row(Modifier.clearAndSetSemantics { },
        horizontalArrangement = androidx.compose.foundation.layout.Arrangement.spacedBy(5.dp)) {
        repeat(3) { index ->
            val color = when {
                index == current - 1 -> CameraColors.Accent
                index < current -> CameraColors.Faint
                else -> CameraColors.Track
            }
            Box(Modifier.size(16.dp, 4.dp).background(color, androidx.compose.foundation.shape.RoundedCornerShape(50)))
        }
    }
}

private fun androidx.compose.ui.graphics.drawscope.DrawScope.ringTrack(color: androidx.compose.ui.graphics.Color) {
    val stroke = RingStroke.toPx()
    drawCircle(color, radius = (size.minDimension - stroke) / 2, style = Stroke(stroke))
}
