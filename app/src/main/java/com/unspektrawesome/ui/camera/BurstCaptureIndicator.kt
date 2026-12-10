package com.unspektrawesome.ui.camera

import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.animation.animateColorAsState
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.burst.BurstStatus
import com.unspektrawesome.language.AppLanguage
import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.language.LanguageText as Text
import kotlinx.coroutines.delay
import java.util.Locale

private const val BURST_FPS = 30
private const val SECONDS = " s"

/** What the BURST shutter shows, kept across the moments the recorder clears its own counts. */
internal class BurstShutterDisplay(val status: BurstStatus, val before: Float, val after: Float, val beforeFrames: Int,
    val savedFrames: Int, val message: String?) {
    val saving get() = !status.busy && status.saving > 0
    val full get() = status.buffered >= status.preShutterSeconds * BURST_FPS
}

@Composable
internal fun rememberBurstShutterDisplay(state: BurstStatus): BurstShutterDisplay {
    // Frames kept from before the press arrive in one step; the rest are counted after it.
    var beforeFrames by remember { mutableIntStateOf(0) }
    var savedFrames by remember { mutableIntStateOf(0) }
    if (state.busy && beforeFrames == 0 && state.captured > 0) beforeFrames = state.captured
    if (state.busy && state.captured > 0) savedFrames = state.captured
    if (!state.busy && state.saving == 0) beforeFrames = 0
    var message by remember { mutableStateOf<String?>(null) }
    LaunchedEffect(state.message) {
        message = state.message
        if (state.message != null) { delay(2_500); message = null }
    }
    val expected = (state.preShutterSeconds * BURST_FPS).coerceAtLeast(1)
    val beforeTarget = if (state.busy) beforeFrames.coerceAtLeast(1).let { minOf(it, expected) } / expected.toFloat()
        else state.buffered.coerceAtMost(expected) / expected.toFloat()
    val afterTarget = if (state.busy) ((state.captured - beforeFrames).coerceAtLeast(0) / BURST_FPS.toFloat()).coerceIn(0f, 1f) else 0f
    val before by animateFloatAsState(beforeTarget, tween(200))
    val after by animateFloatAsState(afterTarget, tween(120))
    return BurstShutterDisplay(state, before, after, beforeFrames, savedFrames, message)
}

/** The two-half ring outside the shutter: frames kept from before the press on the left, after it on the right. */
@Composable
internal fun Modifier.burstShutterRing(display: BurstShutterDisplay): Modifier {
    val saving = display.saving
    val warn = display.message != null || display.status.memoryLimited
    val beforeColor by animateColorAsState(if (warn) CameraColors.Warning else CameraColors.Accent, tween(200))
    val spin = rememberInfiniteTransition()
    val angle by spin.animateFloat(0f, 360f, infiniteRepeatable(tween(1000, easing = LinearEasing)))
    val status = display.status
    return testTag("Burst status").drawBehind {
        val radius = size.minDimension / 2 + 7.dp.toPx()
        val stroke = 3.5.dp.toPx()
        val topLeft = center - Offset(radius, radius)
        val box = Size(radius * 2, radius * 2)
        drawCircle(CameraColors.OnViewfinder.copy(alpha = .12f), radius, style = Stroke(stroke))
        if (saving) drawArc(CameraColors.Accent, angle - 90f, 360f * .18f, false, topLeft, box,
            style = Stroke(stroke, cap = StrokeCap.Round))
        else {
            if (display.before > 0f) drawArc(beforeColor, -90f, -180f * display.before, false, topLeft, box, style = Stroke(stroke))
            if (display.after > 0f) drawArc(CameraColors.OnViewfinder, -90f, 180f * display.after, false, topLeft, box, style = Stroke(stroke))
        }
        drawLine(CameraColors.OnViewfinder, Offset(center.x, center.y - radius - 6.dp.toPx()), Offset(center.x, center.y - radius + 6.dp.toPx()),
            2.dp.toPx(), StrokeCap.Round)
    }.languageSemantics { language ->
        contentDescription = language.text("BURST")
        stateDescription = listOfNotNull(
            language.format("Before: {count} s · After: 1 s", mapOf("count" to status.preShutterSeconds)),
            language.format(if (status.busy) "BURST · {count} captured" else "BURST · {count} buffered",
                mapOf("count" to if (status.busy) status.captured else status.buffered)),
            if (status.saving > 0) language.format("Saving BURST · {count}", mapOf("count" to status.saving)) else null,
        ).joinToString(". ")
    }
}

private val BurstMain = TextStyle(fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Bold, letterSpacing = .26.sp,
    textAlign = TextAlign.Center, color = CameraColors.OnAccent)
private val BurstSecond = TextStyle(fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Medium, fontSize = 10.sp,
    lineHeight = 13.sp, textAlign = TextAlign.Center, color = CameraColors.OnAccent.copy(alpha = .6f))

private fun seconds(value: Float) = if (value >= .95f) "${value.roundToIntSafe()}" else String.format(Locale.ROOT, "%.1f", value)
private fun Float.roundToIntSafe() = kotlin.math.round(this).toInt()

/** The state written on the lime BURST key, in place of the mode name. */
@Composable
internal fun BoxScope.BurstShutterLabel(display: BurstShutterDisplay) {
    val status = display.status
    val expected = status.preShutterSeconds * BURST_FPS
    val message = display.message
    if (message != null) {
        Text(message, Modifier.align(Alignment.Center).padding(6.dp), fontSize = 9.sp, lineHeight = 11.sp, maxLines = 3,
            style = BurstMain.copy(color = CameraColors.Warning, fontWeight = FontWeight.SemiBold,
                shadow = Shadow(Color.Black.copy(alpha = .75f), Offset(0f, 1f), 3f)))
        return
    }
    val main: String
    val second: String
    var mainSize = 13
    when {
        status.busy -> { main = status.captured.toString(); second = AppLanguage.text("frames"); mainSize = 20 }
        display.saving -> { main = AppLanguage.text("SAVING"); second = AppLanguage.format("{count} queued", mapOf("count" to status.saving)); mainSize = 12 }
        status.memoryLimited && status.buffered > 0 -> { main = "−" + seconds(status.buffered / BURST_FPS.toFloat()) + SECONDS; second = AppLanguage.text("memory") }
        display.full -> { main = "−" + status.preShutterSeconds + SECONDS; second = "+1" + SECONDS }
        else -> { main = status.buffered.coerceAtMost(expected).toString() + "/" + expected; second = AppLanguage.text("buffer") }
    }
    val mainLine = mainSize * 1.32f
    Text(main, Modifier.align(Alignment.Center).offset(y = (-14 + mainLine / 2).dp),
        translate = false, maxLines = 1, softWrap = false,
        style = BurstMain.copy(fontSize = mainSize.sp, lineHeight = mainLine.sp))
    Text(second, Modifier.align(Alignment.Center).offset(y = (4 + 6.6f).dp), maxLines = 1, softWrap = false,
        translate = false, style = BurstSecond)
}

/** Count of frames being saved, pinned to the gallery thumbnail's corner. */
@Composable
internal fun BoxScope.BurstThumbnailBadge(display: BurstShutterDisplay?) {
    if (display == null || !display.saving || display.savedFrames <= 0) return
    Box(Modifier.align(Alignment.TopEnd).offset(7.dp, (-7).dp).defaultMinSize(22.dp, 20.dp)
        .background(CameraColors.Accent, RoundedCornerShape(10.dp)).padding(horizontal = 6.dp),
        contentAlignment = Alignment.Center) {
        Text(display.savedFrames.toString(), translate = false, maxLines = 1,
            style = TextStyle(fontFamily = CameraTypography.Readout, fontWeight = FontWeight.SemiBold, fontSize = 11.sp,
                lineHeight = 14.sp, color = CameraColors.OnAccent))
    }
}
