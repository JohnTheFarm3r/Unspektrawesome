package com.unspektrawesome.ui.camera

import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.language.AppLanguage
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.*
import androidx.compose.ui.platform.testTag
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import com.unspektrawesome.language.LanguageText as Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.layout.IntrinsicMeasurable
import androidx.compose.ui.layout.IntrinsicMeasureScope
import androidx.compose.ui.layout.LayoutModifier
import androidx.compose.ui.layout.Measurable
import androidx.compose.ui.layout.MeasureResult
import androidx.compose.ui.layout.MeasureScope
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.toggleableState
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.state.ToggleableState
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.settings.CompositionGrid
import com.unspektrawesome.camera.exposure.AeEngine
import kotlin.math.ceil

internal fun Modifier.flowRowIntrinsicWidth(spacing: Dp, itemCount: Int) = then(object : LayoutModifier {
    override fun IntrinsicMeasureScope.maxIntrinsicWidth(measurable: IntrinsicMeasurable, height: Int): Int {
        // FlowRow wraps with ceiling pixel gaps but reports rounded gaps in its intrinsic width.
        val extraGap = ceil(spacing.toPx()).toInt() - spacing.roundToPx()
        return measurable.maxIntrinsicWidth(height) + extraGap * (itemCount - 1).coerceAtLeast(0)
    }

    override fun MeasureScope.measure(measurable: Measurable, constraints: Constraints): MeasureResult {
        val child = measurable.measure(constraints)
        return layout(child.width, child.height) { child.placeRelative(0, 0) }
    }
})

@Composable
internal fun Modifier.previewControlSurface(
    shape: Shape,
    overlayFraction: Float = 1f,
    selected: Boolean = false,
    selectedColor: Color = CameraColors.Accent,
): Modifier {
    val fraction = overlayFraction.coerceIn(0f, 1f)
    val background = LocalCameraControlBackground.current
    return clip(shape)
        .background(background.copy(alpha = background.alpha * fraction))
        .border(1.dp, if (selected) selectedColor else
            CameraColors.PreviewControlBorder.copy(alpha = CameraColors.PreviewControlBorder.alpha * fraction), shape)
}

@Composable
internal fun CameraOverlayToggle(checked: Boolean, label: String, onChange: (Boolean) -> Unit) {
    CameraOverlayToggle(checked, label, true, onChange)
}

@Composable
internal fun CameraOverlayToggle(checked: Boolean, label: String, enabled: Boolean, onChange: (Boolean) -> Unit) {
    if (LocalSettingsDesign.current) {
        SettingsSwitch(checked, label, enabled, onChange)
        return
    }
    Box(Modifier.heightIn(min = 40.dp).widthIn(min = 56.dp).clip(RoundedCornerShape(12.dp))
        .background(if (checked) CameraColors.MenuSelectedCard else CameraColors.MenuCard)
        .border(1.dp, if (checked) CameraColors.Accent else CameraColors.MenuBorder, RoundedCornerShape(12.dp))
        .clickable(enabled = enabled, role = Role.Switch) { onChange(!checked) }
        .languageSemantics { language -> contentDescription = language.text(label); toggleableState = if (checked) ToggleableState.On else ToggleableState.Off }
        .padding(horizontal = 12.dp, vertical = 8.dp), contentAlignment = Alignment.Center) {
        Text(if (checked) "ON" else "OFF", color = if (checked) CameraColors.Accent else CameraColors.Muted, fontSize = 10.sp)
    }
}

@Composable
internal fun CameraOverlayAction(label: String, modifier: Modifier = Modifier, enabled: Boolean = true, onClick: () -> Unit) {
    if (LocalSettingsDesign.current) {
        SettingsButton(label, modifier, enabled, onClick = onClick)
        return
    }
    Box(modifier.heightIn(min = 44.dp).clip(RoundedCornerShape(12.dp))
        .background(CameraColors.MenuCard)
        .border(1.dp, CameraColors.MenuBorder, RoundedCornerShape(12.dp))
        .clickable(enabled = enabled, role = Role.Button, onClick = onClick)
        .padding(horizontal = 12.dp, vertical = 10.dp), contentAlignment = Alignment.Center) {
        Text(label, color = CameraColors.Muted.copy(alpha = if (enabled) 1f else .4f), fontSize = 11.sp)
    }
}

@Composable
internal fun CameraQuickMenuAction(label: String, modifier: Modifier = Modifier, onClick: () -> Unit) {
    Row(modifier.fillMaxWidth().heightIn(min = 44.dp).clip(RoundedCornerShape(10.dp))
        .clickable(role = Role.Button, onClick = onClick).padding(horizontal = 8.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(label, color = CameraColors.Text, fontSize = 12.sp, modifier = Modifier.weight(1f))
        CameraGlyphIcon(CameraGlyph.Chevron, Modifier.size(14.dp), CameraColors.Muted)
    }
}

@Composable
internal fun CameraGridMenuAction(grid: CompositionGrid, onChange: (CompositionGrid) -> Unit) {
    val haptics = LocalHapticFeedback.current
    val ink = if (grid == CompositionGrid.OFF) CameraColors.Muted else CameraColors.Accent
    Row(Modifier.fillMaxWidth().heightIn(min = 44.dp).clip(RoundedCornerShape(10.dp))
        .clickable(role = Role.Button) {
            haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
            onChange(CompositionGrid.entries[(grid.ordinal + 1) % CompositionGrid.entries.size])
        }.languageSemantics { language -> contentDescription = language.text("Composition grid"); stateDescription = language.text(grid.label) }
        .padding(horizontal = 8.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        CameraGridIcon(grid, ink)
        FlowRow(Modifier.weight(1f).flowRowIntrinsicWidth(8.dp, 2), horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Text("Grid", modifier = Modifier.weight(1f), color = CameraColors.Text, fontSize = 12.sp)
            Text(grid.label, color = ink, fontSize = 12.sp)
        }
    }
}

@Composable
internal fun CameraPhotoFormatMenuRow(saveOriginalDng: Boolean, onChange: (Boolean) -> Unit) {
    Box(Modifier.languageSemantics { language -> contentDescription = language.text("Photo format") }) {
        PhoneToolSegmentRow(AppLanguage.text("Output")) {
            listOf(false, true).forEach { keepRaw ->
                PhoneToolSegment(if (keepRaw) "JPEG+DNG" else "JPEG", keepRaw == saveOriginalDng) { onChange(keepRaw) }
            }
        }
    }
}

@Composable
internal fun CameraGridIcon(grid: CompositionGrid, ink: Color, modifier: Modifier = Modifier) {
    Canvas(modifier.size(22.dp).border(1.dp, ink, RoundedCornerShape(2.dp))) {
        if (grid == CompositionGrid.OFF) drawLine(ink, Offset(0f, size.height), Offset(size.width, 0f), 1.dp.toPx())
        else drawCompositionGrid(grid, ink, .7.dp.toPx())
    }
}

/** How many seconds of burst frames are kept from before the shutter press. */
@Composable
internal fun CameraBurstHistoryMenuRow(seconds: Int, onChange: (Int) -> Unit) {
    val haptics = LocalHapticFeedback.current
    Box(Modifier.testTag("Burst history choices")) {
        PhoneToolSegmentRow(AppLanguage.text("Before shutter")) {
            (1..com.unspektrawesome.burst.BurstMemoryPlan.MAX_SECONDS).forEach { value ->
                PhoneToolSegment(AppLanguage.format("{value1} s", mapOf("value1" to value)), value == seconds, translate = false) {
                    haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                    onChange(value)
                }
            }
        }
    }
}

@Composable
internal fun CameraTimerMenuRow(seconds: Int, onChange: (Int) -> Unit) {
    val haptics = LocalHapticFeedback.current
    Box(Modifier.languageSemantics { language -> contentDescription = language.text("Self-timer") }) {
        PhoneToolSegmentRow(AppLanguage.text("Timer")) {
            listOf(0, 3, 5, 10).forEach { value ->
                PhoneToolSegment(if (value == 0) AppLanguage.text("OFF") else AppLanguage.format("{value1} s", mapOf("value1" to value)),
                    value == seconds, translate = false) {
                    haptics.performHapticFeedback(HapticFeedbackType.SegmentTick)
                    onChange(value)
                }
            }
        }
    }
}
