package com.unspektrawesome.ui.camera

import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.tween
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.key
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.CustomAccessibilityAction
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.customActions
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.language.languageSemantics
import kotlinx.coroutines.launch

/** One value in the row above the shutter, such as EV or ISO. */
internal data class ManualValue(
    val parameter: CameraParameter,
    val label: String,
    val value: String,
    /** Read aloud in place of [value], for example "plus 0.3". */
    val spokenValue: String = value,
    val valueColor: Color = CameraColors.Text,
    val labelColor: Color? = null,
    val outline: Color? = null,
    val enabled: Boolean = true,
    /** Returns the value to zero or to automatic. Null when there is nothing to return to. */
    val reset: (() -> Unit)? = null,
    val resetDescription: String = "Reset",
    val onLongClick: (() -> Unit)? = null,
    val longClickLabel: String? = null,
    /** AUTO, MANUAL or PRIORITY under the value, for values that can be automatic. */
    val mode: String? = null,
    val modeColor: Color = CameraColors.Muted,
)

/** The mode word and its color for a value that is automatic, set by hand or held by a priority lock. */
internal fun manualValueMode(auto: Boolean, priority: Boolean = false): Pair<String, Color> = when {
    priority -> "PRIORITY" to CameraColors.ExposurePriority
    !auto -> "MANUAL" to CameraColors.Accent
    else -> "AUTO" to CameraColors.Muted
}

/** Orange when moved away from zero, as every value changed from its default; plain ink at zero. */
internal fun signedValueColor(value: Float): Color = if (value != 0f) CameraColors.Accent else CameraColors.Text

@Composable
internal fun manualValueRowHeight(): Dp = 54.dp * LocalDensity.current.fontScale.coerceIn(1f, 1.6f)

/** Rows the values need: one on most phones, two when the text is large or the screen is narrow. */
internal fun manualValueRows(width: Dp, fontScale: Float, count: Int): Int =
    if (fontScale > 1.15f || width < 44.dp * count) 2 else 1

/**
 * The phone's row of manual values. A tap opens a value's slider; a quick second tap returns the value to zero or
 * automatic and flashes the value lime.
 */
@Composable
internal fun ManualValueRow(
    values: List<ManualValue>,
    active: CameraParameter?,
    onSelect: (CameraParameter) -> Unit,
    onClose: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    val haptics = LocalHapticFeedback.current
    val scope = rememberCoroutineScope()
    val density = LocalDensity.current
    val fontScale = density.fontScale
    val cellHeight = manualValueRowHeight()
    val panel = RoundedCornerShape(14.dp)
    val measurer = rememberTextMeasurer()
    BoxWithConstraints(modifier.fillMaxWidth()) {
        val rows = manualValueRows(maxWidth, fontScale, values.size)
        val perRow = (values.size + rows - 1) / rows
        // Every value uses one size, chosen so the longest possible value, such as a 1/67381 shutter, fits its cell. It depends only on the cell width, so it never changes while shooting.
        val valueStyle = remember(maxWidth, perRow, density) {
            val cell = maxWidth / perRow.coerceAtLeast(1) - 4.dp
            val room = with(density) { cell.toPx() }.coerceAtLeast(1f)
            val longest = measurer.measure(ManualValueLongest, ManualValueStyle, maxLines = 1, softWrap = false).size.width
            if (longest <= room) ManualValueStyle
            else ManualValueStyle.copy(fontSize = ManualValueStyle.fontSize * (room / longest),
                lineHeight = ManualValueStyle.lineHeight * (room / longest))
        }
        // One raised panel holds every value, with hairlines between them.
        Column(Modifier.fillMaxWidth().paperRaised(panel, overPicture = OverPicture.CLEAR)) {
            values.chunked(perRow).forEachIndexed { rowIndex, group ->
                if (rowIndex > 0) Box(Modifier.fillMaxWidth().padding(horizontal = 14.dp).height(1.dp).background(ManualValueHairline))
                Row(Modifier.fillMaxWidth()) {
                    group.forEachIndexed { index, item ->
                        val flash = key(item.parameter) { remember { Animatable(0f) } }
                        val selected = active == item.parameter
                        val glow = flash.value
                        val usable = enabled && item.enabled
                        fun resetValue() {
                            val reset = item.reset ?: return
                            reset()
                            haptics.performHapticFeedback(HapticFeedbackType.Confirm)
                            if (active == item.parameter) onClose()
                            scope.launch {
                                flash.snapTo(1f)
                                flash.animateTo(0f, tween(700, easing = FastOutSlowInEasing))
                            }
                        }
                        val alpha = if (usable) 1f else .45f
                        val highlighted = glow > .05f || selected
                        Box(Modifier.weight(1f).height(cellHeight)
                            .drawBehind {
                                if (glow > 0f) drawRect(CameraColors.Accent.copy(alpha = .18f * glow))
                                if (index > 0) drawLine(ManualValueHairline, Offset(0f, 14.dp.toPx()),
                                    Offset(0f, size.height - 14.dp.toPx()), 1.dp.toPx())
                                if (selected) drawRoundRect(CameraColors.Accent,
                                    Offset(size.width / 2 - 7.dp.toPx(), size.height - 4.dp.toPx()),
                                    Size(14.dp.toPx(), 2.dp.toPx()), CornerRadius(1.dp.toPx()))
                            }
                            .combinedClickable(enabled = usable, role = Role.Tab,
                                // A value that can be reset waits briefly after a tap: a second tap resets it without
                                // opening the slider. A value already on auto opens its slider straight away.
                                onClick = { onSelect(item.parameter) },
                                onDoubleClick = if (item.reset != null) ({ resetValue() }) else null,
                                onLongClick = item.onLongClick,
                                onLongClickLabel = item.longClickLabel)
                            .testTag("Camera ${item.label} control")
                            .languageSemantics { language ->
                                contentDescription = item.label + " " + language.text(item.spokenValue) +
                                    (item.mode?.let { ", " + language.text(it) } ?: "")
                                this.selected = selected
                                if (item.reset != null && usable) customActions = listOf(
                                    CustomAccessibilityAction(language.text(item.resetDescription)) { resetValue(); true })
                            }
                            .padding(horizontal = 1.dp),
                            contentAlignment = Alignment.Center) {
                            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                                OutlinedCameraText(item.label, when {
                                        highlighted -> CameraColors.Accent
                                        item.labelColor != null -> item.labelColor
                                        else -> CameraColors.Faint
                                    }.copy(alpha = alpha),
                                    TextStyle(fontSize = 8.5.sp, lineHeight = 10.sp, letterSpacing = 1.2.sp, fontWeight = FontWeight.Bold),
                                    Modifier.fillMaxWidth(), TextAlign.Center, translate = false, fillWidth = true)
                                OutlinedCameraText(item.value, (if (highlighted) CameraColors.Accent else item.valueColor).copy(alpha = alpha),
                                    valueStyle, Modifier.padding(top = 3.dp), translate = false)
                                // Under the value, a small A marks an automatic value, an orange dot one changed from
                                // its default and a P one held by a priority lock. The space is kept when there is no
                                // mark, so every value sits at the same height.
                                val mark = when (item.mode) {
                                    "AUTO" -> "A"
                                    "PRIORITY" -> "P"
                                    else -> null
                                }
                                Box(Modifier.padding(top = 1.dp).height(8.dp), contentAlignment = Alignment.Center) {
                                    if (mark != null) OutlinedCameraText(mark, (if (mark == "P") item.modeColor else CameraColors.Faint)
                                        .copy(alpha = alpha), TextStyle(fontSize = 7.5.sp, lineHeight = 8.sp, fontWeight = FontWeight.Bold),
                                        translate = mark == "P")
                                    else if (item.reset != null) Box(Modifier.size(4.dp)
                                        .background(CameraColors.Accent.copy(alpha = alpha), CircleShape))
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

/** Hairline between the values of the exposure panel. */
private val ManualValueHairline: Color get() = CameraColors.Text.copy(alpha = .06f)

private val ManualValueStyle = TextStyle(fontSize = 15.5.sp, lineHeight = 18.sp, fontWeight = FontWeight.SemiBold,
    letterSpacing = (-.1).sp, fontFeatureSettings = "tnum")

/** The widest value the row can show: the fastest shutter speeds take five digits. */
private const val ManualValueLongest = "1/88888"

