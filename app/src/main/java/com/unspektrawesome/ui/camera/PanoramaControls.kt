package com.unspektrawesome.ui.camera

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.LinearOutSlowInEasing
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.animation.expandVertically
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.lerp
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.R
import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.panorama.PanoramaProjection
import com.unspektrawesome.panorama.PanoramaGuide
import com.unspektrawesome.panorama.PanoramaState
import kotlinx.coroutines.delay
import androidx.compose.animation.Crossfade
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.layout.boundsInRoot
import androidx.compose.ui.layout.layout
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import kotlin.math.abs
import kotlin.math.roundToInt
import kotlin.math.sign

internal const val PANORAMA_TRANSITION_MILLIS = 360

@Composable
internal fun PanoramaAutoButton(selected: Boolean, enabled: Boolean, rotation: Float, onClick: () -> Unit,
    modifier: Modifier = Modifier) {
    val haptics = LocalHapticFeedback.current
    val ink = if (!enabled) CameraColors.Muted else if (selected) CameraColors.Accent else CameraColors.Text
    Box(modifier.size(48.dp).previewControlSurface(CircleShape, selected = selected).testTag("Panorama auto")
        .clickable(enabled = enabled, role = Role.Button) {
            haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
            onClick()
        }.languageSemantics { language ->
            contentDescription = language.text("AUTO")
            this.selected = selected
        }, contentAlignment = Alignment.Center) {
        Canvas(Modifier.size(18.dp, 20.dp).animatedCameraRotation(rotation)) {
            val outline = Path().apply {
                moveTo(size.width * .1f, size.height * .9f)
                lineTo(size.width * .5f, size.height * .1f)
                lineTo(size.width * .9f, size.height * .9f)
            }
            drawPath(outline, ink, style = Stroke(1.7.dp.toPx(), cap = StrokeCap.Round))
            drawLine(ink, Offset(size.width * .25f, size.height * .6f),
                Offset(size.width * .75f, size.height * .6f), 1.7.dp.toPx(), StrokeCap.Round)
        }
    }
}

internal data class PanoramaCaptureAnimation(val visible: Boolean, val progress: Float, val state: PanoramaState)

@Composable
internal fun rememberPanoramaCaptureAnimation(state: PanoramaState): PanoramaCaptureAnimation {
    val active = state.enabled && state.busy
    val progress by animateFloatAsState(if (active) 1f else 0f,
        tween(PANORAMA_TRANSITION_MILLIS, easing = FastOutSlowInEasing), label = "Panorama capture transition")
    var retained by remember { mutableStateOf<PanoramaState?>(null) }
    SideEffect {
        if (active) retained = state
        else if (progress == 0f) retained = null
    }
    return PanoramaCaptureAnimation(active || progress > 0f, progress, if (active) state else retained ?: state)
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun PanoramaMenuControls(state: PanoramaState, onExportLater: (Boolean) -> Unit,
    onProjection: (PanoramaProjection) -> Unit = {}) {
    if (state.grid == null) VideoMenuCard {
        Column(Modifier.fillMaxWidth().padding(CameraStyle.QuickMenuRowPadding), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text("Projection", color = CameraColors.Muted, fontSize = 12.sp, lineHeight = 16.sp)
            FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                VideoMenuChoice("Cylindrical", state.projection == PanoramaProjection.CYLINDRICAL,
                    Modifier.testTag("Panorama cylindrical"), enabled = !state.busy) { onProjection(PanoramaProjection.CYLINDRICAL) }
                VideoMenuChoice("Plane", state.projection == PanoramaProjection.PLANE,
                    Modifier.testTag("Panorama plane"), enabled = !state.busy) { onProjection(PanoramaProjection.PLANE) }
            }
        }
    }
    VideoMenuCard {
        Column(Modifier.fillMaxWidth().padding(CameraStyle.QuickMenuRowPadding), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text("Export", color = CameraColors.Muted, fontSize = 12.sp, lineHeight = 16.sp)
            Row(Modifier.fillMaxWidth().height(IntrinsicSize.Min), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                VideoMenuChoice("Later in Gallery", state.exportLater, Modifier.weight(1f).fillMaxHeight().testTag("Panorama export later"), enabled = !state.busy) { onExportLater(true) }
                VideoMenuChoice("Now", !state.exportLater, Modifier.weight(1f).fillMaxHeight().testTag("Panorama export now"), enabled = !state.busy) { onExportLater(false) }
            }
        }
    }
}

@Composable
internal fun BoxScope.PanoramaOverlay(state: PanoramaState, rotation: Float, supported: Boolean,
    onGridAimRadiusChanged: (Double) -> Unit = {}, deviceRotation: Float = rotation) {
    var showFailure by remember(state.enabled, state.guide) { mutableStateOf(state.enabled && state.guide in setOf(PanoramaGuide.FAILED, PanoramaGuide.SHORT)) }
    LaunchedEffect(state.enabled, state.guide) { if (showFailure) { delay(2_500); showFailure = false } }
    // Problems with the camera itself stay as a line of text; guidance for the sweep is shown as a chip.
    val notice = when {
        !supported -> "Manual exposure is unavailable on this lens"
        state.grid?.available == false -> "Motion sensor unavailable"
        else -> null
    }
    val hint = if (notice != null) null else panoramaHint(state, showFailure)
    val ready = state.enabled && state.grid == null && !state.busy && supported
    val visible = state.enabled && (state.recording || state.grid != null || ready || notice != null || hint != null)
    var retainedState by remember { mutableStateOf(state.copy(preview = null)) }
    var retainedNotice by remember { mutableStateOf(notice) }
    SideEffect { if (visible) { retainedState = state.copy(preview = null); retainedNotice = notice } }
    val displayedState = if (visible) state else retainedState
    val displayedNotice = if (visible) notice else retainedNotice
    var overlayTop by remember { mutableStateOf(0f) }
    AnimatedVisibility(visible, Modifier.fillMaxSize().onGloballyPositioned { overlayTop = it.boundsInRoot().top },
        enter = fadeIn(tween(180, delayMillis = 140)), exit = fadeOut(tween(260))) { Box(Modifier.fillMaxSize()) {
        val guideRotation = displayedState.grid?.takeIf { displayedState.recording }?.orientationDegrees
            ?.let { if (it == 270) -90f else it.toFloat() }
            // Guides are drawn relative to the captured frame, so they follow how the phone is held.
            ?: if (displayedState.recording || displayedState.grid != null) deviceRotation else rotation
        RotatingCameraPanel(guideRotation, Modifier.fillMaxSize(), maxWidth = Dp.Infinity) {
            Box(Modifier.fillMaxSize().testTag("Panorama guidance").languageSemantics { language ->
                contentDescription = language.text(if (!supported) "Manual exposure is unavailable on this lens" else if (displayedState.grid != null) "Aim at the highlighted circle and hold steady" else displayedState.guide.text)
                liveRegion = LiveRegionMode.Polite
            }) {
                if (displayedState.grid != null && supported && displayedState.grid.available)
                    GridCaptureGuide(displayedState.grid, displayedState.recording, displayedState.panels,
                        displayedState.exportLater, onGridAimRadiusChanged)
                AnimatedVisibility(displayedState.grid == null && supported && (displayedState.recording || ready),
                    Modifier.fillMaxSize(),
                    enter = fadeIn(tween(180)) + scaleIn(tween(260, easing = FastOutSlowInEasing), initialScale = .97f),
                    exit = fadeOut(tween(180))) { PanoramaAlignmentGuide(displayedState) }
                // In 3×3 a stopped capture has no band above the picture, so its message sits on the picture.
                if (displayedState.grid != null && hint != null) CaptureGuideChip(hint.text, hint.icon,
                    Modifier.align(Alignment.BottomCenter).padding(bottom = 66.dp), warning = hint.warning)
                var lastNotice by remember { mutableStateOf(displayedNotice) }
                SideEffect { if (displayedNotice != null) lastNotice = displayedNotice }
                AnimatedVisibility(displayedNotice != null,
                    Modifier.align(Alignment.BottomCenter).padding(16.dp).widthIn(max = 260.dp),
                    enter = fadeIn(tween(160)) + expandVertically(tween(200)), exit = fadeOut(tween(120)) + shrinkVertically(tween(200))) {
                    (displayedNotice ?: lastNotice)?.let { Text(it, modifier = Modifier.fillMaxWidth(), color = CameraColors.Text, fontSize = 13.sp, lineHeight = 17.sp,
                        fontWeight = FontWeight.Medium, textAlign = TextAlign.Center,
                        style = TextStyle(shadow = Shadow(Color.Black, Offset(0f, 1f), 4f))) }
                }
            }
        }
        // While sweeping, the hint sits in the empty band above the picture, clear of the image.
        var lastHint by remember { mutableStateOf(hint) }
        SideEffect { if (hint != null) lastHint = hint }
        if (displayedState.grid == null) AnimatedVisibility(hint != null, Modifier.align(Alignment.TopCenter).layout { measurable, constraints ->
                val placeable = measurable.measure(constraints.copy(minWidth = 0, minHeight = 0))
                layout(placeable.width, placeable.height) { placeable.place(0, (46.dp.toPx() - overlayTop).roundToInt()) }
            }, enter = fadeIn(tween(160)), exit = fadeOut(tween(160))) {
            (hint ?: lastHint)?.let { shown ->
                Crossfade(shown) { current ->
                    CaptureGuideChip(current.text, current.icon, surface = GuideChipSurface.SOLID, warning = current.warning,
                        iconRotation = current.iconRotation)
                }
            }
        }
    } }
}

private data class PanoramaHint(val text: String, val icon: Int, val warning: Boolean, val iconRotation: Float = 0f)

private fun panoramaHint(state: PanoramaState, failure: Boolean): PanoramaHint? {
    if (failure) return if (state.guide == PanoramaGuide.FAILED || state.grid != null)
        PanoramaHint("Capture stopped", R.drawable.ic_guide_circle_stop, true)
    else PanoramaHint("Move farther", R.drawable.ic_guide_move_horizontal, true)
    if (!state.recording || state.grid != null) return null
    val back = when (state.direction) { 1 -> R.drawable.ic_guide_arrow_left; -1 -> R.drawable.ic_guide_arrow_right
        2 -> R.drawable.ic_guide_arrow_up; else -> R.drawable.ic_guide_arrow_down }
    return when (state.guide) {
        PanoramaGuide.LEFT -> PanoramaHint("Keep moving left", R.drawable.ic_guide_arrow_left, false)
        PanoramaGuide.RIGHT -> PanoramaHint("Keep moving right", R.drawable.ic_guide_arrow_right, false)
        PanoramaGuide.UP -> PanoramaHint("Keep moving up", R.drawable.ic_guide_arrow_up, false)
        PanoramaGuide.DOWN -> PanoramaHint("Keep moving down", R.drawable.ic_guide_arrow_down, false)
        PanoramaGuide.START -> PanoramaHint("Move slowly left or right", R.drawable.ic_guide_move_horizontal, false)
        // The marker sits above the line when the camera points too high, so the fix is to tilt down.
        PanoramaGuide.LEVEL -> if (!state.horizontal) PanoramaHint("Keep level", R.drawable.ic_guide_arrow_left, true,
                if (state.drift < 0) 0f else 180f)
            else if (state.drift < 0) PanoramaHint("Keep level · tilt down a little", R.drawable.ic_guide_arrow_down, true)
            else PanoramaHint("Keep level · tilt up a little", R.drawable.ic_guide_arrow_up, true)
        PanoramaGuide.SLOW -> PanoramaHint("Slow down", R.drawable.ic_guide_gauge, true)
        PanoramaGuide.RETURN -> PanoramaHint("Move back to the last frame", back, true)
        PanoramaGuide.DETAIL -> PanoramaHint("More overlap", back, true)
        PanoramaGuide.LIMIT -> PanoramaHint("Tap the shutter to finish", R.drawable.ic_guide_circle_stop, false)
        else -> null
    }
}

/** Reusable drawing objects for the sweep guide, so the animation does not allocate while it runs. */
private class PanoramaGuidePaints(density: Float) {
    val shadowStroke = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        style = android.graphics.Paint.Style.STROKE
        strokeCap = android.graphics.Paint.Cap.ROUND
        strokeJoin = android.graphics.Paint.Join.ROUND
        setShadowLayer(1.6f * density, 0f, density, 0xBF000000.toInt())
    }
    val shadowFill = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        style = android.graphics.Paint.Style.FILL
        setShadowLayer(1.6f * density, 0f, density, 0xBF000000.toInt())
    }
    val chevron = android.graphics.Path()
    val back = android.graphics.Path()
    val rect = android.graphics.RectF()
    val dash = PathEffect.dashPathEffect(floatArrayOf(3 * density, 6 * density))
    val boxDash = PathEffect.dashPathEffect(floatArrayOf(5 * density, 5 * density))
    // Recent sweep progress, for the speed bars: time, frames plus progress, and the smoothed rate.
    val speed = FloatArray(3)
}

@Composable
private fun PanoramaAlignmentGuide(state: PanoramaState) {
    val density = LocalDensity.current
    val paints = remember(density) { PanoramaGuidePaints(density.density) }
    val recording = state.recording
    val direction = state.direction.sign
    val warning = recording && state.guide in setOf(PanoramaGuide.LEVEL, PanoramaGuide.SLOW, PanoramaGuide.RETURN, PanoramaGuide.DETAIL)
    val lost = recording && state.guide in setOf(PanoramaGuide.RETURN, PanoramaGuide.DETAIL)
    val limit = recording && state.guide == PanoramaGuide.LIMIT
    val slow = recording && state.guide == PanoramaGuide.SLOW
    val level = recording && state.guide == PanoramaGuide.LEVEL
    // Along the line: behind the gate while moving toward the next frame, ahead of it when too fast or too far.
    val along by animateFloatAsState(when {
        !recording || direction == 0 -> 0f
        limit -> 1000f
        lost -> 94f
        slow -> 22f
        else -> -(1f - state.progress.coerceIn(0f, 1f)) * 42f
    }, tween(180))
    val drift by animateFloatAsState(if (level) state.drift.coerceIn(-.2f, .2f) * 120f else 0f, tween(180))
    val ink by animateColorAsState(if (warning) CameraColors.Warning else CameraColors.Accent, tween(200))
    val gate by animateColorAsState(if (warning) CameraColors.Warning else CameraColors.OnViewfinder, tween(200))
    val loop = rememberInfiniteTransition()
    val march by loop.animateFloat(0f, 1f, infiniteRepeatable(tween(900, easing = LinearEasing)))
    // How fast the sweep goes, estimated from how quickly frames and progress add up.
    val now = android.os.SystemClock.uptimeMillis().toFloat()
    val total = state.frames + state.progress.coerceIn(0f, 1f)
    val samples = paints.speed
    if (!recording) { samples[0] = now; samples[1] = total; samples[2] = 0f }
    else if (now - samples[0] >= 250f) {
        val rate = ((total - samples[1]).coerceAtLeast(0f) / ((now - samples[0]) / 1000f)).coerceAtMost(20f)
        samples[2] = samples[2] * .6f + rate * .4f
        samples[0] = now; samples[1] = total
    }
    val bars = if (slow) 7 else (samples[2] * 1.5f).roundToInt().coerceIn(if (recording && direction != 0) 1 else 0, 5)
    Canvas(Modifier.fillMaxSize().testTag("Panorama alignment guide")) {
        val dp = density.density
        val length = if (state.horizontal) size.width else size.height
        val half = length / 2 - 12 * dp
        val sign = if (direction == 0) 1 else direction
        withTransform({
            translate(center.x, center.y)
            if (!state.horizontal) rotate(90f, Offset.Zero)
        }) {
            // The rail: a dotted line across the picture, lime where the sweep has already been.
            drawLine(CameraColors.GuideShade.copy(alpha = .45f), Offset(-half, 0f), Offset(half, 0f), 4 * dp, StrokeCap.Round)
            drawLine(CameraColors.OnViewfinder.copy(alpha = .5f), Offset(-half, 0f), Offset(half, 0f), 1.4f * dp, StrokeCap.Round,
                pathEffect = paints.dash)
            val dotAlong = sign * along.coerceAtMost(half / dp - 5f) * dp
            val dot = Offset(dotAlong, drift * dp)
            if (recording && direction != 0) {
                val start = -sign * (half - (if (limit) 5 else 13) * dp)
                drawIntoCanvas { canvas ->
                    paints.shadowStroke.color = CameraColors.Accent.toArgb()
                    paints.shadowStroke.strokeWidth = 2.4f * dp
                    canvas.nativeCanvas.drawLine(start, 0f, dotAlong, 0f, paints.shadowStroke)
                }
                drawLine(CameraColors.Accent, Offset(start, -9 * dp), Offset(start, 9 * dp), 2.4f * dp, StrokeCap.Round)
            }
            if (lost) {
                // Where the last captured frame was, to find the way back.
                val box = Offset(-sign * 62 * dp, 0f)
                drawRoundRect(CameraColors.Accent.copy(alpha = .06f), box - Offset(48 * dp, 60 * dp), Size(96 * dp, 120 * dp),
                    CornerRadius(10 * dp))
                drawRoundRect(CameraColors.Accent, box - Offset(48 * dp, 60 * dp), Size(96 * dp, 120 * dp), CornerRadius(10 * dp),
                    style = Stroke(1.6f * dp, pathEffect = paints.boxDash))
            }
            // The gate in the middle that the marker should stay in.
            drawRoundRect(CameraColors.GuideShade.copy(alpha = .18f), Offset(-30 * dp, -22 * dp), Size(60 * dp, 44 * dp), CornerRadius(12 * dp))
            drawRoundRect(CameraColors.GuideShade.copy(alpha = .45f), Offset(-30 * dp, -22 * dp), Size(60 * dp, 44 * dp), CornerRadius(12 * dp),
                style = Stroke(4 * dp))
            drawRoundRect(gate, Offset(-30 * dp, -22 * dp), Size(60 * dp, 44 * dp), CornerRadius(12 * dp), style = Stroke(1.6f * dp))
            drawIntoCanvas { canvas ->
                val native = canvas.nativeCanvas
                paints.chevron.rewind()
                paints.chevron.moveTo(-5 * dp, -8 * dp); paints.chevron.lineTo(4 * dp, 0f); paints.chevron.lineTo(-5 * dp, 8 * dp)
                paints.shadowStroke.strokeWidth = 2.6f * dp
                fun chevron(x: Float, facing: Int, color: Color, alpha: Float) {
                    if (alpha <= 0f) return
                    paints.shadowStroke.color = color.copy(alpha = alpha.coerceIn(0f, 1f)).toArgb()
                    native.save()
                    native.translate(x, 0f)
                    if (facing < 0) native.scale(-1f, 1f)
                    native.drawPath(paints.chevron, paints.shadowStroke)
                    native.restore()
                }
                // Each row of chevrons drifts outward by one spacing per loop, fading at the far end.
                fun row(from: Float, spacing: Float, facing: Int, color: Color, alphas: FloatArray) {
                    val last = alphas.lastIndex
                    for (index in 0..alphas.size) {
                        val place = index - 1 + march
                        val alpha = when {
                            place < 0f -> (place + 1f) * alphas[0]
                            place >= last -> alphas[last] * (1f - (place - last))
                            else -> alphas[place.toInt()] + (alphas[place.toInt() + 1] - alphas[place.toInt()]) * (place - place.toInt())
                        }
                        chevron(from + facing * place * spacing, facing, color, alpha)
                    }
                }
                when {
                    !recording || direction == 0 -> for (facing in intArrayOf(-1, 1))
                        row(facing * 56 * dp, 18 * dp, facing, CameraColors.OnViewfinder, floatArrayOf(1f, .6f, .3f))
                    slow -> row(dotAlong + sign * 30 * dp, 12 * dp, sign, CameraColors.Warning, floatArrayOf(1f, .8f, .6f, .4f, .25f))
                    lost -> row(dotAlong - sign * 28 * dp, 18 * dp, -sign, CameraColors.Warning, floatArrayOf(1f, .6f, .3f))
                    !limit && !level -> row(sign * 56 * dp, 20 * dp, sign, CameraColors.Accent, floatArrayOf(1f, .6f, .3f))
                }
                if (slow) drawLine(CameraColors.Warning.copy(alpha = .5f), Offset(dotAlong - sign * 32 * dp, 0f),
                    Offset(dotAlong - sign * 7 * dp, 0f), 10 * dp, StrokeCap.Round)
                if (level && abs(drift) > 1f) {
                    // An arrow inside the gate pointing back toward the line.
                    val toward = if (dot.y < 0) 1f else -1f
                    drawLine(CameraColors.Warning, Offset(0f, -toward * 14 * dp), Offset(0f, -toward * 4 * dp), 2 * dp, StrokeCap.Round)
                    paints.back.rewind()
                    paints.back.moveTo(-5 * dp, -toward * 9 * dp); paints.back.lineTo(0f, -toward * 3 * dp); paints.back.lineTo(5 * dp, -toward * 9 * dp)
                    paints.shadowStroke.clearShadowLayer()
                    paints.shadowStroke.color = CameraColors.Warning.toArgb()
                    paints.shadowStroke.strokeWidth = 2 * dp
                    native.drawPath(paints.back, paints.shadowStroke)
                    paints.shadowStroke.setShadowLayer(1.6f * dp, 0f, dp, 0xBF000000.toInt())
                }
                // Speed bars under the gate: lime while comfortable, amber when too fast.
                if (recording && direction != 0 && !lost && !limit) for (index in 0 until 7) {
                    val barHeight = (6 + 1.2f * index) * dp
                    val left = -21 * dp + index * 6.4f * dp
                    val color = when {
                        slow -> CameraColors.Warning
                        index < bars -> if (index >= 5) CameraColors.Warning else CameraColors.Accent
                        else -> CameraColors.OnViewfinder.copy(alpha = .3f)
                    }
                    paints.shadowFill.color = color.toArgb()
                    paints.rect.set(left, 40 * dp - barHeight, left + 4 * dp, 40 * dp)
                    native.drawRoundRect(paints.rect, dp, dp, paints.shadowFill)
                }
            }
            drawCircle((if (recording) ink else CameraColors.Accent).copy(alpha = .22f), 13 * dp, dot)
            drawCircle(if (recording) ink else CameraColors.Accent, 7 * dp, dot)
            drawCircle(CameraColors.GuideShade.copy(alpha = .5f), 7 * dp, dot, style = Stroke(2 * dp))
        }
    }
    if (state.recording && state.guide in setOf(PanoramaGuide.RETURN, PanoramaGuide.DETAIL)) Box(Modifier.fillMaxSize()) {
        // Label above the box that marks the last captured frame.
        val sign = if (direction == 0) 1 else direction
        CompositionLocalProvider(com.unspektrawesome.language.LocalTextOverPicture provides false) {
            Text("Last frame", Modifier.align(Alignment.Center).graphicsLayer { if (!state.horizontal) rotationZ = 90f }
                .offset { if (state.horizontal) IntOffset((-sign * 62).dp.roundToPx(), (-73).dp.roundToPx())
                    else IntOffset(73.dp.roundToPx(), (-sign * 62).dp.roundToPx()) },
                color = CameraColors.OnViewfinder, maxLines = 1, softWrap = false,
                style = TextStyle(fontFamily = EditorSans, fontWeight = FontWeight.Medium, fontSize = 11.5.sp, lineHeight = 14.sp,
                    shadow = Shadow(Color.Black.copy(alpha = .75f), Offset(0f, 1.dp.value * density.density), 3.2f * density.density)))
        }
    }
}

@Composable
internal fun PanoramaPreviewDock(state: PanoramaState, rotation: Float, modifier: Modifier = Modifier, cardWidth: Dp = Dp.Unspecified) {
    RotatingCameraPanel(rotation, modifier.testTag("Panorama preview dock"), maxWidth = Dp.Infinity) {
        val bitmap = state.preview
        val firstImage = remember { Animatable(0f) }
        LaunchedEffect(bitmap != null) {
            if (bitmap != null) firstImage.animateTo(1f, tween(240, easing = LinearOutSlowInEasing))
            else firstImage.snapTo(0f)
        }
        val density = LocalDensity.current
        val warning = state.recording && state.guide in setOf(PanoramaGuide.LEVEL, PanoramaGuide.SLOW, PanoramaGuide.RETURN, PanoramaGuide.DETAIL)
        val edgeColor by animateColorAsState(if (warning) CameraColors.Warning else CameraColors.Accent, tween(200))
        val glow = remember(density) { android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
            style = android.graphics.Paint.Style.FILL
        } }
        val clip = remember { android.graphics.Path() }
        val source = remember { android.graphics.Rect() }
        val target = remember { android.graphics.RectF() }
        val tile = remember { android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG or android.graphics.Paint.FILTER_BITMAP_FLAG) }
        val restDash = remember(density) { PathEffect.dashPathEffect(floatArrayOf(4 * density.density, 3 * density.density)) }
        val shape = RoundedCornerShape(16.dp)
        Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
            Box((if (cardWidth != Dp.Unspecified) Modifier.width(cardWidth) else Modifier.fillMaxWidth()).fillMaxHeight()
                .clip(shape).background(CameraColors.Well, shape)
                .border(1.dp, CameraColors.OnViewfinder.copy(alpha = .06f), shape)
                .testTag("Panorama live preview").languageSemantics { language ->
                    contentDescription = language.text(if (state.grid != null) "3×3" else "PANORAMA")
                    stateDescription = language.format(if (state.grid != null) "{count} of 9 panels · exposure locked" else "{count} panorama frames · exposure locked", mapOf("count" to state.frames))
                }) {
                val image = remember(bitmap) { bitmap?.asImageBitmap() }
                val vertical = !state.horizontal
                // Vertical sweeps are shown turned on their side, so they grow across the card like sideways ones.
                val growth = when (state.direction) { -1, -2 -> -1; else -> 1 }
                Canvas(Modifier.fillMaxSize()) {
                    val dp = density.density
                    val area = Rect(10 * dp, 10 * dp, size.width - 10 * dp, size.height - 30 * dp)
                    var edge = if (growth > 0) area.left else area.right
                    if (image != null && state.grid == null) {
                        val sourceWidth = if (vertical) image.height else image.width
                        val sourceHeight = if (vertical) image.width else image.height
                        val shown = (area.height * sourceWidth / sourceHeight).coerceAtMost(area.width)
                        // Only the newest part of a long sweep fits; the image is cut from its start.
                        val visibleSource = (shown / area.height * sourceHeight).roundToInt().coerceIn(1, sourceWidth)
                        val left = if (growth > 0) area.left else area.right - shown
                        edge = if (growth > 0) area.left + shown else area.right - shown
                        drawIntoCanvas { canvas ->
                            val native = canvas.nativeCanvas
                            native.save()
                            clip.rewind()
                            clip.addRoundRect(left, area.top, left + shown, area.bottom, 9 * dp, 9 * dp, android.graphics.Path.Direction.CW)
                            native.clipPath(clip)
                            native.translate(left, if (vertical) area.bottom else area.top)
                            if (vertical) native.rotate(-90f)
                            val sourceOffset = if (growth > 0) sourceWidth - visibleSource else 0
                            // Turned on its side, the start of a vertical sweep is the bottom of its image.
                            if (vertical) source.set(0, image.height - sourceOffset - visibleSource, image.width, image.height - sourceOffset)
                            else source.set(sourceOffset, 0, sourceOffset + visibleSource, image.height)
                            if (vertical) target.set(0f, 0f, area.height, shown) else target.set(0f, 0f, shown, area.height)
                            tile.alpha = (firstImage.value * 255).roundToInt()
                            native.drawBitmap(requireNotNull(bitmap), source, target, tile)
                            native.restore()
                        }
                    } else if (image != null) {
                        val fit = minOf(area.width / image.width, area.height / image.height)
                        val drawn = IntSize((image.width * fit).roundToInt(), (image.height * fit).roundToInt())
                        drawImage(image, dstOffset = IntOffset((center.x - drawn.width / 2f).roundToInt(), (area.center.y - drawn.height / 2f).roundToInt()),
                            dstSize = drawn, alpha = firstImage.value)
                    }
                    if (state.grid != null) return@Canvas
                    // The part still to come, outlined with a faint dashed line.
                    val restStart = if (growth > 0) edge else area.left
                    val restEnd = if (growth > 0) area.right else edge
                    if (restEnd - restStart > 2 * dp && state.guide != PanoramaGuide.LIMIT)
                        drawRoundRect(CameraColors.OnViewfinder.copy(alpha = .2f), Offset(restStart + .5f * dp, area.top + .5f * dp),
                            Size(restEnd - restStart - dp, area.height - dp), CornerRadius(9 * dp),
                            style = Stroke(dp, pathEffect = restDash))
                    if (image == null) return@Canvas
                    // Where the camera points now, and the newest edge of the stitch.
                    val view = if (growth > 0) edge - 50 * dp else edge - 12 * dp
                    drawRoundRect(CameraColors.OnViewfinder, Offset(view + .75f * dp, area.top - 3 * dp + .75f * dp),
                        Size(62 * dp - 1.5f * dp, area.height + 6 * dp - 1.5f * dp), CornerRadius(8 * dp), style = Stroke(1.5f * dp))
                    drawIntoCanvas { canvas ->
                        glow.color = edgeColor.toArgb()
                        glow.setShadowLayer(8 * dp, 0f, 0f, edgeColor.toArgb())
                        val x = if (growth > 0) edge else edge - 2 * dp
                        canvas.nativeCanvas.drawRoundRect(x, area.top - 4 * dp, x + 2 * dp, area.bottom + 4 * dp, dp, dp, glow)
                    }
                }
                // Frames so far and the locked exposure, along the bottom of the card.
                val renderer = com.unspektrawesome.language.LocalAppLanguage.current.renderer
                val footer = TextStyle(fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Medium, fontSize = 11.sp,
                    lineHeight = 14.sp, color = CameraColors.GuideMuted)
                if (state.grid == null) Row(Modifier.align(Alignment.BottomStart).fillMaxWidth().padding(start = 12.dp, end = 12.dp, bottom = 7.dp),
                    horizontalArrangement = Arrangement.SpaceBetween) {
                    val count = state.frames.toString()
                    val label = renderer.format("{n} frames", mapOf("n" to count))
                    val at = label.indexOf(count)
                    androidx.compose.material3.Text(androidx.compose.ui.text.buildAnnotatedString {
                        append(label)
                        if (at >= 0) addStyle(androidx.compose.ui.text.SpanStyle(color = CameraColors.OnViewfinder), at, at + count.length)
                    }, style = footer, maxLines = 1)
                    Text("AE · AWB · AF locked", style = footer, maxLines = 1)
                }
            }
        }
    }
}
