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
)

internal val ManualValuePositive = CameraColors.FocusLocked
internal val ManualValueNegative = CameraColors.FocusFailed

/** Green above zero, red below, white at zero. */
internal fun signedValueColor(value: Float): Color = when {
    value > 0f -> ManualValuePositive
    value < 0f -> ManualValueNegative
    else -> CameraColors.Text
}

@Composable
internal fun manualValueRowHeight(): Dp = 46.dp * LocalDensity.current.fontScale.coerceIn(1f, 1.6f)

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
    val fontScale = LocalDensity.current.fontScale
    val cellHeight = manualValueRowHeight()
    BoxWithConstraints(modifier.fillMaxWidth()) {
        val rows = manualValueRows(maxWidth, fontScale, values.size)
        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            values.chunked((values.size + rows - 1) / rows).forEach { group ->
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(2.dp)) {
                    group.forEach { item ->
                        val flash = key(item.parameter) { remember { Animatable(0f) } }
                        val selected = active == item.parameter
                        val glow = flash.value
                        val shape = RoundedCornerShape(12.dp)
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
                        Box(Modifier.weight(1f).height(cellHeight).clip(shape)
                            .background(when {
                                glow > 0f -> CameraColors.Accent.copy(alpha = .22f * glow)
                                selected -> CameraColors.Accent.copy(alpha = .12f)
                                else -> Color.Transparent
                            })
                            .border(1.dp, when {
                                glow > 0f -> CameraColors.Accent.copy(alpha = .75f * glow)
                                selected -> CameraColors.Accent.copy(alpha = .5f)
                                item.outline != null -> item.outline
                                else -> Color.Transparent
                            }, shape)
                            .combinedClickable(enabled = usable, role = Role.Tab,
                                // A value that can be reset waits briefly after a tap: a second tap resets it without
                                // opening the slider. A value already on auto opens its slider straight away.
                                onClick = { onSelect(item.parameter) },
                                onDoubleClick = if (item.reset != null) ({ resetValue() }) else null,
                                onLongClick = item.onLongClick,
                                onLongClickLabel = item.longClickLabel)
                            .testTag("Camera ${item.label} control")
                            .languageSemantics { language ->
                                contentDescription = item.label + " " + language.text(item.spokenValue)
                                this.selected = selected
                                if (item.reset != null && usable) customActions = listOf(
                                    CustomAccessibilityAction(language.text(item.resetDescription)) { resetValue(); true })
                            }
                            .padding(horizontal = 1.dp),
                            contentAlignment = Alignment.Center) {
                            Column(horizontalAlignment = Alignment.CenterHorizontally,
                                verticalArrangement = Arrangement.spacedBy(3.dp)) {
                                OutlinedCameraText(item.label, when {
                                        glow > .05f || selected -> CameraColors.Accent
                                        item.labelColor != null -> item.labelColor
                                        else -> CameraColors.Text
                                    }.copy(alpha = if (usable) 1f else .45f),
                                    androidx.compose.ui.text.TextStyle(fontSize = 9.5.sp, lineHeight = 11.sp, letterSpacing = .6.sp,
                                        fontFamily = CameraTypography.Readout),
                                    Modifier.fillMaxWidth(), TextAlign.Center, translate = false, fillWidth = true)
                                OutlinedCameraText(item.value, (if (glow > .05f) CameraColors.Accent else item.valueColor)
                                        .copy(alpha = if (usable) 1f else .45f),
                                    androidx.compose.ui.text.TextStyle(fontSize = 12.5.sp, lineHeight = 15.sp,
                                        fontFamily = CameraTypography.Readout),
                                    Modifier.fillMaxWidth(), TextAlign.Center, translate = false, fillWidth = true)
                            }
                        }
                    }
                }
            }
        }
    }
}

