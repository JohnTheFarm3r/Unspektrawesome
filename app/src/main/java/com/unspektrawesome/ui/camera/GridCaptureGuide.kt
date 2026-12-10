package com.unspektrawesome.ui.camera

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.geometry.lerp
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.layout.layout
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.R
import com.unspektrawesome.language.LocalTextOverPicture
import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.panorama.GRID_CAPTURE_ORDER
import com.unspektrawesome.panorama.GridCaptureState
import com.unspektrawesome.panorama.GridCapturedPanel
import com.unspektrawesome.panorama.gridMultiply
import com.unspektrawesome.panorama.gridTarget
import com.unspektrawesome.panorama.gridTranspose
import com.unspektrawesome.panorama.gridVector
import java.util.Locale
import kotlin.math.*

/** Seconds the aim must stay inside a circle, as counted by the capture. */
private const val GRID_HOLD_SECONDS = 1.5f
private val ORDER_LABELS = Array(10) { it.toString() }

/** Position of each panel in the shooting order, counted from one. */
private fun gridOrderNumber(index: Int) = GRID_CAPTURE_ORDER.indexOf(index) + 1

/** Reusable paints for the parts drawn with a soft shadow or as text. */
private class GridGuidePaints(typeface: android.graphics.Typeface, density: Float) {
    val shadowStroke = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        style = android.graphics.Paint.Style.STROKE
        strokeCap = android.graphics.Paint.Cap.ROUND
        setShadowLayer(1.6f * density, 0f, density, 0xBF000000.toInt())
    }
    val shadowFill = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        style = android.graphics.Paint.Style.FILL
        setShadowLayer(1.6f * density, 0f, density, 0xBF000000.toInt())
    }
    val number = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        this.typeface = typeface
        textAlign = android.graphics.Paint.Align.CENTER
    }
    val clear = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply {
        xfermode = android.graphics.PorterDuffXfermode(android.graphics.PorterDuff.Mode.CLEAR)
    }
    val tile = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG or android.graphics.Paint.FILTER_BITMAP_FLAG)
    val chevron = android.graphics.Path()
    val clip = android.graphics.Path()
    val rect = android.graphics.RectF()
    val source = android.graphics.Rect()
}

@Composable
internal fun GridCaptureGuide(snapshot: GridCaptureState, recording: Boolean, panels: List<GridCapturedPanel>,
    exportLater: Boolean = true, onAimRadiusChanged: (Double) -> Unit = {}) {
    val state = snapshot.motion?.collectAsState()?.value ?: snapshot
    var viewport by remember { mutableStateOf(IntSize.Zero) }
    val density = LocalDensity.current
    val context = LocalContext.current
    val paints = remember(density) { GridGuidePaints(CameraTypography.loadNativeReadout(context), density.density) }
    val updateAimRadius by rememberUpdatedState(onAimRadiusChanged)
    // The capture counts a circle as reached within this distance of the screen centre.
    val aimRadius = with(density) { 18.dp.toPx() }
    LaunchedEffect(viewport, density) {
        if (viewport.width > 0 && viewport.height > 0)
            updateAimRadius(aimRadius.toDouble() / min(viewport.width, viewport.height))
    }
    val lastFrameRotation = remember { arrayOf(state.rotation) }
    SideEffect { if (recording) lastFrameRotation[0] = state.rotation }
    val haptics = LocalHapticFeedback.current
    var previous by remember { mutableIntStateOf(state.captured.size) }
    LaunchedEffect(state.captured.size) {
        if (state.captured.size > previous) haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
        previous = state.captured.size
    }
    val done = !recording && panels.size >= 9
    // Leaving the circle drains the hold ring instead of emptying it at once.
    val holdTarget = if (recording) state.hold else 0f
    // A new circle starts empty; only leaving the same circle drains its ring.
    val holdRing = remember(state.next) { Animatable(0f) }
    LaunchedEffect(state.next, holdTarget) {
        holdRing.animateTo(holdTarget, tween(if (holdTarget < holdRing.value) 250 else 80))
    }
    val hold = holdRing.value
    val panelOpacity by animateFloatAsState(if (recording) 1f else 0f, tween(280))
    val doneFade by animateFloatAsState(if (done) 1f else 0f, tween(320))
    // The plan before capture and the result after it show for a few seconds, then clear the viewfinder.
    var introVisible by remember { mutableStateOf(false) }
    LaunchedEffect(recording, done) {
        introVisible = !recording
        if (introVisible) {
            kotlinx.coroutines.delay(3000)
            introVisible = false
        }
    }
    val intro by animateFloatAsState(if (introVisible) 1f else 0f, tween(if (introVisible) 180 else 400))
    val panelReveals = panels.map { panel ->
        val reveal = remember(panel) { Animatable(0f) }
        LaunchedEffect(panel) { reveal.animateTo(1f, tween(240)) }
        reveal.value
    }
    val textures = remember(panels) { panels.map { panel ->
        android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG or android.graphics.Paint.FILTER_BITMAP_FLAG).apply {
            shader = android.graphics.BitmapShader(panel.bitmap, android.graphics.Shader.TileMode.CLAMP, android.graphics.Shader.TileMode.CLAMP)
        }
    } }
    val vertices = remember { FloatArray(24 * 24 * 12) }
    val coordinates = remember { FloatArray(vertices.size) }
    val projected = remember { FloatArray(25 * 25 * 3) }
    val corners = remember { IntArray(4) }
    val triangles = remember { intArrayOf(0, 1, 2, 1, 3, 2) }
    val frameCorners = remember { FloatArray(8) }

    // A new panel flashes its corners, then the line moves on to the next circle.
    val bracket = remember { Animatable(0f) }
    var showCaptured by remember { mutableStateOf(false) }
    var capturedNumber by remember { mutableIntStateOf(0) }
    var knownPanels by remember { mutableIntStateOf(panels.size) }
    LaunchedEffect(panels.size) {
        val added = panels.size > knownPanels && recording
        knownPanels = panels.size
        if (!added) return@LaunchedEffect
        capturedNumber = panels.size
        showCaptured = true
        bracket.snapTo(1f)
        kotlinx.coroutines.delay(600)
        bracket.animateTo(0f, tween(250))
        kotlinx.coroutines.delay(50)
        showCaptured = false
    }
    val pathMove = remember { Animatable(1f) }
    var pathFrom by remember { mutableIntStateOf(state.next) }
    var pathTo by remember { mutableIntStateOf(state.next) }
    LaunchedEffect(state.next) {
        if (state.next == pathTo) return@LaunchedEffect
        pathFrom = pathTo
        pathTo = state.next
        pathMove.snapTo(0f)
        pathMove.animateTo(1f, tween(280, easing = FastOutSlowInEasing))
    }
    val loop = rememberInfiniteTransition()
    val pulse by loop.animateFloat(0f, 1f, infiniteRepeatable(tween(1200, easing = LinearEasing)))
    val march by loop.animateFloat(0f, 1f, infiniteRepeatable(tween(900, easing = LinearEasing)))

    val width = viewport.width.toFloat()
    val height = viewport.height.toFloat()
    val inverse = gridTranspose(state.rotation)
    fun project(index: Int): Offset? {
        val point = gridVector(inverse, gridTarget(index, state.width, state.height, state.focal))
        if (point[2] <= .05) return null
        return Offset((width * (.5 + state.focal / state.width * point[0] / point[2])).toFloat(),
            (height * (.5 + state.focal / state.height * point[1] / point[2])).toFloat())
    }
    // Direction from the screen centre toward a circle, also for circles behind the camera.
    fun heading(index: Int): Offset {
        val point = gridVector(inverse, gridTarget(index, state.width, state.height, state.focal))
        project(index)?.let { return it - Offset(width / 2, height / 2) }
        return Offset(point[0].toFloat(), point[1].toFloat())
    }
    val edgeInset = with(density) { 14.dp.toPx() }
    fun onScreen(position: Offset?) = position != null && position.x in edgeInset..width - edgeInset &&
        position.y in edgeInset..height - edgeInset
    val active = state.next.takeIf { recording && it !in state.captured }
    val activePosition = active?.let { project(it) }
    val activeVisible = onScreen(activePosition)
    val centre = Offset(width / 2, height / 2)
    val inside = activeVisible && activePosition != null && (activePosition - centre).getDistance() <= aimRadius || hold > 0f
    val activeHeading = active?.let { heading(it) }
    val activeNumber = active?.let { gridOrderNumber(it) } ?: 0

    Box(Modifier.fillMaxSize().onSizeChanged { viewport = it }.clipToBounds()) {
        Canvas(Modifier.fillMaxSize().testTag("3×3 capture targets").languageSemantics { language ->
            contentDescription = language.text("Aim at the highlighted circle and hold steady")
            stateDescription = language.format("{count} of 9 panels", mapOf("count" to state.captured.size))
        }) {
            val dp = density.density
            fun meshPanel(index: Int, panel: GridCapturedPanel, frameInverse: List<Double>): Int {
                val relative = gridMultiply(frameInverse, panel.rotation)
                var count = 0
                for (y in 0..24) for (x in 0..24) {
                    val u = (x / 24.0 - .5) * state.width / state.focal
                    val v = (y / 24.0 - .5) * state.height / state.focal
                    val z = relative[6] * u + relative[7] * v + relative[8]
                    val offset = (y * 25 + x) * 3
                    projected[offset] = (size.width * (.5 + state.focal / state.width * (relative[0] * u + relative[1] * v + relative[2]) / z)).toFloat()
                    projected[offset + 1] = (size.height * (.5 + state.focal / state.height * (relative[3] * u + relative[4] * v + relative[5]) / z)).toFloat()
                    projected[offset + 2] = z.toFloat()
                }
                for (y in 0 until 24) for (x in 0 until 24) {
                    corners[0] = (y * 25 + x) * 3; corners[1] = corners[0] + 3
                    corners[2] = corners[0] + 75; corners[3] = corners[2] + 3
                    if (corners.any { projected[it + 2] <= .15f || !projected[it].isFinite() || !projected[it + 1].isFinite() }) continue
                    if (corners.all { projected[it] < 0 } || corners.all { projected[it] > size.width } ||
                        corners.all { projected[it + 1] < 0 } || corners.all { projected[it + 1] > size.height }) continue
                    for (corner in triangles) {
                        vertices[count] = projected[corners[corner]]
                        coordinates[count++] = (x + corner % 2) / 24f * panel.bitmap.width
                        vertices[count] = projected[corners[corner] + 1]
                        coordinates[count++] = (y + corner / 2) / 24f * panel.bitmap.height
                    }
                }
                if (index == panels.lastIndex) for (corner in 0..3) {
                    val source = (if (corner / 2 == 0) 0 else 24 * 25 + 0) + if (corner % 2 == 0) 0 else 24
                    frameCorners[corner * 2] = projected[source * 3]
                    frameCorners[corner * 2 + 1] = projected[source * 3 + 1]
                }
                return count
            }
            val frameInverse = if (recording) inverse else gridTranspose(lastFrameRotation[0])
            drawIntoCanvas { canvas ->
                val native = canvas.nativeCanvas
                if (panelOpacity > 0f) panels.forEachIndexed { index, panel ->
                    val count = meshPanel(index, panel, frameInverse)
                    textures[index].alpha = (panelOpacity * panelReveals[index] * 255).roundToInt()
                    if (count > 0) native.drawVertices(android.graphics.Canvas.VertexMode.TRIANGLES,
                        count, vertices, 0, coordinates, 0, null, 0, null, 0, 0, textures[index])
                }
                // What is already captured stays clear; the rest of the scene is dimmed.
                if (recording) {
                    val layer = native.saveLayer(0f, 0f, size.width, size.height, null)
                    native.drawColor(CameraColors.GuideShade.copy(alpha = .62f).toArgb())
                    panels.forEachIndexed { index, panel ->
                        val count = meshPanel(index, panel, inverse)
                        if (count > 0) native.drawVertices(android.graphics.Canvas.VertexMode.TRIANGLES,
                            count, vertices, 0, null, 0, null, 0, null, 0, 0, paints.clear)
                    }
                    native.restoreToCount(layer)
                }
            }
            if (!recording && intro > 0f) {
                drawRect(CameraColors.GuideShade.copy(alpha = (.15f + .2f * doneFade) * intro))
                val native = drawContext.canvas.nativeCanvas
                val layer = if (intro < 1f) native.saveLayerAlpha(0f, 0f, size.width, size.height, (intro * 255).roundToInt()) else -1
                if (!done) drawPlanCard(paints, dp)
                if (done) drawDoneCard(paints, dp, panels, doneFade)
                if (layer >= 0) native.restoreToCount(layer)
            }
            if (!recording) return@Canvas

            // Corners of the panel just captured.
            if (bracket.value > 0f && panels.isNotEmpty()) {
                val color = CameraColors.Accent.copy(alpha = bracket.value)
                val leg = 22 * dp
                for (corner in 0..3) {
                    val point = Offset(frameCorners[corner * 2], frameCorners[corner * 2 + 1])
                    val across = Offset(frameCorners[(corner xor 1) * 2], frameCorners[(corner xor 1) * 2 + 1])
                    val along = Offset(frameCorners[(corner xor 2) * 2], frameCorners[(corner xor 2) * 2 + 1])
                    fun toward(target: Offset): Offset {
                        val direction = target - point
                        val length = direction.getDistance().coerceAtLeast(1f)
                        return point + direction * (leg / length)
                    }
                    drawLine(color, point, toward(across), 3 * dp, StrokeCap.Round)
                    drawLine(color, point, toward(along), 3 * dp, StrokeCap.Round)
                }
            }
            // Circles still to come: small on screen, an arrow on the edge when out of view.
            for (index in GRID_CAPTURE_ORDER) {
                if (index in state.captured) continue
                val position = project(index)
                if (onScreen(position)) {
                    if (index == active) continue
                    drawIntoCanvas { canvas ->
                        paints.shadowFill.color = CameraColors.GuideShade.copy(alpha = .35f).toArgb()
                        canvas.nativeCanvas.drawCircle(position!!.x, position.y, 9 * dp, paints.shadowFill)
                        paints.shadowStroke.color = CameraColors.OnViewfinder.copy(alpha = .55f).toArgb()
                        paints.shadowStroke.strokeWidth = 1.2f * dp
                        canvas.nativeCanvas.drawCircle(position.x, position.y, 9 * dp, paints.shadowStroke)
                        paints.number.textSize = 9.5f * density.fontScale * dp
                        paints.number.color = CameraColors.OnViewfinder.copy(alpha = .75f).toArgb()
                        canvas.nativeCanvas.drawText(ORDER_LABELS[gridOrderNumber(index)], position.x, position.y + 3.6f * dp, paints.number)
                    }
                } else drawEdgeArrow(paints, dp, heading(index), gridOrderNumber(index), density.fontScale)
            }
            if (active != null && activeVisible && activePosition != null)
                drawActiveTarget(paints, dp, activePosition, inside, pulse, hold)
            // The dotted line from the reticle to the circle, moving on smoothly after a capture.
            if (active != null && activeVisible && activePosition != null && !inside) {
                val from = project(pathFrom)
                val end = if (pathMove.value < 1f && from != null) lerp(from, activePosition, pathMove.value) else activePosition
                drawGuidePath(paints, dp, centre, end, march)
            }
            drawReticle(paints, dp, centre, inside)
        }
        GridTopChip(state, recording, done, Modifier.align(Alignment.TopCenter).padding(top = 12.dp))
        val chipVisible = !recording && !done || recording && !inside && !showCaptured && active != null
        AnimatedVisibility(!recording && !done && introVisible, Modifier.align(Alignment.Center).offset(y = 117.dp),
            enter = fadeIn(tween(180)), exit = fadeOut(tween(400))) {
            CaptureGuideChip("Tap the shutter, then follow the circles", R.drawable.ic_guide_circle_dot)
        }
        if (recording && chipVisible && activeHeading != null) {
            val warning = !activeVisible
            val angle = Math.toDegrees(atan2(activeHeading.y.toDouble(), activeHeading.x.toDouble())).toFloat()
            if (warning) {
                val sideways = abs(activeHeading.x) >= abs(activeHeading.y)
                val (text, icon) = when {
                    sideways && activeHeading.x < 0 -> "Circle {n} is to the left" to R.drawable.ic_guide_arrow_left
                    sideways -> "Circle {n} is to the right" to R.drawable.ic_guide_arrow_right
                    activeHeading.y < 0 -> "Circle {n} is above" to R.drawable.ic_guide_arrow_up
                    else -> "Circle {n} is below" to R.drawable.ic_guide_arrow_down
                }
                CaptureGuideChip(text, icon, Modifier.align(Alignment.BottomCenter).padding(bottom = 66.dp),
                    warning = true, arguments = mapOf("n" to activeNumber), iconSize = 15.dp)
            } else CaptureGuideChip("Aim at circle {n}", R.drawable.ic_guide_move_up_left,
                Modifier.align(Alignment.BottomCenter).padding(bottom = 66.dp),
                iconRotation = (round((angle + 135f) / 45f) * 45f), arguments = mapOf("n" to activeNumber))
        }
        AnimatedVisibility(done && introVisible, Modifier.align(Alignment.Center).offset(y = 117.dp),
            enter = fadeIn(tween(180)), exit = fadeOut(tween(400))) {
            CaptureGuideChip(if (exportLater) "Export later in Gallery" else "Exporting", R.drawable.ic_guide_images)
        }
        // How long to keep holding, under the circle.
        if (recording && active != null && activeVisible && activePosition != null && hold > 0f) {
            val remaining = String.format(Locale.ROOT, "%.1f", GRID_HOLD_SECONDS * (1f - hold).coerceIn(0f, 1f))
            CompositionLocalProvider(LocalTextOverPicture provides false) {
                Box(Modifier.layout { measurable, constraints ->
                    val placeable = measurable.measure(constraints.copy(minWidth = 0, minHeight = 0))
                    layout(constraints.maxWidth, constraints.maxHeight) {
                        placeable.place(IntOffset((activePosition.x - placeable.width / 2f).roundToInt(),
                            (activePosition.y + 42.dp.toPx()).roundToInt()))
                    }
                }.height(24.dp).background(CameraColors.GuideShade.copy(alpha = .6f), RoundedCornerShape(8.dp))
                    .padding(horizontal = 12.dp), contentAlignment = Alignment.Center) {
                    Text("Hold · {time} s", arguments = mapOf("time" to remaining), color = CameraColors.OnViewfinder, maxLines = 1,
                        softWrap = false, style = TextStyle(fontFamily = EditorSans, fontWeight = FontWeight.Medium,
                            fontSize = 11.5.sp, lineHeight = 14.sp))
                }
            }
        }
        AnimatedVisibility(showCaptured, Modifier.align(Alignment.TopCenter)
            .layout { measurable, constraints ->
                val placeable = measurable.measure(constraints.copy(minWidth = 0, minHeight = 0))
                layout(placeable.width, placeable.height) { placeable.place(0, (height * .337f).roundToInt()) }
            },
            enter = fadeIn(tween(140)) + scaleIn(tween(200), initialScale = .9f), exit = fadeOut(tween(200)) + scaleOut(tween(200), targetScale = .96f)) {
            CaptureGuideChip("Panel {n} captured", R.drawable.ic_guide_check, surface = GuideChipSurface.LIME,
                arguments = mapOf("n" to capturedNumber), iconSize = 16.dp)
        }
    }
}

/** Count of captured panels with a small map of the nine, and whether exposure is held. */
@Composable
private fun GridTopChip(state: GridCaptureState, recording: Boolean, done: Boolean, modifier: Modifier = Modifier) {
    val shape = RoundedCornerShape(12.dp)
    val captured = if (done) 9 else if (recording) state.captured.size else 0
    CompositionLocalProvider(LocalTextOverPicture provides false) {
        Row(modifier.heightIn(min = 34.dp).clip(shape).background(CameraColors.GuideGlass, shape)
            .border(1.dp, CameraColors.OnViewfinder.copy(alpha = .08f), shape)
            .padding(start = 10.dp, end = 12.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Canvas(Modifier.size(22.dp)) {
                val cell = 6.dp.toPx()
                val pitch = 8.dp.toPx()
                val radius = CornerRadius(1.5.dp.toPx())
                for (index in 0..8) {
                    val topLeft = Offset(index % 3 * pitch, index / 3 * pitch)
                    val taken = done || recording && index in state.captured
                    val next = !done && (if (recording) index == state.next && index !in state.captured else index == GRID_CAPTURE_ORDER.first())
                    if (next) drawRoundRect(CameraColors.Accent, topLeft - Offset(1.5.dp.toPx(), 1.5.dp.toPx()),
                        Size(cell + 3.dp.toPx(), cell + 3.dp.toPx()), CornerRadius(3.dp.toPx()))
                    drawRoundRect(when {
                        taken -> CameraColors.Accent
                        next -> CameraColors.OnViewfinder
                        else -> CameraColors.OnViewfinder.copy(alpha = .28f)
                    }, topLeft, Size(cell, cell), radius)
                }
            }
            val count = captured.toString() + " / 9"
            Text(count, translate = false, color = CameraColors.OnViewfinder, maxLines = 1,
                style = TextStyle(fontFamily = CameraTypography.Readout, fontSize = 13.sp, lineHeight = 16.sp))
            Box(Modifier.width(1.dp).height(14.dp).background(CameraColors.GuideDivider))
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                Icon(painterResource(R.drawable.ic_guide_lock), null, Modifier.size(11.dp), tint = CameraColors.Accent)
                Text(if (done) "Saved" else if (recording) "AE · AWB · AF locked" else "AE · AWB · AF auto",
                    color = CameraColors.GuideMuted, maxLines = 1, style = TextStyle(fontFamily = EditorSans,
                        fontWeight = FontWeight.Medium, fontSize = 11.5.sp, lineHeight = 14.sp))
            }
        }
    }
}

/** The nine panels and their order, before the capture starts. */
private fun DrawScope.drawPlanCard(paints: GridGuidePaints, dp: Float) {
    val cardWidth = 136 * dp
    val cardHeight = 160 * dp
    val origin = Offset(center.x - cardWidth / 2, center.y - 94 * dp)
    drawRoundRect(CameraColors.GuideShade.copy(alpha = .55f), origin, Size(cardWidth, cardHeight), CornerRadius(16 * dp))
    drawIntoCanvas { canvas ->
        paints.number.textSize = 11 * dp
        for (index in 0..8) {
            val topLeft = origin + Offset(16 * dp + index % 3 * 36 * dp, 16 * dp + index / 3 * 44 * dp)
            val first = index == GRID_CAPTURE_ORDER.first()
            drawRoundRect(if (first) CameraColors.Accent.copy(alpha = .9f) else CameraColors.OnViewfinder.copy(alpha = .14f),
                topLeft, Size(32 * dp, 40 * dp), CornerRadius(4 * dp))
            drawRoundRect(CameraColors.OnViewfinder.copy(alpha = .35f), topLeft + Offset(.5f * dp, .5f * dp),
                Size(31 * dp, 39 * dp), CornerRadius(4 * dp), style = Stroke(dp))
            paints.number.color = (if (first) CameraColors.OnAccent else CameraColors.OnViewfinder).toArgb()
            canvas.nativeCanvas.drawText(ORDER_LABELS[gridOrderNumber(index)], topLeft.x + 16 * dp, topLeft.y + 24 * dp, paints.number)
        }
    }
}

/** The nine captured panels put together as a small picture once the capture is complete. */
private fun DrawScope.drawDoneCard(paints: GridGuidePaints, dp: Float, panels: List<GridCapturedPanel>, fade: Float) {
    val cardWidth = 156 * dp
    val cardHeight = 198 * dp
    val origin = Offset(center.x - cardWidth / 2, center.y - 124 * dp)
    drawRoundRect(CameraColors.GuideShade.copy(alpha = .72f * fade), origin, Size(cardWidth, cardHeight), CornerRadius(18 * dp))
    drawIntoCanvas { canvas ->
        val native = canvas.nativeCanvas
        paints.tile.alpha = (fade * 255).roundToInt()
        panels.take(9).forEachIndexed { order, panel ->
            val index = GRID_CAPTURE_ORDER[order]
            val left = origin.x + 18 * dp + index % 3 * 40 * dp
            val top = origin.y + 18 * dp + index / 3 * 54 * dp
            paints.rect.set(left, top, left + 38 * dp, top + 52 * dp)
            val bitmap = panel.bitmap
            val scale = max(paints.rect.width() / bitmap.width, paints.rect.height() / bitmap.height)
            val cropWidth = (paints.rect.width() / scale).roundToInt()
            val cropHeight = (paints.rect.height() / scale).roundToInt()
            paints.source.set((bitmap.width - cropWidth) / 2, (bitmap.height - cropHeight) / 2,
                (bitmap.width + cropWidth) / 2, (bitmap.height + cropHeight) / 2)
            paints.clip.rewind()
            paints.clip.addRoundRect(paints.rect, 5 * dp, 5 * dp, android.graphics.Path.Direction.CW)
            native.save()
            native.clipPath(paints.clip)
            native.drawBitmap(bitmap, paints.source, paints.rect, paints.tile)
            native.restore()
        }
    }
}

/** A circle out of view: a dark disc on the edge, pointing toward it, with its number above. */
private fun DrawScope.drawEdgeArrow(paints: GridGuidePaints, dp: Float, heading: Offset, number: Int, fontScale: Float) {
    val inset = 18 * dp
    val scale = min((size.width / 2 - inset) / abs(heading.x).coerceAtLeast(.0001f),
        (size.height / 2 - inset) / abs(heading.y).coerceAtLeast(.0001f))
    val point = center + heading * scale
    drawCircle(CameraColors.GuideShade.copy(alpha = .6f), 13 * dp, point)
    val angle = Math.toDegrees(atan2(heading.y.toDouble(), heading.x.toDouble())).toFloat()
    drawIntoCanvas { canvas ->
        val native = canvas.nativeCanvas
        paints.chevron.rewind()
        paints.chevron.moveTo(-3 * dp, -5 * dp); paints.chevron.lineTo(3 * dp, 0f); paints.chevron.lineTo(-3 * dp, 5 * dp)
        native.save()
        native.translate(point.x, point.y)
        native.rotate(round(angle / 45f) * 45f)
        paints.shadowStroke.color = CameraColors.OnViewfinder.toArgb()
        paints.shadowStroke.strokeWidth = 2 * dp
        paints.shadowStroke.strokeJoin = android.graphics.Paint.Join.ROUND
        paints.shadowStroke.clearShadowLayer()
        native.drawPath(paints.chevron, paints.shadowStroke)
        paints.shadowStroke.setShadowLayer(1.6f * dp, 0f, dp, 0xBF000000.toInt())
        native.restore()
        paints.number.textSize = 9.5f * fontScale * dp
        paints.number.color = CameraColors.OnViewfinder.copy(alpha = .7f).toArgb()
        native.drawText(ORDER_LABELS[number], point.x, point.y - 18 * dp, paints.number)
    }
}

/** The circle to aim at next, with its tick ring, pulse and hold progress. */
private fun DrawScope.drawActiveTarget(paints: GridGuidePaints, dp: Float, position: Offset, locked: Boolean, pulse: Float, hold: Float) {
    if (!locked) for ((radius, alpha) in arrayOf(44f to .18f, 56f to .08f)) {
        drawCircle(CameraColors.Accent.copy(alpha = alpha * (1f - pulse)), radius * dp * (1f + .25f * pulse), position,
            style = Stroke(1.5f * dp))
    }
    drawCircle(CameraColors.Accent.copy(alpha = .08f), 26 * dp, position)
    drawCircle(CameraColors.GuideShade.copy(alpha = .5f), 26 * dp, position, style = Stroke(5 * dp))
    drawCircle(CameraColors.Accent, 26 * dp, position, style = Stroke(1.6f * dp))
    drawIntoCanvas { canvas ->
        paints.shadowStroke.color = CameraColors.OnViewfinder.copy(alpha = .45f).toArgb()
        paints.shadowStroke.strokeWidth = 1.2f * dp
        paints.shadowStroke.strokeCap = android.graphics.Paint.Cap.BUTT
        for (tick in 0 until 24) {
            val angle = tick * PI / 12
            val c = cos(angle).toFloat(); val s = sin(angle).toFloat()
            canvas.nativeCanvas.drawLine(position.x + c * 32 * dp, position.y + s * 32 * dp,
                position.x + c * 36 * dp, position.y + s * 36 * dp, paints.shadowStroke)
        }
        paints.shadowStroke.strokeCap = android.graphics.Paint.Cap.ROUND
    }
    if (hold > 0f) drawArc(CameraColors.Accent, -90f, 360f * hold, false, position - Offset(26 * dp, 26 * dp),
        Size(52 * dp, 52 * dp), style = Stroke(4.5f * dp, cap = StrokeCap.Round))
}

/** Dotted line from the reticle to the circle, with three chevrons walking along it. */
private fun DrawScope.drawGuidePath(paints: GridGuidePaints, dp: Float, from: Offset, to: Offset, march: Float) {
    val direction = to - from
    val length = direction.getDistance()
    if (length < 70 * dp) return
    val unit = direction / length
    val start = from + unit * (26 * dp)
    val end = to - unit * (36 * dp)
    drawLine(CameraColors.GuideShade.copy(alpha = .45f), start, end, 4 * dp, StrokeCap.Round)
    val dash = 8 * dp
    var travelled = 0f
    val span = (end - start).getDistance()
    while (travelled <= span) {
        val a = start + unit * travelled
        val b = start + unit * min(travelled + 2 * dp, span)
        drawLine(CameraColors.Accent, a, b, 1.6f * dp, StrokeCap.Round)
        travelled += dash
    }
    val middle = (start + end) / 2f
    val angle = Math.toDegrees(atan2(unit.y.toDouble(), unit.x.toDouble())).toFloat()
    drawIntoCanvas { canvas ->
        val native = canvas.nativeCanvas
        paints.chevron.rewind()
        paints.chevron.moveTo(-5 * dp, -6 * dp); paints.chevron.lineTo(2 * dp, 0f); paints.chevron.lineTo(-5 * dp, 6 * dp)
        paints.shadowStroke.clearShadowLayer()
        paints.shadowStroke.strokeWidth = 2 * dp
        paints.shadowStroke.strokeJoin = android.graphics.Paint.Join.ROUND
        for (step in 0..3) {
            // Each chevron moves one spacing per loop; the front one fades out as a new one fades in behind.
            val place = step - 1.5f + march
            if (place < -1.5f || place > 1.5f) continue
            val alpha = when {
                place < -1f -> (place + 1.5f) * 2f * .35f
                place > 1f -> (1.5f - place) * 2f
                else -> .35f + .65f * (place + 1f) / 2f
            }
            val point = middle + unit * (place * 10 * dp)
            paints.shadowStroke.color = CameraColors.Accent.copy(alpha = alpha.coerceIn(0f, 1f)).toArgb()
            native.save()
            native.translate(point.x, point.y)
            native.rotate(angle)
            native.drawPath(paints.chevron, paints.shadowStroke)
            native.restore()
        }
        paints.shadowStroke.setShadowLayer(1.6f * dp, 0f, dp, 0xBF000000.toInt())
    }
}

/** The aiming mark in the middle of the screen; lime once it is inside the circle. */
private fun DrawScope.drawReticle(paints: GridGuidePaints, dp: Float, centre: Offset, locked: Boolean) {
    val ink = (if (locked) CameraColors.Accent else CameraColors.OnViewfinder).toArgb()
    drawIntoCanvas { canvas ->
        val native = canvas.nativeCanvas
        paints.shadowStroke.color = ink
        paints.shadowStroke.strokeWidth = 1.6f * dp
        native.drawCircle(centre.x, centre.y, 11 * dp, paints.shadowStroke)
        native.drawLine(centre.x + 15 * dp, centre.y, centre.x + 21 * dp, centre.y, paints.shadowStroke)
        native.drawLine(centre.x - 15 * dp, centre.y, centre.x - 21 * dp, centre.y, paints.shadowStroke)
        native.drawLine(centre.x, centre.y + 15 * dp, centre.x, centre.y + 21 * dp, paints.shadowStroke)
        native.drawLine(centre.x, centre.y - 15 * dp, centre.x, centre.y - 21 * dp, paints.shadowStroke)
        paints.shadowFill.color = ink
        native.drawCircle(centre.x, centre.y, 1.8f * dp, paints.shadowFill)
    }
}
