package com.unspektrawesome.ui.camera

import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.SizeTransform
import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.Canvas
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.waitForUpOrCancellation
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.BlurredEdgeTreatment
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.boundsInRoot
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.LocalViewConfiguration
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.camera.FlashMode
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.language.languageSemantics
import kotlinx.coroutines.withTimeoutOrNull

/**
 * One line of text that shrinks until it fits, so longer translations are not cut off. A thin dark outline and a
 * soft shadow keep it readable over a bright picture.
 */
@Composable
private fun FitText(text: String, color: Color, size: Float, lineHeight: Float, letterSpacing: Float = 0f,
    sizeFor: String = text) {
    // The size is chosen for sizeFor, so values that take turns in one cell keep the same size.
    var scale by remember(sizeFor) { mutableStateOf(1f) }
    val outlined = outlinedControls()
    val ink = controlInk(color)
    Box(Modifier.fillMaxWidth()) {
        if (sizeFor != text) Text(sizeFor, color = Color.Transparent, fontSize = (size * scale).sp, lineHeight = lineHeight.sp,
            letterSpacing = letterSpacing.sp, fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Medium, maxLines = 1,
            softWrap = false, textAlign = TextAlign.Center, modifier = Modifier.fillMaxWidth().clearAndSetSemantics { },
            onTextLayout = { if (it.hasVisualOverflow && scale > .55f) scale *= .9f })
        if (outlined) Text(text, color = TopBarOutline, fontSize = (size * scale).sp, lineHeight = lineHeight.sp, letterSpacing = letterSpacing.sp,
            fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Medium, maxLines = 1, softWrap = false,
            textAlign = TextAlign.Center, modifier = Modifier.fillMaxWidth().clearAndSetSemantics { },
            style = TextStyle(drawStyle = Stroke(width = 2.5f, join = StrokeJoin.Round)))
        Text(text, color = ink, fontSize = (size * scale).sp, lineHeight = lineHeight.sp, letterSpacing = letterSpacing.sp,
            fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Medium, maxLines = 1, softWrap = false,
            textAlign = TextAlign.Center, modifier = Modifier.fillMaxWidth(), style = if (outlined) TextStyle(shadow = TopBarShadow) else TextStyle.Default,
            onTextLayout = { if (sizeFor == text && it.hasVisualOverflow && scale > .55f) scale *= .9f })
    }
}

private val TopBarOutline = Color.Black.copy(alpha = .55f)
internal val TopBarShadow = Shadow(Color.Black.copy(alpha = .7f), Offset(0f, 1.5f), blurRadius = 5f)

/**
 * True where camera controls sit over the live picture instead of on the plain band, for example when a wide crop
 * runs behind the top bar or behind the controls. Their text and icons then turn full white with a thin dark
 * outline and a soft shadow, so they stay readable over a bright scene.
 */
internal val LocalControlsOverPicture = androidx.compose.runtime.compositionLocalOf { false }

/** Control text and icons always get the dark outline and shadow, on the band as well as over the picture. */
@Composable
@androidx.compose.runtime.ReadOnlyComposable
internal fun outlinedControls(): Boolean = true

/** The colour a control's text or icon is drawn in. Over the picture neutral colours turn full white. */
@Composable
@androidx.compose.runtime.ReadOnlyComposable
internal fun controlInk(color: Color): Color =
    if (LocalControlsOverPicture.current) com.unspektrawesome.language.readableOverPicture(color) else color

/** The top bar's menu arrow, with the same soft shadow as the text beside it. */
@Composable
internal fun TopBarArrow(@androidx.annotation.DrawableRes drawable: Int, color: Color) =
    ShadowedCameraIcon(drawable, Modifier.size(22.dp), color)

/** An icon with a soft dark shadow under it, so it stays visible over a bright picture. */
@Composable
internal fun ShadowedCameraIcon(@androidx.annotation.DrawableRes drawable: Int, modifier: Modifier, color: Color) {
    Box(contentAlignment = Alignment.Center) {
        if (outlinedControls()) CameraIcon(drawable, modifier.offset(y = 1.dp).blur(2.dp, BlurredEdgeTreatment.Unbounded), TopBarOutline)
        CameraIcon(drawable, modifier, controlInk(color))
    }
}

/** Camera text with the top bar's thin dark outline and soft shadow, for labels drawn over the picture. */
@Composable
internal fun OutlinedCameraText(text: String, color: Color, style: TextStyle, modifier: Modifier = Modifier,
    textAlign: TextAlign? = null, translate: Boolean = true, fillWidth: Boolean = false) {
    val width = if (fillWidth) Modifier.fillMaxWidth() else Modifier
    val outlined = outlinedControls()
    Box(modifier, contentAlignment = Alignment.Center) {
        if (outlined) Text(text, width.clearAndSetSemantics { }, color = TopBarOutline, textAlign = textAlign, maxLines = 1,
            softWrap = false, translate = translate, style = style.copy(drawStyle = Stroke(width = 2.5f, join = StrokeJoin.Round)))
        Text(text, width, color = controlInk(color), textAlign = textAlign, maxLines = 1, softWrap = false, translate = translate,
            style = if (outlined) style.copy(shadow = TopBarShadow) else style)
    }
}

/** One cell of the phone's top bar: a short name above its current value. */
@Composable
internal fun RowScope.TopTextCell(label: String, icon: Int?, badge: String?, active: Boolean, description: String, state: String,
    enabled: Boolean = true, badgeOnLeft: Boolean = false, onLongClick: (() -> Unit)? = null, onClick: () -> Unit) {
    val haptics = LocalHapticFeedback.current
    // The latest actions are read when a touch ends, so a redraw during a tap does not restart the touch and lose it.
    val currentClick by rememberUpdatedState(onClick)
    val currentLongClick by rememberUpdatedState(onLongClick)
    Column(Modifier.weight(1f).fillMaxHeight()
        .then(if (enabled) Modifier.pointerInput(onLongClick != null) {
            detectTapGestures(
                onTap = { haptics.performHapticFeedback(HapticFeedbackType.SegmentTick); currentClick() },
                onLongPress = if (currentLongClick != null) ({ _ -> currentLongClick?.invoke() }) else null)
        } else Modifier)
        .testTag("Top $label")
        .languageSemantics { language ->
            contentDescription = language.text(description)
            stateDescription = language.text(state)
            role = Role.Button
            if (enabled) onClick { onClick(); true }
        }
        // Keeps long translated values from running into the next cell.
        .padding(horizontal = 3.dp),
        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center) {
        TopIconContent(label, icon, badge, active, enabled, badgeOnLeft)
    }
}

/**
 * The look of one top bar button: an icon, or a short word such as AE, with a small value badge at its top right.
 * Switched on it is drawn in full ink, switched off in the faint tone.
 */
@Composable
internal fun TopIconContent(label: String, icon: Int?, badge: String?, active: Boolean, enabled: Boolean, badgeOnLeft: Boolean = false) {
    // Switched on is white over the picture as well as on the band; switched off stays grey in both, so the two
    // states look the same wherever the bar sits.
    val onInk = controlInk(CameraColors.Text)
    val ink by animateColorAsState((if (active) onInk else CameraColors.Faint).copy(alpha = if (enabled) 1f else .4f),
        tween(220))
    // A switched-off icon is struck through; the line draws itself across when the function turns off.
    val strike by animateFloatAsState(if (icon != null && !active && enabled) 1f else 0f,
        tween(260, easing = FastOutSlowInEasing))
    val badgeColor = CameraColors.Muted.copy(alpha = if (enabled) 1f else .4f)
    CompositionLocalProvider(LocalControlsOverPicture provides false) {
    Box(Modifier.size(40.dp, 34.dp).animatedCameraRotation(LocalCameraRotation.current), contentAlignment = Alignment.Center) {
        if (icon != null) {
            ShadowedCameraIcon(icon, Modifier.size(19.dp), ink)
            if (strike > 0f) Canvas(Modifier.size(21.dp)) {
                val start = Offset(size.width * .08f, size.height * .08f)
                val end = start + (Offset(size.width * .92f, size.height * .92f) - start) * strike
                drawLine(TopBarOutline, start, end, 4.2.dp.toPx(), StrokeCap.Round)
                drawLine(ink, start, end, 1.8.dp.toPx(), StrokeCap.Round)
            }
        } else OutlinedCameraText(label, ink, TextStyle(fontSize = 14.sp, lineHeight = 16.sp, fontWeight = FontWeight.Bold,
            letterSpacing = .1.sp), translate = false)
        // Beside an icon the badge sits at one of the icon's top corners; beside a word it sits at the cell's corner.
        // A new value slides in over the old one.
        AnimatedContent(badge, if (icon != null && badgeOnLeft) Modifier.align(Alignment.TopEnd).offset(x = (-30).dp, y = 4.dp)
            else if (icon != null) Modifier.align(Alignment.TopStart).offset(x = 30.dp, y = 4.dp)
            else Modifier.align(Alignment.TopEnd).offset(x = 2.dp, y = 1.dp),
            transitionSpec = {
                (slideInVertically(tween(220)) { -it } + fadeIn(tween(220))) togetherWith
                    (slideOutVertically(tween(180)) { it } + fadeOut(tween(160))) using SizeTransform(clip = false)
            },
            contentAlignment = if (icon != null && badgeOnLeft) Alignment.TopEnd else Alignment.TopStart) { value ->
            if (value != null) OutlinedCameraText(value, badgeColor,
                TextStyle(fontSize = 7.5.sp, lineHeight = 8.sp, fontWeight = FontWeight.Bold, letterSpacing = .3.sp), translate = false)
        }
    }
    }
}

/** The top bar's tools menu key: a cream pill with an arrow, orange while the menu is open. */
@Composable
internal fun TopMenuPill(open: Boolean) {
    Box(Modifier.size(32.dp, 25.dp).clip(RoundedCornerShape(50))
        .background(if (open) CameraColors.Accent else controlInk(CameraColors.Text)), contentAlignment = Alignment.Center) {
        CameraIcon(if (open) com.unspektrawesome.R.drawable.ic_sleek_chevron_up else com.unspektrawesome.R.drawable.ic_sleek_chevron_down,
            Modifier.size(16.dp), if (open) CameraColors.OnAccent else
                if (LocalControlsOverPicture.current) CameraColors.PictureShade else CameraColors.Background)
    }
}

/**
 * The tools menu key under the front camera hole: a small arrow that flips over with a little bounce as the menu
 * opens or closes, turning lime while it is open.
 */
@Composable
internal fun TopMenuArrow(open: Boolean) {
    val turn by animateFloatAsState(if (open) 180f else 0f,
        androidx.compose.animation.core.spring(dampingRatio = .55f, stiffness = 420f))
    val ink by animateColorAsState(if (open) CameraColors.Accent else controlInk(CameraColors.Text), tween(200))
    Box(Modifier.rotate(turn)) {
        ShadowedCameraIcon(com.unspektrawesome.R.drawable.ic_sleek_chevron_down, Modifier.size(18.dp), ink)
    }
}

internal val FlashMode.shortValue: String get() = when (this) {
    FlashMode.OFF -> "OFF"
    FlashMode.AUTO -> "AUTO"
    FlashMode.TORCH -> "ON"
    FlashMode.SINGLE -> "SHOT"
}

/**
 * The flash cell. A tap moves to the next mode. Holding it opens a rail of every mode below the bar; sliding along
 * the rail picks one and lifting the finger sets it.
 */
@Composable
internal fun RowScope.TopFlashCell(mode: FlashMode, enabled: Boolean, onMode: (FlashMode) -> Unit,
    onRail: (FlashMode?) -> Unit, railBounds: () -> Rect?) {
    val haptics = LocalHapticFeedback.current
    val timeout = LocalViewConfiguration.current.longPressTimeoutMillis
    val currentMode by rememberUpdatedState(mode)
    var cellBounds by remember { mutableStateOf(Rect.Zero) }
    Column(Modifier.weight(1f).fillMaxHeight()
        .onGloballyPositioned { cellBounds = it.boundsInRoot() }
        .then(if (enabled) Modifier.pointerInput(Unit) {
            awaitEachGesture {
                val down = awaitFirstDown()
                val held = withTimeoutOrNull(timeout) { waitForUpOrCancellation() }
                if (held != null) {
                    haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                    onMode(currentMode.next())
                    return@awaitEachGesture
                }
                // Held: show the rail and follow the finger until it lifts.
                haptics.performHapticFeedback(HapticFeedbackType.LongPress)
                var choice = currentMode
                onRail(choice)
                var x = cellBounds.left + down.position.x
                while (true) {
                    val event = awaitPointerEvent(PointerEventPass.Main)
                    val change = event.changes.firstOrNull { it.id == down.id } ?: break
                    x = cellBounds.left + change.position.x
                    val rail = railBounds()
                    if (rail != null && rail.width > 0f) {
                        val entries = FlashMode.entries
                        val index = (((x - rail.left) / rail.width) * entries.size).toInt().coerceIn(0, entries.lastIndex)
                        if (entries[index] != choice) {
                            choice = entries[index]
                            haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                            onRail(choice)
                        }
                    }
                    change.consume()
                    if (!change.pressed) break
                }
                onRail(null)
                if (choice != currentMode) onMode(choice)
            }
        } else Modifier)
        .testTag("Top FLASH")
        .languageSemantics { language ->
            contentDescription = language.text("Flash")
            stateDescription = language.text(if (enabled) mode.label else "Unavailable on this camera")
            role = Role.Button
            if (enabled) onClick { onMode(currentMode.next()); true }
        }
        .padding(horizontal = 3.dp),
        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center) {
        val active = enabled && mode != FlashMode.OFF
        TopIconContent("FLASH", com.unspektrawesome.R.drawable.ic_sleek_zap,
            if (active) mode.badge else null, active, enabled)
    }
}

/** The rail of flash modes shown while the flash cell is held. */
@Composable
internal fun FlashModeRail(highlighted: FlashMode, current: FlashMode, modifier: Modifier = Modifier) {
    val shape = RoundedCornerShape(22.dp)
    Column(modifier, horizontalAlignment = Alignment.CenterHorizontally) {
        Row(Modifier.fillMaxWidth().height(64.dp).clip(shape).background(CameraColors.Glass)
            .border(1.dp, CameraColors.MenuBorder, shape).padding(5.dp)
            .languageSemantics { language -> contentDescription = language.text("Flash") },
            horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            FlashMode.entries.forEach { mode ->
                val selected = mode == highlighted
                val glow by animateFloatAsState(if (selected) 1f else 0f, tween(120), label = "Flash choice")
                val tile = RoundedCornerShape(18.dp)
                Column(Modifier.weight(1f).fillMaxHeight().clip(tile)
                    .background(CameraColors.Accent.copy(alpha = .14f * glow))
                    .border(1.dp, CameraColors.Accent.copy(alpha = .7f * glow), tile),
                    horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.Center) {
                    val ink = if (selected) CameraColors.Accent else CameraColors.Text.copy(alpha = .8f)
                    CameraIcon(when (mode) {
                        FlashMode.OFF -> com.unspektrawesome.R.drawable.ic_sleek_zap_off
                        else -> com.unspektrawesome.R.drawable.ic_sleek_zap
                    }, Modifier.size(16.dp), ink)
                    Text(mode.shortValue, color = ink, fontSize = 10.sp, lineHeight = 13.sp,
                        fontFamily = CameraTypography.Readout, fontWeight = FontWeight.Medium, maxLines = 1, softWrap = false)
                    Box(Modifier.padding(top = 2.dp).size(3.dp).clip(RoundedCornerShape(50))
                        .background(if (mode == current) CameraColors.Muted else Color.Transparent))
                }
            }
        }
        Text(highlighted.label, Modifier.padding(top = 6.dp).background(CameraColors.Glass, RoundedCornerShape(8.dp))
            .padding(horizontal = 8.dp, vertical = 3.dp),
            color = CameraColors.Text, fontSize = 11.sp, lineHeight = 14.sp)
        Text("Release to set", Modifier.padding(top = 2.dp), color = CameraColors.Muted, fontSize = 10.sp, lineHeight = 13.sp)
    }
}
