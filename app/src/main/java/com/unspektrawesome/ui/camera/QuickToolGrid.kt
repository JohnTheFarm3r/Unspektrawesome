package com.unspektrawesome.ui.camera

import androidx.annotation.DrawableRes
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.SizeTransform
import androidx.compose.animation.togetherWith
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.expandVertically
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.shrinkVertically
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.HorizontalDivider
import androidx.compose.runtime.Composable
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.R
import com.unspektrawesome.burst.BurstStatus
import com.unspektrawesome.camera.Size2d
import com.unspektrawesome.video.landscapeVideoCrop
import com.unspektrawesome.language.AppLanguage
import com.unspektrawesome.language.languageSemantics
import androidx.compose.ui.semantics.contentDescription
import kotlin.math.roundToInt
import com.unspektrawesome.panorama.PanoramaProjection
import com.unspektrawesome.panorama.PanoramaState
import com.unspektrawesome.settings.CameraPreferences
import com.unspektrawesome.settings.CompositionGrid
import com.unspektrawesome.video.LiveStabilizationSettings
import com.unspektrawesome.video.VideoDownscale
import com.unspektrawesome.video.VideoRecordingState

/** Settings whose choices open under the tile grid. Settings with two choices switch on tap instead. */
internal enum class QuickTool { FRAME, TIMER, BEFORE_SHUTTER, FRAME_RATE, BITRATE, STABILIZATION, MERGE }

/**
 * One tile of the tools menu: a setting's name, its current value and a small picture.
 * A tile with a [tool] opens that setting's choices under the grid; any other tile acts at once.
 */
internal class QuickToolTile(
    val key: String,
    val label: String,
    val value: String,
    val icon: @Composable (Color) -> Unit,
    val tool: QuickTool? = null,
    val highlighted: Boolean = false,
    val enabled: Boolean = true,
    /** Ends in a round arrow and stretches over the free cells of the last row, like All settings. */
    val arrow: Boolean = false,
    val onClick: () -> Unit = {},
)

/** The tools menu as a grid of equal tiles, with the open tile's choices underneath. */
@Composable
internal fun QuickToolGrid(tiles: List<QuickToolTile>, open: QuickTool?, onOpen: (QuickTool?) -> Unit, columns: Int,
    detail: @Composable ColumnScope.(QuickTool) -> Unit) {
    val haptics = LocalHapticFeedback.current
    val shown = open?.takeIf { tool -> tiles.any { it.tool == tool } }
    val fontScale = LocalDensity.current.fontScale.coerceIn(1f, 2f)
    BoxWithConstraints(Modifier.fillMaxWidth().padding(horizontal = 10.dp, vertical = 4.dp)) {
    // Fewer, wider tiles when the menu is narrow or the text is large, so names are never squeezed.
    val fit = ((maxWidth + 6.dp) / (72.dp * fontScale + 6.dp)).toInt()
    val perRow = when {
        fit >= columns -> columns
        fit >= 4 -> 4
        fit >= 3 -> 3
        else -> 2
    }
    Column(Modifier.fillMaxWidth().testTag("Quick tool grid"), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        tiles.chunked(perRow).forEach { row ->
            Row(Modifier.fillMaxWidth().height(IntrinsicSize.Min), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                val free = perRow - row.size
                row.forEachIndexed { index, tile ->
                    // A tile with an arrow takes the free cells after it; every other tile keeps the same size.
                    val span = if (tile.arrow && index == row.lastIndex) 1f + free else 1f
                    QuickToolTileView(tile, tile.tool != null && tile.tool == shown, Modifier.weight(span).fillMaxHeight()) {
                        haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                        if (tile.tool != null) onOpen(if (shown == tile.tool) null else tile.tool) else tile.onClick()
                    }
                }
                if (row.lastOrNull()?.arrow != true) repeat(free) { Spacer(Modifier.weight(1f)) }
            }
        }
    }
    }
    // Keeps the last choices on screen while they fold away.
    var last by remember { mutableStateOf(shown) }
    SideEffect { if (shown != null) last = shown }
    AnimatedVisibility(shown != null, enter = fadeIn(tween(180)) + expandVertically(tween(240)),
        exit = fadeOut(tween(120)) + shrinkVertically(tween(220))) {
        Column(Modifier.fillMaxWidth().padding(top = 4.dp, bottom = 4.dp).testTag("Quick tool choices area")) {
            HorizontalDivider(color = CameraColors.MenuBorder, modifier = Modifier.padding(horizontal = 12.dp))
            // Switching between tiles fades the choices and resizes the menu smoothly to the new set.
            AnimatedContent(shown ?: last, transitionSpec = {
                (fadeIn(tween(180, delayMillis = 60)) togetherWith fadeOut(tween(120)))
                    .using(SizeTransform(clip = true) { _, _ -> tween(240) })
            }) { tool ->
                Column(Modifier.fillMaxWidth().padding(top = 4.dp)) { tool?.let { detail(it) } }
            }
        }
    }
}

@Composable
private fun QuickToolTileView(tile: QuickToolTile, open: Boolean, modifier: Modifier, onClick: () -> Unit) {
    val shape = RoundedCornerShape(12.dp)
    // The open tile lifts with the orange ring; the others are plain paper tiles.
    val border by animateColorAsState(if (open) CameraColors.Accent else Color.Transparent, tween(160), label = "Quick tool border")
    val valueInk = when {
        !tile.enabled -> CameraColors.Muted.copy(alpha = .45f)
        tile.highlighted -> CameraColors.Accent
        else -> CameraColors.Text
    }
    val iconInk = if (tile.enabled) CameraColors.Text.copy(alpha = .8f) else CameraColors.Muted.copy(alpha = .45f)
    Row(modifier.heightIn(min = 68.dp)
        .shadow(if (open) 6.dp else 0.dp, shape, clip = false, ambientColor = CameraColors.Accent, spotColor = CameraColors.Accent)
        .clip(shape).background(if (open) CameraColors.MenuSelectedCard else CameraColors.MenuCard).border(1.5.dp, border, shape)
        .clickable(enabled = tile.enabled, role = Role.Button, onClick = onClick)
        .testTag("Tool ${tile.key}")
        .languageSemantics(mergeDescendants = true) { _ -> if (tile.value.isNotBlank()) stateDescription = tile.value }
        .padding(horizontal = 9.dp, vertical = 8.dp), verticalAlignment = Alignment.Bottom) {
        Column(Modifier.weight(1f).fillMaxHeight(), verticalArrangement = Arrangement.SpaceBetween) {
            Box(Modifier.fillMaxWidth()) {
                Box(Modifier.size(16.dp), contentAlignment = Alignment.Center) { tile.icon(iconInk) }
                // A value changed from its default gets a small orange dot.
                if (tile.highlighted && tile.enabled) Box(Modifier.align(Alignment.TopEnd).size(5.dp)
                    .background(CameraColors.Accent, CircleShape))
            }
            Spacer(Modifier.height(6.dp))
            Column(verticalArrangement = Arrangement.spacedBy(1.dp)) {
                // The name gets the whole tile width so long and translated names stay whole.
                if (tile.value.isNotBlank()) WordFitText(AppLanguage.text(tile.label).uppercase(), CameraColors.Faint, 8.sp, 10.sp,
                    maxLines = 3, Modifier.fillMaxWidth(), letterSpacing = .7.sp, fontWeight = FontWeight.Medium, translate = false)
                WordFitText(tile.value.ifBlank { AppLanguage.text(tile.label) }, if (tile.value.isBlank()) CameraColors.Text else valueInk,
                    13.sp, 16.sp, maxLines = 2, Modifier.fillMaxWidth(), fontWeight = FontWeight.SemiBold, translate = false)
            }
        }
        if (tile.arrow) Box(Modifier.padding(start = 6.dp).size(24.dp).background(CameraColors.Text, CircleShape),
            contentAlignment = Alignment.Center) {
            CameraIcon(R.drawable.ic_sleek_chevron_right, Modifier.size(14.dp), CameraColors.Background)
        }
    }
}

private fun iconOf(@DrawableRes drawable: Int): @Composable (Color) -> Unit = { ink -> CameraIcon(drawable, Modifier.size(14.dp), ink) }

/** The current frame drawn as its shape, the way the frame choices draw it. */
private fun frameIcon(aspect: Float): @Composable (Color) -> Unit = { ink ->
    Canvas(Modifier.size(14.dp)) {
        val stroke = 1.1.dp.toPx()
        val a = aspect.coerceIn(.2f, 5f)
        val w = minOf(size.width - stroke, (size.height - stroke) * a)
        val h = w / a
        drawRoundRect(ink, Offset((size.width - w) / 2, (size.height - h) / 2), Size(w, h), CornerRadius(1.5.dp.toPx()), style = Stroke(stroke))
    }
}

private fun seconds(value: Int) = AppLanguage.format("{value1} s", mapOf("value1" to value))

/**
 * The tools menu for the current mode: frame and view, what is saved, and Reset look and All settings,
 * as one grid of tiles. Phones show four tiles across; large screens show the whole set in one row.
 */
@Composable
internal fun CameraQuickTools(
    preferences: CameraPreferences,
    videoState: VideoRecordingState,
    burstState: BurstStatus,
    panoramaState: PanoramaState,
    wide: Boolean,
    open: QuickTool?,
    onOpen: (QuickTool?) -> Unit,
    onPreferencesChanged: (CameraPreferences) -> Unit,
    onCustomCrop: () -> Unit,
    onVideoDownscaleChanged: (VideoDownscale) -> Unit,
    onVideoBitrateChanged: (Int) -> Unit,
    onVideoFrameRateChanged: (Int?) -> Unit,
    onCaptureGyroChanged: (Boolean) -> Unit,
    onVideoOisChanged: (Boolean) -> Unit,
    onLiveStabilizationChanged: (Boolean) -> Unit,
    onStabilizationSettingsChanged: (LiveStabilizationSettings) -> Unit,
    onPanoramaExportLater: (Boolean) -> Unit,
    onPanoramaProjection: (PanoramaProjection) -> Unit,
    onResetLook: () -> Unit,
    onAllSettings: () -> Unit,
) {
    val grid = preferences.compositionGrid
    val gridTile = QuickToolTile("Grid", "Grid", AppLanguage.text(if (grid == CompositionGrid.OFF) "Off" else grid.label),
        iconOf(R.drawable.ic_sleek_grid_3x3), highlighted = grid != CompositionGrid.OFF) {
        onPreferencesChanged(preferences.copy(compositionGrid = CompositionGrid.entries[(grid.ordinal + 1) % CompositionGrid.entries.size]))
    }
    val peakingTile = QuickToolTile("Peaking", "Peaking", AppLanguage.text(if (preferences.focusPeakingEnabled) "On" else "Off"),
        iconOf(R.drawable.ic_sleek_focus), highlighted = preferences.focusPeakingEnabled) {
        onPreferencesChanged(preferences.copy(focusPeakingEnabled = !preferences.focusPeakingEnabled))
    }
    val resetTile = QuickToolTile("Reset look", "Reset look", "", iconOf(R.drawable.ic_sleek_rotate_ccw), onClick = onResetLook)
    val settingsTile = QuickToolTile("All settings", "All settings", "", iconOf(R.drawable.ic_sleek_settings), arrow = true, onClick = onAllSettings)
    val timerTile = QuickToolTile("Timer", "Timer", preferences.shutterTimerSeconds.let { if (it == 0) AppLanguage.text("Off") else seconds(it) },
        iconOf(R.drawable.ic_sleek_timer), QuickTool.TIMER, highlighted = preferences.shutterTimerSeconds > 0)
    val tiles = when {
        panoramaState.enabled -> listOfNotNull(
            QuickToolTile("Projection", "Projection", AppLanguage.text(if (panoramaState.projection == PanoramaProjection.PLANE) "Plane" else "Cylindrical"),
                iconOf(R.drawable.ic_sleek_move_horizontal), enabled = !panoramaState.busy) {
                onPanoramaProjection(if (panoramaState.projection == PanoramaProjection.PLANE) PanoramaProjection.CYLINDRICAL
                    else PanoramaProjection.PLANE)
            }.takeIf { panoramaState.grid == null },
            QuickToolTile("Export", "Export", AppLanguage.text(if (panoramaState.exportLater) "Later in Gallery" else "Now"),
                iconOf(R.drawable.ic_sleek_download), enabled = !panoramaState.busy) { onPanoramaExportLater(!panoramaState.exportLater) },
            gridTile, peakingTile, resetTile, settingsTile)
        videoState.enabled -> {
            val size = videoState.displayOutputSize
            val frame = preferences.videoPixelCrop?.let { "${it.width}×${it.height}" }
                ?: AppLanguage.text(preferences.videoCrop.landscapeVideoCrop().label())
            val oisOn = videoState.oisLocked || (videoState.oisEnabled && videoState.oisSupported)
            val gyro = videoState.liveStabilization
            listOf(
                QuickToolTile("Frame", "Frame", frame, frameIcon(size?.let { it.width.toFloat() / it.height } ?: (16f / 9f)), QuickTool.FRAME),
                QuickToolTile("Frame rate", "Frame rate", videoState.frameRateOverride?.toString() ?: AppLanguage.text("Auto"),
                    iconOf(R.drawable.ic_sleek_video), QuickTool.FRAME_RATE),
                QuickToolTile("Bitrate", "Bitrate", AppLanguage.format("{value1} Mbps",
                    mapOf("value1" to java.math.BigDecimal.valueOf(videoState.bitrate.toLong(), 6).stripTrailingZeros().toPlainString())),
                    iconOf(R.drawable.ic_sleek_bar_chart_3), QuickTool.BITRATE),
                QuickToolTile("Stabilization", "Stabilization", when {
                    gyro -> AppLanguage.text("Gyro")
                    oisOn -> "OIS"
                    else -> AppLanguage.text("Off")
                }, iconOf(R.drawable.ic_sleek_scan), QuickTool.STABILIZATION, highlighted = gyro || oisOn),
                gridTile, peakingTile, resetTile, settingsTile)
        }
        else -> {
            val saved = preferences.savedPhotoCrops.firstOrNull { it.id == preferences.selectedPhotoCropId && it.crop == preferences.photoCrop }
            val frame = saved?.let { it.name.ifBlank { it.crop.label() } } ?: AppLanguage.text(preferences.photoCrop.label())
            // Upright, as the phone is held, like the frame choices.
            val aspect = 1f / preferences.photoCrop.sourceAspect(Size2d(4000, 3000)).toFloat().coerceAtLeast(.1f)
            val frameTile = QuickToolTile("Frame", "Frame", frame, frameIcon(aspect), QuickTool.FRAME)
            if (burstState.enabled) listOf(frameTile,
                QuickToolTile("Before shutter", "Before shutter", seconds(preferences.burstPreShutterSeconds),
                    iconOf(R.drawable.ic_sleek_undo_2), QuickTool.BEFORE_SHUTTER),
                timerTile, gridTile, peakingTile, resetTile, settingsTile)
            else listOf(frameTile,
                QuickToolTile("Format", "Format", if (preferences.saveOriginalDng) "JPEG+DNG" else "JPEG",
                    iconOf(R.drawable.ic_sleek_image), highlighted = preferences.saveOriginalDng) {
                    onPreferencesChanged(preferences.copy(saveOriginalDng = !preferences.saveOriginalDng))
                },
                timerTile, gridTile, peakingTile,
                QuickToolTile("Merge", "Merge", if (preferences.globalMergeEnabled) AppLanguage.format("{frames} frames",
                    mapOf("frames" to preferences.globalMergeFrames)) else AppLanguage.text("Per lens"),
                    iconOf(R.drawable.ic_sleek_layers), QuickTool.MERGE, highlighted = preferences.globalMergeEnabled),
                resetTile, settingsTile)
        }
    }
    QuickToolGrid(tiles, open, onOpen, if (wide) 8 else 4) { tool ->
        when (tool) {
            QuickTool.FRAME -> if (videoState.enabled) VideoFramingControls(preferences, videoState, onPreferencesChanged,
                onVideoDownscaleChanged, onClose = {}, embedded = true)
                else PhoneToolsPhotoFrame(preferences, null, onPreferencesChanged, onCustomCrop)
            QuickTool.TIMER -> {
                PhoneToolsSection("Timer")
                CameraTimerMenuRow(preferences.shutterTimerSeconds) { onPreferencesChanged(preferences.copy(shutterTimerSeconds = it)) }
            }
            QuickTool.BEFORE_SHUTTER -> {
                PhoneToolsSection("Before shutter")
                CameraBurstHistoryMenuRow(preferences.burstPreShutterSeconds) { onPreferencesChanged(preferences.copy(burstPreShutterSeconds = it)) }
            }
            QuickTool.FRAME_RATE -> {
                PhoneToolsSection("Frame rate")
                VideoFrameRateTools(videoState, onVideoFrameRateChanged)
            }
            QuickTool.BITRATE -> VideoBitrateTools(videoState, onVideoBitrateChanged)
            QuickTool.MERGE -> {
                PhoneToolsSection("Multi-frame merge")
                GlobalMergeTools(preferences, onPreferencesChanged)
            }
            QuickTool.STABILIZATION -> {
                PhoneToolsSection("Stabilization")
                VideoStabilizationTools(videoState, onCaptureGyroChanged, onVideoOisChanged, onLiveStabilizationChanged,
                    onStabilizationSettingsChanged)
            }
        }
    }
    if (videoState.enabled && videoState.available.isEmpty()) com.unspektrawesome.language.LanguageText("Video is unavailable for this lens",
        Modifier.padding(horizontal = 14.dp, vertical = 4.dp), color = CameraColors.Muted, fontSize = 12.sp, lineHeight = 16.sp)
}

/**
 * The global multi-frame merge frame count in the tools menu: the switch, a slider and a typed value.
 * Switched off, every photo lens profile uses its own merge settings again.
 */
@Composable
private fun GlobalMergeTools(preferences: CameraPreferences, onChange: (CameraPreferences) -> Unit) {
    val range = com.unspektrawesome.settings.LensCaptureSettings.MERGE_FRAMES_MIN..com.unspektrawesome.settings.LensCaptureSettings.MERGE_FRAMES_MAX
    val on = preferences.globalMergeEnabled
    val frames = preferences.globalMergeFrames
    PhoneToolRow {
        PhoneToolTile("Global frame count", AppLanguage.text(if (on) "ON" else "OFF"), on) {
            onChange(preferences.copy(globalMergeEnabled = !on))
        }
    }
    // The number beside the slider shows the count and takes a typed value.
    var text by remember { mutableStateOf(frames.toString()) }
    androidx.compose.runtime.LaunchedEffect(frames) { if (text.toIntOrNull() != frames) text = frames.toString() }
    Row(Modifier.fillMaxWidth().padding(CameraStyle.QuickMenuRowPadding), horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalAlignment = Alignment.CenterVertically) {
        WordFitText(AppLanguage.text("Frames"), CameraColors.Muted, 12.sp, 16.sp, maxLines = 2, Modifier.width(64.dp), translate = false)
        Box(Modifier.weight(1f)) {
            CameraCompactSlider(frames.toFloat(), { onChange(preferences.copy(globalMergeFrames = it.roundToInt().coerceIn(range))) }, on,
                valueRange = range.first.toFloat()..range.last.toFloat(), valueStep = 1f, minimumHeight = 36.dp, thumbSize = 16.dp,
                requireThumb = false, modifier = Modifier.fillMaxWidth().testTag("Global merge frames")
                    .languageSemantics { language -> contentDescription = language.text("Frames to merge") })
        }
        androidx.compose.foundation.text.BasicTextField(text, { value ->
            text = value.filter(Char::isDigit).take(2)
            text.toIntOrNull()?.takeIf { it in range }?.let { onChange(preferences.copy(globalMergeFrames = it)) }
        }, enabled = on, singleLine = true,
            textStyle = androidx.compose.ui.text.TextStyle(color = if (on) CameraColors.Text else CameraColors.Muted, fontSize = 13.sp,
                fontFamily = CameraTypography.Readout, textAlign = androidx.compose.ui.text.style.TextAlign.Center),
            cursorBrush = androidx.compose.ui.graphics.SolidColor(CameraColors.Accent),
            keyboardOptions = androidx.compose.foundation.text.KeyboardOptions(keyboardType = androidx.compose.ui.text.input.KeyboardType.Number,
                imeAction = androidx.compose.ui.text.input.ImeAction.Done),
            modifier = Modifier.width(48.dp).heightIn(min = 32.dp).clip(RoundedCornerShape(16.dp)).background(CameraColors.Background)
                .border(1.dp, CameraColors.MenuBorder, RoundedCornerShape(16.dp)).padding(horizontal = 6.dp, vertical = 7.dp)
                .testTag("Global merge frame count")
                .languageSemantics { language -> contentDescription = language.text("Frame count") })
    }
}
