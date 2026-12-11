package com.unspektrawesome.ui.camera

import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.language.AppLanguage
import androidx.compose.ui.layout.boundsInRoot
import androidx.compose.ui.layout.onGloballyPositioned

import android.graphics.Bitmap
import android.graphics.ImageDecoder
import android.net.Uri
import android.util.Size
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.Crossfade
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.snapping.rememberSnapFlingBehavior
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.LocalTextStyle
import com.unspektrawesome.language.LanguageText as Text
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.BlendMode
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.CompositingStrategy
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.camera.CameraDescriptor
import com.unspektrawesome.preview.CameraControlState
import com.unspektrawesome.spektra.SpektraFilmParams
import com.unspektrawesome.spektra.SpektraLook
import kotlinx.coroutines.launch
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.util.Locale
import kotlin.math.*

internal enum class CameraGlyph { Settings, Manual, Gallery, Flip, Grid, Timer, Chevron }
internal val LocalCameraRotation = compositionLocalOf { 0f }

@Composable
internal fun CameraGlyphIcon(glyph: CameraGlyph, modifier: Modifier = Modifier, color: Color = CameraColors.Text, shadow: Boolean = false) {
    val drawable = when (glyph) {
        CameraGlyph.Settings -> com.unspektrawesome.R.drawable.ic_sleek_settings
        CameraGlyph.Manual -> com.unspektrawesome.R.drawable.ic_sleek_sliders_horizontal
        CameraGlyph.Gallery -> com.unspektrawesome.R.drawable.ic_sleek_image
        CameraGlyph.Flip -> com.unspektrawesome.R.drawable.ic_sleek_refresh_cw
        CameraGlyph.Grid -> com.unspektrawesome.R.drawable.ic_sleek_grid_3x3
        CameraGlyph.Timer -> com.unspektrawesome.R.drawable.ic_sleek_timer
        CameraGlyph.Chevron -> com.unspektrawesome.R.drawable.ic_sleek_chevron_right
    }
    if (shadow) ShadowedCameraIcon(drawable, modifier.size(20.dp), color) else CameraIcon(drawable, modifier.size(20.dp), controlInk(color))
}

@Composable
internal fun CameraRoundAction(description: String, glyph: CameraGlyph, onClick: () -> Unit, modifier: Modifier = Modifier, active: Boolean = false, enabled: Boolean = true) {
    Box(modifier.size(48.dp).paperRaised(CircleShape, overPicture = OverPicture.SOLID)
        .then(if (active) Modifier.border(1.5.dp, CameraColors.Accent, CircleShape) else Modifier)
        .clickable(enabled, role = Role.Button, onClick = onClick).languageSemantics { language -> contentDescription = language.text(description) }, contentAlignment = Alignment.Center) {
        CameraGlyphIcon(glyph, Modifier.animatedCameraRotation(LocalCameraRotation.current), color = if (!enabled) CameraColors.Muted else if (active) CameraColors.Accent else CameraColors.Text,
            shadow = true)
    }
}

@Composable
internal fun LookSummary(params: SpektraFilmParams, expanded: Boolean, onClick: () -> Unit, modifier: Modifier = Modifier) {
    val rotation = LocalCameraRotation.current
    val height = (48f + (LocalDensity.current.fontScale - 1f).coerceIn(0f, 1f) * 16f).dp
    val stock = SpektraFilmParams.FILM_LABELS.getOrNull(params.film).orEmpty().removePrefix("Kodak ").removePrefix("Fujifilm ")
    val format = SpektraLook.formats.getOrNull(params.filmFormat).orEmpty().replace("Standard ", "").replace("Super ", "S") + "mm"
    val paper = if (params.isMonochromeFilm) "" else
        SpektraFilmParams.PAPER_LABELS.getOrNull(params.paper).orEmpty().removePrefix("Kodak ").removePrefix("Fujifilm ")
    Row(modifier.height(height).previewControlSurface(CircleShape)
        .clickable(role = Role.Button, onClick = onClick).languageSemantics { language -> contentDescription = language.text("Choose film stock"); stateDescription = language.text(if (expanded) "Expanded" else "Collapsed") }
        .padding(horizontal = 6.dp, vertical = 2.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        if (abs(rotation) == 90f) {
            listOf(if (params.enabled) stock else "spektrafilm OFF", format, paper).filter { it.isNotEmpty() }.forEach { label ->
                OrientedLookPanel(true, rotation, Modifier.weight(1f).height(height - 4.dp)) {
                    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                        Text(label, color = controlInk(CameraColors.Text), fontSize = 11.sp, lineHeight = 14.sp, textAlign = TextAlign.Center)
                    }
                }
            }
        } else Text((if (params.enabled) "$stock  ·  $format  ·  $paper" else "spektrafilm OFF  ·  $stock").trimEnd(' ', '·'), modifier = Modifier.weight(1f), color = controlInk(CameraColors.Text),
            fontSize = 12.sp, lineHeight = 16.sp, maxLines = 2, overflow = TextOverflow.Ellipsis, textAlign = TextAlign.Center)
        CameraGlyphIcon(CameraGlyph.Chevron, Modifier.size(16.dp).animatedCameraRotation(rotation))
    }
}

@Composable
internal fun SensorExposureRail(controls: CameraControlState, onChange: (Int) -> Boolean,
    expanded: Boolean, onExpandedChange: (Boolean) -> Unit, modifier: Modifier = Modifier) {
    val minimum = controls.exposureCompensationMin
    val maximum = controls.exposureCompensationMax
    CameraAdjustmentRail(
        title = if (controls.autoExposure) "EV" else "M",
        description = "Sensor exposure compensation",
        expanded = expanded,
        onExpandedChange = onExpandedChange,
        value = controls.exposureCompensation,
        minimum = minimum,
        maximum = maximum,
        supported = minimum < maximum && controls.autoExposure,
        label = { if (it == 0) "0.0" else String.format(Locale.ROOT, "%+.1f", it * controls.exposureCompensationStepEv) },
        onChange = onChange,
        modifier = modifier,
    )
}

@Composable
internal fun ShadowsRail(value: Float, onChange: (Float) -> Unit,
    expanded: Boolean, onExpandedChange: (Boolean) -> Unit, modifier: Modifier = Modifier) {
    CameraAdjustmentRail(
        title = "SH",
        description = "Shadows",
        expanded = expanded,
        onExpandedChange = onExpandedChange,
        value = (value * 20f).roundToInt(),
        minimum = 0,
        maximum = 20,
        supported = true,
        label = { String.format(Locale.ROOT, "%.2f", it / 20f) },
        onChange = { onChange(it / 20f); true },
        modifier = modifier,
    )
}

@Composable
internal fun HighlightCompressionRail(value: Float, onChange: (Float) -> Unit,
    expanded: Boolean, onExpandedChange: (Boolean) -> Unit, modifier: Modifier = Modifier) {
    CameraAdjustmentRail(
        title = "HC",
        description = "Highlight Compression",
        expanded = expanded,
        onExpandedChange = onExpandedChange,
        value = (value * 20f).roundToInt(),
        minimum = -20,
        maximum = 20,
        supported = true,
        label = { if (it == 0) "0.00" else String.format(Locale.ROOT, "%+.2f", it / 20f) },
        onChange = { onChange(it / 20f); true },
        modifier = modifier,
    )
}

@Composable
internal fun AeBalanceRail(value: Float, supported: Boolean, onChange: (Float) -> Unit,
    expanded: Boolean, onExpandedChange: (Boolean) -> Unit, modifier: Modifier = Modifier) {
    CameraAdjustmentRail(
        title = "AE BAL",
        description = "AE balance",
        expanded = expanded,
        onExpandedChange = onExpandedChange,
        value = (com.unspektrawesome.camera.exposure.AeBalance.normalize(value) * 10).roundToInt(),
        minimum = -30,
        maximum = 30,
        supported = supported,
        label = { if (it == 0) "0.0" else String.format(Locale.ROOT, "%+.1f", it / 10f) },
        valueDescription = {
            when {
                it == 0 -> "Balanced"
                it < 0 -> "Lower ISO ${abs(it) / 10f} stops"
                else -> "Faster shutter ${it / 10f} stops"
            }
        },
        onChange = { onChange(it / 10f); true },
        modifier = modifier.testTag("AE balance rail"),
    )
}

@Composable
private fun CameraAdjustmentRail(
    title: String,
    description: String,
    expanded: Boolean,
    onExpandedChange: (Boolean) -> Unit,
    value: Int,
    minimum: Int,
    maximum: Int,
    supported: Boolean,
    label: (Int) -> String,
    onChange: (Int) -> Boolean,
    modifier: Modifier,
    valueDescription: (Int) -> String = label,
) {
    val haptics = LocalHapticFeedback.current
    val rotation = rememberAnimatedCameraRotation(LocalCameraRotation.current)
    val landscapeFraction = abs(sin(Math.toRadians(rotation.toDouble()))).toFloat()
    CollapsibleCameraRail(title, description, label(value), valueDescription(value), supported,
        expanded, onExpandedChange, modifier) { onInteraction ->
        val changeValue: (Int) -> Boolean = {
            onInteraction()
            onChange(it)
        }
        Column(
            Modifier.width(42.dp).railGlass().padding(top = 7.dp, bottom = 6.dp),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            RotatingCameraPanel(LocalCameraRotation.current, Modifier.heightIn(max = 42.dp)) {
                CameraRailReadings(title)
            }
            Spacer(Modifier.height(3.6.dp))
            if (minimum >= maximum) {
                Box(Modifier.fillMaxWidth().weight(1f), contentAlignment = Alignment.Center) {
                    Text("…", color = CameraColors.Muted, fontSize = 20.sp)
                }
            } else key(minimum, maximum) {
                val listState = rememberLazyListState(maximum - value.coerceIn(minimum, maximum))
                val fling = rememberPanelFlingBehavior(default = rememberSnapFlingBehavior(listState))
                val scope = rememberCoroutineScope()
                val currentOnChange by rememberUpdatedState(changeValue)
                val currentSupported by rememberUpdatedState(supported)
                val currentValue by rememberUpdatedState(value)
                fun centeredIndex(): Int {
                    val layout = listState.layoutInfo
                    val center = (layout.viewportStartOffset + layout.viewportEndOffset) / 2
                    return layout.visibleItemsInfo.minByOrNull { abs(it.offset + it.size / 2 - center) }?.index
                        ?: (maximum - currentValue)
                }
                LaunchedEffect(value, supported) {
                    if (!listState.isScrollInProgress) {
                        listState.requestScrollToItem(maximum - value.coerceIn(minimum, maximum))
                    }
                }
                LaunchedEffect(listState) {
                    var wasScrolling = false
                    var lastRequested: Int? = null
                    snapshotFlow { listState.isScrollInProgress to centeredIndex() }.collect { (scrolling, index) ->
                        if (scrolling && !wasScrolling) lastRequested = null
                        if ((scrolling || wasScrolling) && currentSupported) {
                            val value = maximum - index
                            if (value != lastRequested) {
                                val changed = value != currentValue
                                if (!changed || currentOnChange(value)) {
                                    if (changed) haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                                    lastRequested = value
                                } else if (!scrolling) {
                                    listState.requestScrollToItem(maximum - currentValue.coerceIn(minimum, maximum))
                                }
                            }
                        }
                        wasScrolling = scrolling
                    }
                }
                BoxWithConstraints(Modifier.fillMaxWidth().weight(1f)
                    .languageSemantics { language ->
                        contentDescription = language.text(description)
                        stateDescription = language.text(valueDescription(currentValue))
                        progressBarRangeInfo = ProgressBarRangeInfo(currentValue.toFloat(),
                            minimum.toFloat()..maximum.toFloat(), (maximum - minimum - 1).coerceAtLeast(0))
                        if (!supported) disabled()
                        setProgress { supported && changeValue(it.roundToInt().coerceIn(minimum, maximum)) }
                    }) {
                    val rowHeight = minOf(27.6.dp + 14.4.dp * landscapeFraction, maxHeight)
                    LaunchedEffect(rowHeight) {
                        if (!listState.isScrollInProgress) {
                            listState.requestScrollToItem(maximum - currentValue.coerceIn(minimum, maximum))
                        }
                    }
                    val padding = ((maxHeight - rowHeight) / 2).coerceAtLeast(0.dp)
                    Box(Modifier.align(Alignment.Center).fillMaxWidth().height(minOf(22.8.dp, rowHeight))
                        .rotate(rotation).testTag("$description selection").railSelection(supported))
                    LazyColumn(
                        state = listState,
                        modifier = Modifier.fillMaxSize().trackPanelFling(fling).graphicsLayer {
                            compositingStrategy = CompositingStrategy.Offscreen
                        }.drawWithCache {
                            val fade = Brush.verticalGradient(
                                0f to Color.Transparent, .08f to Color.Black,
                                .92f to Color.Black, 1f to Color.Transparent)
                            onDrawWithContent {
                                drawContent()
                                drawRect(fade, blendMode = BlendMode.DstIn)
                            }
                        },
                        contentPadding = PaddingValues(vertical = padding),
                        flingBehavior = fling,
                        userScrollEnabled = supported,
                        horizontalAlignment = Alignment.CenterHorizontally
                    ) {
                        items(maximum - minimum + 1, key = { it }) { index ->
                            val selected = centeredIndex() == index
                            val valueLabel = label(maximum - index)
                            Box(Modifier.fillMaxWidth().height(rowHeight)
                                .drawWithCache {
                                    onDrawBehind {
                                        if (index < maximum - minimum) drawLine(
                                            CameraColors.Muted.copy(alpha = .46f),
                                            Offset(size.width / 2 - 2.4.dp.toPx(), size.height),
                                            Offset(size.width / 2 + 2.4.dp.toPx(), size.height),
                                            .6.dp.toPx(), StrokeCap.Round)
                                    }
                                }
                                .combinedClickable(enabled = supported,
                                    onClick = { scope.launch { listState.animateScrollToItem(index) } },
                                    onDoubleClick = {
                                        if (0 in minimum..maximum && currentOnChange(0)) {
                                            haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                                            listState.requestScrollToItem(maximum)
                                        }
                                    }),
                                contentAlignment = Alignment.Center) {
                                Text(valueLabel, Modifier.rotate(rotation),
                                    color = if (selected && supported) CameraColors.Accent
                                        else CameraColors.Muted.copy(alpha = if (supported) 1f else .4f),
                                    fontSize = if (selected) 9.6.sp else 7.2.sp,
                                    lineHeight = if (selected) 12.sp else 10.sp,
                                    fontWeight = if (selected) FontWeight.Medium else FontWeight.Normal,
                                    maxLines = 1)
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
internal fun CaptureActions(viewfinderSpektraEnabled: Boolean, busy: Boolean, lastPhoto: Uri?, onGallery: () -> Unit, onViewfinderSpektra: () -> Unit, onShutter: () -> Unit, onFlip: () -> Unit, canFlip: Boolean, onSettings: () -> Unit, modifier: Modifier = Modifier, layout: CaptureActionsLayout = CaptureActionsLayout.ROW,
    shutterPulse: () -> Float = { 0f },
    retryCountdown: Float? = null,
    exposureTimeNs: Long = 0L,
    exposureStartedAtMs: Long? = null,
    showBusyProgress: Boolean = true,
    onGalleryHold: () -> Unit = onGallery,
    overlayFraction: Float = 0f,
    thumbnailFeedback: CaptureFeedback? = null,
    mode: CaptureMode = CaptureMode.PHOTO,
    recording: Boolean = false,
    panoramaAuto: (@Composable (Modifier) -> Unit)? = null,
    onShutterLongPress: (() -> Unit)? = null,
    recordingLock: com.unspektrawesome.video.RecordingLock = com.unspektrawesome.video.RecordingLock(),
    controlsLocked: Boolean = false,
    onControlsLock: (() -> Unit)? = null,
    selfieButton: Boolean = false,
    burst: com.unspektrawesome.burst.BurstStatus? = null,
    finishPulse: Boolean = false,
    rawPreviewToggle: Boolean = false,
    onGuideTarget: (String, androidx.compose.ui.geometry.Rect) -> Unit = { _, _ -> }) {
    val burstDisplay = burst?.let { rememberBurstShutterDisplay(it) }
    val videoMode = mode == CaptureMode.VIDEO
    val burstMode = mode == CaptureMode.BURST
    val panoramaMode = mode == CaptureMode.PANORAMA || mode == CaptureMode.GRID
    val gridMode = mode == CaptureMode.GRID
    val context = LocalContext.current
    val resolver = context.contentResolver
    val haptics = LocalHapticFeedback.current
    val actionFontScale = LocalDensity.current.fontScale.coerceIn(1f, 2f)
    val controlBackground = LocalCameraControlBackground.current
    val thumbnail by produceState<Bitmap?>(null, lastPhoto) {
        value = lastPhoto?.let { uri -> withContext(Dispatchers.IO) {
            runCatching {
                if (com.unspektrawesome.burst.BurstMedia.isBurst(context, uri))
                    return@runCatching com.unspektrawesome.burst.BurstMedia.thumbnail(context, uri)
                if (android.os.Build.VERSION.SDK_INT >= 29) resolver.loadThumbnail(uri, Size(128, 128), null)
                else ImageDecoder.decodeBitmap(ImageDecoder.createSource(resolver, uri)) { decoder, info, _ ->
                    val scale = 128f / maxOf(info.size.width, info.size.height)
                    decoder.setTargetSize((info.size.width * scale).roundToInt().coerceAtLeast(1), (info.size.height * scale).roundToInt().coerceAtLeast(1))
                }
            }.getOrNull()
        } }
    }
    BoxWithConstraints(modifier.fillMaxWidth()) {
        val shutterSize = when (layout) {
            CaptureActionsLayout.SHUTTER_SIDE -> 84.dp
            CaptureActionsLayout.SHUTTER_STACK -> 80.dp
            else -> (maxWidth / 5).coerceIn(58.dp, 84.dp)
        }
        val smallActionSize = minOf((48f + (actionFontScale - 1f) * 16f).dp, ((maxWidth - 16.dp) / 5 - 4.dp).coerceAtLeast(48.dp))
        val gallery: @Composable () -> Unit = {
            GalleryThumbnailButton(onGallery, onGalleryHold, Modifier.size(48.dp)
                .onGloballyPositioned { onGuideTarget("gallery", it.boundsInRoot()) }) {
                CaptureThumbnailFrame(thumbnail, thumbnailFeedback, Modifier.align(Alignment.Center))
                BurstThumbnailBadge(burstDisplay)
            }
        }
        val viewfinderToggle: @Composable () -> Unit = {
            // A raised pill with a small switch: VF-S shows the look live, VF-R swaps the camera's own preview for RAW.
            val toggleStyle = LocalTextStyle.current.copy(fontSize = 10.5.sp, lineHeight = 13.sp, fontWeight = FontWeight.Bold,
                letterSpacing = .5.sp)
            RotatingCameraPanel(LocalCameraRotation.current, unboundedHeight = true) {
                Row(Modifier.heightIn(min = 34.dp).paperRaised(CircleShape, overPicture = OverPicture.SOLID)
                    .clickable(role = Role.Switch, onClick = onViewfinderSpektra)
                    .languageSemantics { language -> contentDescription = language.text(if (rawPreviewToggle) "Viewfinder RAW preview" else "Viewfinder spektrafilm"); stateDescription = language.text(if (viewfinderSpektraEnabled) "On" else "Off") }
                    .padding(start = 11.dp, end = 8.dp, top = 6.dp, bottom = 6.dp),
                    verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(7.dp)) {
                    OutlinedCameraText(AppLanguage.text(if (rawPreviewToggle) "VF-R" else "VF-S"), CameraColors.Text, toggleStyle, translate = false)
                    PaperSwitchMark(viewfinderSpektraEnabled)
                }
            }
        }
        val shutter: @Composable () -> Unit = {
            val panoramaRecording by animateFloatAsState(if (panoramaMode && recording) 1f else 0f,
                tween(260, easing = FastOutSlowInEasing), label = "Panorama shutter shape")
            val stopShape = if (panoramaMode || panoramaRecording > 0f) panoramaRecording else if (recording) 1f else 0f
            // The BURST key stays lit while it saves, since its ring and text tell what is happening.
            val shutterColor by animateColorAsState(
                if (busy && burstDisplay == null) CameraColors.Surface else CameraColors.Accent,
                tween(180), label = "Shutter color")
            val shutterMode = mode
            // The ring around the shutter key: ink on the plain band, white over the picture.
            val shutterRing = controlInk(CameraColors.Text)
            val lockedRecording = onShutterLongPress.takeIf { videoMode && !recording && !busy }
            val holdSource = remember { MutableInteractionSource() }
            val holding by holdSource.collectIsPressedAsState()
            val holdProgress = remember { Animatable(0f) }
            LaunchedEffect(holding, lockedRecording != null) {
                holdProgress.snapTo(0f)
                if (holding && lockedRecording != null)
                    holdProgress.animateTo(1f, tween(SHUTTER_LOCK_HOLD_MS.toInt(), easing = LinearEasing))
            }
            Box(contentAlignment = Alignment.Center) {
            if (burstDisplay != null) Box(Modifier.size(shutterSize).burstShutterRing(burstDisplay))
            // A panorama at its widest asks to be finished with lime rings breathing around the key.
            if (finishPulse) {
                val breath by rememberInfiniteTransition().animateFloat(0f, 1f,
                    infiniteRepeatable(tween(600, easing = FastOutSlowInEasing), androidx.compose.animation.core.RepeatMode.Reverse))
                Box(Modifier.size(shutterSize).drawBehind {
                    val radius = size.minDimension / 2
                    val fade = 1f - .55f * breath
                    drawCircle(CameraColors.Accent.copy(alpha = fade), radius + 8.dp.toPx() + 2.dp.toPx() * breath, style = Stroke(2.dp.toPx()))
                    drawCircle(CameraColors.Accent.copy(alpha = .35f * fade), radius + 15.dp.toPx() + 3.dp.toPx() * breath,
                        style = Stroke(1.5.dp.toPx()))
                })
            }
            CameraShutterButton(enabled = !busy, onClick = {
                    haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                    onShutter()
                },
                onLongClick = lockedRecording?.let { start -> {
                    haptics.performHapticFeedback(HapticFeedbackType.LongPress)
                    start()
                } },
                onLongClickLabel = lockedRecording?.let { AppLanguage.text(recordingLock.holdDescription) },
                interactionSource = holdSource,
                modifier = Modifier.size(shutterSize).languageSemantics { language ->
                    contentDescription = language.text(if (gridMode) { if (recording) "Stop 3×3 capture" else "Start 3×3 capture" } else if (panoramaMode) { if (recording) "Stop panorama" else "Start panorama" } else if (recording) "Stop recording" else if (videoMode) "Start recording" else if (burstMode) "Capture BURST" else "Take photo")
                    stateDescription = language.text(shutterMode.label)
                }.clip(CircleShape)
                    .background(controlBackground.copy(alpha = controlBackground.alpha * overlayFraction))) {
                Box(Modifier.fillMaxSize().padding(8.dp).graphicsLayer {
                    val scale = 1f - .18f * shutterPulse()
                    scaleX = scale
                    scaleY = scale
                }.padding(10.dp * stopShape)
                    .clip(RoundedCornerShape(shutterSize / 2 * (1f - stopShape) + 6.dp * stopShape))
                    .background(shutterColor)
                    // The key is lit from above, as a rounded physical button.
                    .then(if (busy) Modifier else Modifier.drawBehind {
                        drawRect(Brush.radialGradient(0f to CameraColors.ShutterLight, .6f to Color.Transparent,
                            1f to CameraColors.ShutterDeep, center = Offset(size.width / 2, size.height * .3f),
                            radius = size.width * .75f))
                    }),
                    contentAlignment = Alignment.Center) {
                    // In photo mode the key is plain, as on a camera body; other modes name themselves on it.
                    AnimatedVisibility((!panoramaMode || !recording) && (shutterMode != CaptureMode.PHOTO || busy), enter = fadeIn(tween(180, delayMillis = 80)), exit = fadeOut(tween(100))) {
                        Crossfade(shutterMode, Modifier.fillMaxSize(), tween(180), label = "shutter_mode") { mode ->
                            if (mode == CaptureMode.BURST && burstDisplay != null) Box(Modifier.fillMaxSize()
                                .animatedCameraRotation(LocalCameraRotation.current)) { BurstShutterLabel(burstDisplay) }
                            else ShutterModeLabel(mode, if (busy) CameraColors.Text else CameraColors.OnAccent,
                                Modifier.fillMaxSize().padding(if (recording) 2.dp else 8.dp).animatedCameraRotation(LocalCameraRotation.current))
                        }
                    }
                }
                Canvas(Modifier.fillMaxSize()) {
                    val strokeWidth = 2.dp.toPx()
                    drawCircle(if (busy && burstDisplay == null) CameraColors.Accent.copy(alpha = .2f) else if (videoMode) CameraColors.Accent else shutterRing,
                        radius = (size.minDimension - strokeWidth) / 2, style = Stroke(strokeWidth))
                    drawCircle(CameraColors.Accent.copy(alpha = shutterPulse()),
                        radius = (size.minDimension - strokeWidth) / 2, style = Stroke(strokeWidth))
                    // The lock hold fills a lime ring once a press lasts longer than a tap.
                    val progress = holdProgress.value
                    if (progress > .2f) {
                        val holdStroke = 3.dp.toPx()
                        drawArc(CameraColors.Accent, -90f, 360f * progress, false,
                            topLeft = Offset(holdStroke / 2, holdStroke / 2),
                            size = androidx.compose.ui.geometry.Size(size.width - holdStroke, size.height - holdStroke),
                            style = Stroke(holdStroke, cap = StrokeCap.Round))
                    }
                }
                if (retryCountdown != null) ShutterRetryRing(retryCountdown, Modifier.fillMaxSize())
                else if (busy && exposureTimeNs >= 1_000_000_000L && exposureStartedAtMs != null) {
                    ShutterExposureRing(exposureStartedAtMs, exposureTimeNs, Modifier.fillMaxSize())
                } else if (busy && showBusyProgress && burstDisplay == null) {
                    val transition = rememberInfiniteTransition(label = "Capture progress")
                    val angle by transition.animateFloat(0f, 360f,
                        infiniteRepeatable(tween(1000, easing = LinearEasing)), label = "Capture ring rotation")
                    Canvas(Modifier.fillMaxSize()) {
                        val strokeWidth = 2.dp.toPx()
                        drawArc(CameraColors.Accent, angle - 90f, 100f, false,
                            topLeft = Offset(strokeWidth / 2, strokeWidth / 2),
                            size = androidx.compose.ui.geometry.Size(size.width - strokeWidth, size.height - strokeWidth),
                            style = Stroke(strokeWidth, cap = StrokeCap.Round))
                    }
                }
            }
            }
        }
        val flip: @Composable () -> Unit = {
            if (panoramaMode) Box(Modifier.size(smallActionSize), contentAlignment = Alignment.Center) {
                panoramaAuto?.invoke(Modifier.fillMaxSize())
            } else Box(Modifier.size(smallActionSize).paperRaised(CircleShape, overPicture = OverPicture.SOLID)
                .clickable(enabled = canFlip, role = Role.Button, onClick = onFlip)
                .languageSemantics { language -> contentDescription = language.text("Switch front and rear camera") }, contentAlignment = Alignment.Center) {
                CameraGlyphIcon(CameraGlyph.Flip, Modifier.animatedCameraRotation(LocalCameraRotation.current), color = if (canFlip) CameraColors.Text else CameraColors.Muted,
                    shadow = true)
            }
        }
        val settings: @Composable () -> Unit = { CameraRoundAction("Camera settings", CameraGlyph.Settings, onSettings,
            Modifier.onGloballyPositioned { onGuideTarget("settings", it.boundsInRoot()) }) }
        // Holds exposure, focus and white balance where they are until tapped again.
        val controlsLock: @Composable () -> Unit = {
            if (panoramaMode) Box(Modifier.size(smallActionSize), contentAlignment = Alignment.Center) {
                panoramaAuto?.invoke(Modifier.fillMaxSize())
            } else Column(Modifier.size(smallActionSize).paperRaised(CircleShape, overPicture = OverPicture.SOLID)
                .then(if (controlsLocked) Modifier.border(1.5.dp, CameraColors.Accent, CircleShape) else Modifier)
                .clickable(enabled = onControlsLock != null && !busy, role = Role.Switch) {
                    haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                    onControlsLock?.invoke()
                }
                .testTag("Controls lock")
                .languageSemantics { language ->
                    contentDescription = language.text("Lock exposure, focus and white balance")
                    stateDescription = language.text(if (controlsLocked) "On" else "Off")
                }
                .animatedCameraRotation(LocalCameraRotation.current)
                // The open shackle leaves the top of the icon light, so the pair sits a little high to look centered.
                .padding(bottom = 3.dp),
                horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center) {
                val ink = if (controlsLocked) CameraColors.Accent else CameraColors.Text
                ShadowedCameraIcon(if (controlsLocked) com.unspektrawesome.R.drawable.ic_sleek_lock else com.unspektrawesome.R.drawable.ic_sleek_lock_open,
                    Modifier.size(15.dp), ink)
                OutlinedCameraText("AE/AF", if (controlsLocked) CameraColors.Accent else CameraColors.Muted,
                    androidx.compose.ui.text.TextStyle(fontSize = 7.sp, lineHeight = 9.sp, letterSpacing = .3.sp,
                    fontWeight = FontWeight.Bold), translate = false)
            }
        }
        when (layout) {
            CaptureActionsLayout.SHUTTER_SIDE -> Column(Modifier.fillMaxSize().padding(vertical = 12.dp),
                horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.SpaceEvenly) {
                flip(); shutter(); gallery()
            }
            CaptureActionsLayout.SHUTTER_STACK -> Column(Modifier.fillMaxSize().padding(vertical = 12.dp),
                horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(14.dp, Alignment.Bottom)) {
                Row(horizontalArrangement = Arrangement.spacedBy(14.dp), verticalAlignment = Alignment.CenterVertically) {
                    gallery(); flip()
                }
                shutter()
            }
            CaptureActionsLayout.LENS_SIDE -> Row(Modifier.fillMaxWidth().padding(horizontal = 8.dp),
                horizontalArrangement = Arrangement.SpaceEvenly, verticalAlignment = Alignment.CenterVertically) {
                viewfinderToggle()
                // In panorama modes the shutter column already carries the auto button.
                if (onControlsLock != null && !panoramaMode) controlsLock()
                settings()
            }
            CaptureActionsLayout.ROW -> {
            Row(Modifier.fillMaxWidth().padding(horizontal = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.weight(1f), contentAlignment = Alignment.Center) { gallery() }
                Box(Modifier.weight(1f).offset(x = (48.dp - shutterSize) / 4), contentAlignment = Alignment.Center) { viewfinderToggle() }
                Box(Modifier.weight(1f).height(shutterSize), contentAlignment = Alignment.TopCenter) {
                    shutter()
                }
                Box(Modifier.weight(1f), contentAlignment = Alignment.Center) { if (onControlsLock != null) controlsLock() else flip() }
                Box(Modifier.weight(1f), contentAlignment = Alignment.Center) { if (onControlsLock != null && selfieButton && !panoramaMode) flip() else settings() }
            }
            }
        }
    }
}

/** How the shutter row is arranged: one row on phones, or split between both hands on large screens. */
internal enum class CaptureActionsLayout {
    ROW,
    // Switch camera, shutter and gallery in a column under the right thumb, on wide screens.
    SHUTTER_SIDE,
    // Gallery and switch camera above the shutter under the right thumb, on near-square screens.
    SHUTTER_STACK,
    // Viewfinder look, the lock and settings under the left thumb.
    LENS_SIDE,
}

/** The small switch drawn inside a pill: an orange track with the knob at the right when on, a recessed one when off. */
@Composable
internal fun PaperSwitchMark(checked: Boolean, modifier: Modifier = Modifier) {
    val position by animateFloatAsState(if (checked) 1f else 0f, tween(160), label = "Switch knob")
    val track by animateColorAsState(if (checked) CameraColors.Accent else CameraColors.Well, tween(160), label = "Switch track")
    val knob = if (checked) CameraColors.OnAccent else CameraColors.Faint
    Canvas(modifier.size(26.dp, 15.dp)) {
        val inset = 2.dp.toPx()
        val radius = size.height / 2 - inset
        drawRoundRect(track, cornerRadius = androidx.compose.ui.geometry.CornerRadius(size.height / 2))
        drawCircle(knob, radius, Offset(inset + radius + (size.width - inset * 2 - radius * 2) * position, size.height / 2))
    }
}

/**
 * The last photo's frame. Instead of a status badge the frame itself shows what happens to the newest photo: while it
 * develops the picture dims under a slow band of light and a lime glow breathes around it; once saved the new picture
 * fades in, the frame bounces and a lime ring ripples outward. A paused queue keeps a still glow, and a cancelled or
 * failed photo shakes the frame once.
 */
@Composable
private fun CaptureThumbnailFrame(thumbnail: Bitmap?, feedback: CaptureFeedback?, modifier: Modifier) {
    val shape = RoundedCornerShape(10.dp)
    var lastFeedback by remember { mutableStateOf(feedback) }
    SideEffect { if (feedback != null) lastFeedback = feedback }
    val kind = feedback?.kind
    val developing by animateFloatAsState(if (kind == CaptureFeedbackKind.Processing || kind == CaptureFeedbackKind.Paused) 1f else 0f,
        tween(320, easing = FastOutSlowInEasing))
    val moving = kind == CaptureFeedbackKind.Processing
    val ripple = remember { Animatable(1f) }
    val bounce = remember { Animatable(1f) }
    val shake = remember { Animatable(0f) }
    LaunchedEffect(kind) {
        when (kind) {
            CaptureFeedbackKind.Saved -> kotlinx.coroutines.coroutineScope {
                launch { ripple.snapTo(0f); ripple.animateTo(1f, tween(700, easing = FastOutSlowInEasing)) }
                launch { bounce.snapTo(.9f); bounce.animateTo(1f, androidx.compose.animation.core.spring(dampingRatio = .4f, stiffness = 500f)) }
            }
            CaptureFeedbackKind.Error, CaptureFeedbackKind.Canceled -> {
                shake.snapTo(0f)
                shake.animateTo(0f, androidx.compose.animation.core.keyframes {
                    durationMillis = 420
                    -4f at 60; 4f at 130; -3f at 200; 2f at 270; -1f at 340
                })
            }
            else -> Unit
        }
    }
    val failed = kind == CaptureFeedbackKind.Error || kind == CaptureFeedbackKind.Canceled
    val ringColor by animateColorAsState(if (failed) CameraColors.Muted else CameraColors.Border, tween(160))
    Box(modifier.size(44.dp)
        .graphicsLayer { scaleX = bounce.value; scaleY = bounce.value; translationX = shake.value.dp.toPx() }
        .drawBehind {
            val radius = 10.dp.toPx()
            // The ring that ripples out of the frame when a photo is saved.
            if (ripple.value < 1f) {
                val spread = 12.dp.toPx() * ripple.value
                drawRoundRect(CameraColors.Accent.copy(alpha = (1f - ripple.value) * .9f), Offset(-spread, -spread),
                    androidx.compose.ui.geometry.Size(size.width + spread * 2, size.height + spread * 2), androidx.compose.ui.geometry.CornerRadius(radius + spread),
                    style = Stroke((2.5f * (1f - ripple.value) + .5f).dp.toPx()))
            }
        }
        .then(if (developing > 0f) Modifier.developingGlow(developing, moving, shape) else Modifier)
        .shadow(4.dp, shape, clip = false)
        .clip(shape).background(CameraColors.Surface)
        .border(2.dp, ringColor, shape)
        .padding(2.dp).clip(RoundedCornerShape(8.dp))
        .then(lastFeedback?.let { shown -> Modifier.testTag("Capture thumbnail status")
            .languageSemantics { language -> contentDescription = language.text(shown.label); liveRegion = LiveRegionMode.Polite } }
            ?: Modifier),
        contentAlignment = Alignment.Center) {
        androidx.compose.animation.Crossfade(thumbnail, animationSpec = tween(450)) { image ->
            Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                image?.let { Image(it.asImageBitmap(), null, Modifier.fillMaxSize().animatedCameraRotation(LocalCameraRotation.current),
                    contentScale = ContentScale.Crop) } ?: CameraGlyphIcon(CameraGlyph.Gallery, Modifier.animatedCameraRotation(LocalCameraRotation.current))
            }
        }
        if (developing > 0f) DevelopingSheen(developing, moving)
    }
}

/** A lime glow around the frame, breathing while the photo develops and still while the queue is paused. */
@Composable
private fun Modifier.developingGlow(amount: Float, moving: Boolean, shape: androidx.compose.ui.graphics.Shape): Modifier {
    val breath = if (moving) rememberInfiniteTransition().animateFloat(.55f, 1f,
        infiniteRepeatable(tween(1100, easing = FastOutSlowInEasing), androidx.compose.animation.core.RepeatMode.Reverse)).value else .45f
    return drawBehind {
        val radius = 10.dp.toPx()
        // Three soft layers fake a blurred halo without an offscreen blur.
        for (layer in 1..3) {
            val spread = layer * 2.dp.toPx()
            drawRoundRect(CameraColors.Accent.copy(alpha = amount * breath * (.34f / layer)), Offset(-spread, -spread),
                androidx.compose.ui.geometry.Size(size.width + spread * 2, size.height + spread * 2), androidx.compose.ui.geometry.CornerRadius(radius + spread),
                style = Stroke(2.dp.toPx()))
        }
    }
}

/** The developing picture: dimmed, with a soft band of light passing diagonally over it. */
@Composable
private fun androidx.compose.foundation.layout.BoxScope.DevelopingSheen(amount: Float, moving: Boolean) {
    val pass = if (moving) rememberInfiniteTransition().animateFloat(-.6f, 1.6f,
        infiniteRepeatable(tween(1600, easing = LinearEasing))).value else null
    Canvas(Modifier.matchParentSize()) {
        drawRect(Color.Black.copy(alpha = .38f * amount))
        if (pass != null) {
            val band = size.width * .55f
            val start = Offset(size.width * pass - band, 0f)
            drawRect(Brush.linearGradient(
                0f to Color.Transparent, .5f to CameraColors.Text.copy(alpha = .32f * amount), 1f to Color.Transparent,
                start = start, end = Offset(start.x + band, size.height * .6f)))
        }
    }
}
