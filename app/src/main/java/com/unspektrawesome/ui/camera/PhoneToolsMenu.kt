package com.unspektrawesome.ui.camera

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.border
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.selected
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.HorizontalDivider
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.semantics.toggleableState
import androidx.compose.ui.state.ToggleableState
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.camera.Size2d
import com.unspektrawesome.capture.CropRatio
import com.unspektrawesome.language.AppLanguage
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.settings.CameraPreferences
import com.unspektrawesome.settings.CompositionGrid

/** Title of the phone's tools menu. It has no close button: the arrow in the top bar closes it. */
@Composable
internal fun PhoneToolsHeader(title: String, detail: String?) {
    Row(Modifier.fillMaxWidth().padding(start = 14.dp, end = 14.dp, top = 12.dp, bottom = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(AppLanguage.text(title).uppercase(), Modifier.languageSemantics { heading() }, translate = false,
            color = CameraColors.Text, fontSize = 12.sp, lineHeight = 16.sp, letterSpacing = 1.4.sp,
            fontWeight = FontWeight.SemiBold, maxLines = 1)
        detail?.let {
            Text(it, Modifier.weight(1f), translate = false, color = CameraColors.Muted, fontSize = 10.sp, lineHeight = 14.sp,
                fontFamily = CameraTypography.Readout, maxLines = 1)
        }
    }
}

/**
 * Text that wraps only between words. When a translated word is longer than its slot, the type shrinks a little
 * until the word fits whole, instead of being split in the middle.
 */
@Composable
internal fun WordFitText(text: String, color: Color, fontSize: TextUnit, lineHeight: TextUnit, maxLines: Int,
    modifier: Modifier = Modifier, fontWeight: FontWeight? = null, textAlign: TextAlign? = null,
    fontFamily: androidx.compose.ui.text.font.FontFamily? = null, letterSpacing: TextUnit = TextUnit.Unspecified,
    translate: Boolean = true) {
    var scale by remember(text) { mutableStateOf(1f) }
    Text(text, modifier, color = color, fontSize = fontSize * scale, lineHeight = lineHeight * scale,
        fontWeight = fontWeight, fontFamily = fontFamily, letterSpacing = letterSpacing, textAlign = textAlign,
        maxLines = maxLines, translate = translate, onTextLayout = { layout ->
            val shown = layout.layoutInput.text.text
            val splitsWord = (0 until layout.lineCount - 1).any { line ->
                val end = layout.getLineEnd(line)
                end in 1 until shown.length && splitsWordAt(shown, end)
            }
            if ((splitsWord || layout.hasVisualOverflow) && scale > .6f) scale *= .92f
        })
}

/** Whether a line break before [index] cuts a word. Chinese and Japanese may break between most characters. */
private fun splitsWordAt(text: String, index: Int): Boolean {
    val before = text[index - 1]
    val after = text[index]
    if (before.isWhitespace() || after.isWhitespace() || before == '-') return false
    if (isWideScript(before) || isWideScript(after)) return after in SMALL_KANA_AND_MARKS
    return true
}

private const val SMALL_KANA_AND_MARKS = "ぁぃぅぇぉっゃゅょァィゥェォッャュョー、。"

private fun isWideScript(char: Char): Boolean = char.code in 0x3040..0x30FF || char.code in 0x3400..0x9FFF ||
    char.code in 0xF900..0xFAFF || char.code in 0xFF00..0xFFEF

/** Small capitals that start a group in the tools menu. */
@Composable
internal fun PhoneToolsSection(title: String) {
    Text(AppLanguage.text(title).uppercase(), Modifier.padding(start = 14.dp, end = 14.dp, top = 10.dp, bottom = 6.dp)
        .languageSemantics { heading() }, translate = false,
        color = CameraColors.Muted, fontSize = 9.5.sp, lineHeight = 12.sp, letterSpacing = 1.2.sp, fontWeight = FontWeight.Medium)
}

/** A switch shown as a card: its name, and its state in small capitals below. */
@Composable
internal fun RowScope.PhoneToolTile(title: String, value: String, selected: Boolean, enabled: Boolean = true,
    tag: String = title, toggle: Boolean = true, onClick: () -> Unit) {
    val shape = RoundedCornerShape(10.dp)
    // See-through like the other choices in the menu: an outline only, lime when switched on.
    val border by animateColorAsState(if (selected && enabled) CameraColors.Accent.copy(alpha = .6f) else CameraColors.Text.copy(alpha = .1f),
        tween(160), label = "Tool tile border")
    val ink = when {
        !enabled -> CameraColors.Muted.copy(alpha = .45f)
        selected -> CameraColors.Accent
        else -> CameraColors.Text
    }
    Column(Modifier.weight(1f).fillMaxHeight().heightIn(min = 44.dp).clip(shape)
        .border(1.dp, border, shape)
        .clickable(enabled = enabled, role = if (toggle) Role.Switch else Role.Button, onClick = onClick)
        .testTag("Tool $tag")
        .languageSemantics(mergeDescendants = true) { language ->
            if (toggle) toggleableState = if (selected) ToggleableState.On else ToggleableState.Off
            else stateDescription = language.text(value)
        }
        .padding(horizontal = 10.dp, vertical = 6.dp), verticalArrangement = Arrangement.Center) {
        WordFitText(title, ink, 12.sp, 15.sp, maxLines = 3, fontWeight = FontWeight.Medium)
        WordFitText(value, if (selected && enabled) CameraColors.Accent else CameraColors.Muted.copy(alpha = if (enabled) 1f else .45f),
            9.sp, 12.sp, maxLines = 1, letterSpacing = .6.sp, fontFamily = CameraTypography.Readout,
            fontWeight = FontWeight.Medium)
    }
}

/** A row of tiles that share the same height. */
@Composable
internal fun PhoneToolRow(content: @Composable RowScope.() -> Unit) {
    Row(Modifier.fillMaxWidth().height(IntrinsicSize.Min).padding(horizontal = 12.dp),
        horizontalArrangement = Arrangement.spacedBy(6.dp), content = content)
}

/** The View group: grid lines and focus peaking, shared by photo and video. */
@Composable
internal fun PhoneToolsView(preferences: CameraPreferences, onChange: (CameraPreferences) -> Unit) {
    PhoneToolsSection("View")
    PhoneToolRow {
        val grid = preferences.compositionGrid
        PhoneToolTile("Grid", AppLanguage.text(if (grid == CompositionGrid.OFF) "OFF" else grid.label).uppercase(),
            grid != CompositionGrid.OFF, toggle = false) {
            onChange(preferences.copy(compositionGrid = CompositionGrid.entries[(grid.ordinal + 1) % CompositionGrid.entries.size]))
        }
        PhoneToolTile("Peaking", AppLanguage.text(if (preferences.focusPeakingEnabled) "ON" else "OFF"),
            preferences.focusPeakingEnabled) {
            onChange(preferences.copy(focusPeakingEnabled = !preferences.focusPeakingEnabled))
        }
    }
}

/** The photo Frame group: one choice for each crop ratio, then saved crops and a new custom crop. */
@Composable
internal fun PhoneToolsPhotoFrame(preferences: CameraPreferences, rawSize: Size2d?, onChange: (CameraPreferences) -> Unit,
    onCustom: () -> Unit) {
    PhoneToolsFrameHeader()
    val raw = rawSize ?: Size2d(4000, 3000)
    val landscapeRaw = Size2d(maxOf(raw.width, raw.height), minOf(raw.width, raw.height))
    val choices = CropRatio.entries.filter { it != CropRatio.CUSTOM }.map { ratio ->
        val aspect = preferences.photoCrop.copy(ratio = ratio, swapped = false).sourceAspect(landscapeRaw).toFloat()
        // Shown upright, as the phone is held.
        FrameChoice("photo_frame_${ratio.name}", AppLanguage.text(ratio.label).uppercase(), 1f / aspect.coerceAtLeast(.1f),
            preferences.photoCrop.ratio == ratio && preferences.selectedPhotoCropId == null) {
            onChange(preferences.copy(photoCrop = preferences.photoCrop.copy(ratio = ratio), selectedPhotoCropId = null))
        }
    } + preferences.savedPhotoCrops.map { saved ->
        val name = saved.name.ifBlank { saved.crop.label() }
        val aspect = saved.crop.sourceAspect(landscapeRaw).toFloat()
        FrameChoice("photo_frame_${saved.id}", if (saved.name.isBlank()) AppLanguage.text("Custom").uppercase() else name,
            1f / aspect.coerceAtLeast(.1f), preferences.selectedPhotoCropId == saved.id && preferences.photoCrop == saved.crop,
            detail = saved.crop.label(), description = AppLanguage.format("Saved crop {name}", mapOf("name" to name))) {
            onChange(preferences.copy(photoCrop = saved.crop, selectedPhotoCropId = saved.id))
        }
    } + FrameChoice("photo_frame_custom", AppLanguage.text("Custom").uppercase(), 1f, false, custom = true,
        description = "Create custom crop", onClick = onCustom)
    PhoneToolsFrameChoices(choices, tag = "Photo frame choices")
}

/** Last line of the tools menu: reset the look, or open every setting. */
@Composable
internal fun PhoneToolsFooter(onReset: () -> Unit, onAllSettings: () -> Unit) {
    HorizontalDivider(color = CameraColors.MenuBorder, modifier = Modifier.padding(top = 10.dp, start = 12.dp, end = 12.dp))
    Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp, vertical = 2.dp), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.weight(1f).heightIn(min = 44.dp).clip(RoundedCornerShape(10.dp))
            .clickable(role = Role.Button, onClick = onReset).testTag("Reset video look").padding(horizontal = 10.dp),
            contentAlignment = Alignment.CenterStart) {
            Text("Reset look", color = CameraColors.Muted, fontSize = 12.sp, lineHeight = 16.sp)
        }
        Row(Modifier.weight(1f).heightIn(min = 44.dp).clip(RoundedCornerShape(10.dp))
            .clickable(role = Role.Button, onClick = onAllSettings).testTag("All settings").padding(horizontal = 10.dp),
            horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.End), verticalAlignment = Alignment.CenterVertically) {
            // The arrow keeps its size when a long translation wraps.
            Text("All settings", Modifier.weight(1f, fill = false), color = CameraColors.Text, fontSize = 12.sp,
                lineHeight = 16.sp, fontWeight = FontWeight.Medium, textAlign = TextAlign.End)
            CameraGlyphIcon(CameraGlyph.Chevron, Modifier.size(12.dp), CameraColors.Text)
        }
    }
}

/** A small choice button of the tools menu: a lime outline marks the selected one, there is no filled card. */
@Composable
internal fun RowScope.PhoneToolSegment(label: String, selected: Boolean, enabled: Boolean = true, tag: String = label,
    translate: Boolean = true, onClick: () -> Unit) {
    val shape = RoundedCornerShape(10.dp)
    val border by animateColorAsState(if (selected && enabled) CameraColors.Accent.copy(alpha = .6f) else Color.Transparent,
        tween(160), label = "Tool segment border")
    val ink = when {
        !enabled -> CameraColors.Muted.copy(alpha = .4f)
        selected -> CameraColors.Accent
        else -> PhoneToolSegmentInk
    }
    Box(Modifier.weight(1f).heightIn(min = 30.dp).clip(shape).border(1.dp, border, shape)
        .selectable(selected, enabled, Role.RadioButton, onClick = onClick).testTag(tag).padding(horizontal = 4.dp, vertical = 4.dp),
        contentAlignment = Alignment.Center) {
        WordFitText(if (translate) AppLanguage.text(label) else label, ink, 11.sp, 14.sp, maxLines = 1,
            Modifier.fillMaxWidth(), textAlign = TextAlign.Center, fontFamily = CameraTypography.Readout, translate = false)
    }
}

private val PhoneToolSegmentInk = Color(0xFFBDBDBD)

/** A row of [PhoneToolSegment]s with a name in front, such as the video downscale. */
@Composable
internal fun PhoneToolSegmentRow(name: String, content: @Composable RowScope.() -> Unit) {
    Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp), horizontalArrangement = Arrangement.spacedBy(6.dp),
        verticalAlignment = Alignment.CenterVertically) {
        WordFitText(name, CameraColors.Muted, 11.sp, 14.sp, maxLines = 2, Modifier.width(72.dp))
        Row(Modifier.weight(1f).selectableGroup(), horizontalArrangement = Arrangement.spacedBy(2.dp), content = content)
    }
}

/** The Frame heading, with a switch between its kinds of choices (aspect or pixels) at its end. */
@Composable
internal fun PhoneToolsFrameHeader(switch: (@Composable RowScope.() -> Unit)? = null) {
    Row(Modifier.fillMaxWidth().padding(end = 12.dp), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.weight(1f)) { PhoneToolsSection("Frame") }
        if (switch != null) Row(Modifier.width(IntrinsicSize.Max).widthIn(min = 150.dp).selectableGroup(),
            horizontalArrangement = Arrangement.spacedBy(2.dp), content = switch)
    }
}

/** One frame choice: the frame's shape drawn small, with its name under it. */
internal data class FrameChoice(val key: String, val label: String, val aspect: Float, val selected: Boolean,
    val enabled: Boolean = true, val detail: String? = null, val custom: Boolean = false, val description: String? = null,
    val onEdit: (() -> Unit)? = null, val onClick: () -> Unit)

/**
 * The frame choices in one row, as many as fit side by side. When there are more, the row scrolls and the next
 * choice shows half at the edge.
 */
@Composable
internal fun PhoneToolsFrameChoices(choices: List<FrameChoice>, tag: String, perRow: Int = 6) {
    val list = rememberLazyListState()
    val selected = choices.indexOfFirst { it.selected }
    LaunchedEffect(choices.size) { if (selected > perRow - 2) list.scrollToItem(selected - perRow / 2) }
    BoxWithConstraints(Modifier.fillMaxWidth().padding(horizontal = 12.dp)) {
        val fontScale = kotlin.math.sqrt(LocalDensity.current.fontScale.coerceAtLeast(1f))
        val fits = choices.size <= perRow && fontScale < 1.05f
        val visible = if (fits) choices.size.toFloat() else perRow - .5f
        val width = ((maxWidth - 2.dp * (visible.toInt())) / visible) * if (fits) 1f else fontScale
        LazyRow(state = list, overscrollEffect = null, modifier = Modifier.fillMaxWidth().selectableGroup().testTag(tag),
            userScrollEnabled = !fits, horizontalArrangement = Arrangement.spacedBy(2.dp)) {
            items(choices, key = { it.key }) { FrameChoiceTile(it, width) }
        }
    }
}

@Composable
private fun FrameChoiceTile(choice: FrameChoice, width: androidx.compose.ui.unit.Dp) {
    val shape = RoundedCornerShape(10.dp)
    val border by animateColorAsState(if (choice.selected) CameraColors.Accent.copy(alpha = .6f) else Color.Transparent,
        tween(160), label = "Frame choice border")
    val target = if (!choice.enabled) CameraColors.Muted.copy(alpha = .4f)
        else if (choice.selected) CameraColors.Accent else CameraColors.Muted
    val ink by animateColorAsState(target, tween(160), label = "Frame choice ink")
    Column(Modifier.width(width).heightIn(min = 56.dp).clip(shape).border(1.dp, border, shape)
        .combinedClickable(enabled = choice.enabled, role = Role.RadioButton, onClick = choice.onClick,
            onLongClick = choice.onEdit, onLongClickLabel = if (choice.onEdit != null) AppLanguage.text("Edit saved crop") else null)
        .testTag(choice.key)
        .languageSemantics { language ->
            selected = choice.selected
            contentDescription = choice.description?.let(language::text)
                ?: language.format("Crop {value1}", mapOf("value1" to choice.label))
        }
        .padding(horizontal = 2.dp, vertical = 6.dp),
        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(6.dp, Alignment.CenterVertically)) {
        Canvas(Modifier.width(32.dp).height(24.dp)) {
            if (choice.custom) {
                val arm = 7.dp.toPx()
                drawLine(ink, center - Offset(arm, 0f), center + Offset(arm, 0f), 1.4.dp.toPx())
                drawLine(ink, center - Offset(0f, arm), center + Offset(0f, arm), 1.4.dp.toPx())
            } else {
                val aspect = choice.aspect.coerceIn(.2f, 5f)
                val w = minOf(size.width - 2.dp.toPx(), size.height * aspect)
                val h = w / aspect
                val stroke = 1.2.dp.toPx()
                drawRoundRect(ink, Offset((size.width - w) / 2 + stroke / 2, (size.height - h) / 2 + stroke / 2),
                    Size(w - stroke, h - stroke), CornerRadius(2.dp.toPx()), style = Stroke(stroke))
            }
        }
        WordFitText(choice.label, ink, 8.5.sp, 10.sp, maxLines = 1, Modifier.fillMaxWidth(), textAlign = TextAlign.Center,
            fontFamily = CameraTypography.Readout, translate = false)
        choice.detail?.let {
            WordFitText(it, ink.copy(alpha = ink.alpha * .75f), 7.5.sp, 9.sp, maxLines = 1, Modifier.fillMaxWidth(),
                textAlign = TextAlign.Center, fontFamily = CameraTypography.Readout, translate = false)
        }
    }
}
