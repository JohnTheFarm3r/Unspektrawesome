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
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.foundation.background
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.semantics.toggleableState
import androidx.compose.ui.state.ToggleableState
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.TextLayoutResult
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.camera.Size2d
import com.unspektrawesome.capture.CropRatio
import com.unspektrawesome.language.AppLanguage
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.settings.CameraPreferences

/** Title of the phone's tools menu. It has no close button: the arrow in the top bar closes it. */
@Composable
internal fun PhoneToolsHeader(title: String, detail: String?) {
    Row(Modifier.fillMaxWidth().padding(start = 14.dp, end = 14.dp, top = 12.dp, bottom = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
        Text(AppLanguage.text(title).uppercase(), Modifier.languageSemantics { heading() }, translate = false,
            color = CameraColors.Faint, fontSize = 8.5.sp, lineHeight = 12.sp, letterSpacing = 1.4.sp,
            fontWeight = FontWeight.Bold, maxLines = 1)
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
    val measurer = rememberTextMeasurer()
    val shown = if (translate) AppLanguage.text(text) else text
    // The slot's width and the resolved style from the last layout, so a new text can be fitted before it is drawn.
    var slot by remember { mutableStateOf<Pair<Constraints, TextStyle>?>(null) }
    val fitted = remember(shown, slot, maxLines) {
        slot?.let { (constraints, style) ->
            var candidate = 1f
            while (candidate > .6f && !wordFits(measurer.measure(shown, style.copy(fontSize = fontSize * candidate,
                    lineHeight = lineHeight * candidate), maxLines = maxLines, constraints = constraints))) candidate *= .92f
            candidate
        }
    }
    // Fallback for the first layout, before the slot is known.
    var stepped by remember(text) { mutableStateOf<Float?>(null) }
    val scale = stepped ?: fitted ?: 1f
    Text(text, modifier, color = color, fontSize = fontSize * scale, lineHeight = lineHeight * scale,
        fontWeight = fontWeight, fontFamily = fontFamily, letterSpacing = letterSpacing, textAlign = textAlign,
        maxLines = maxLines, translate = translate, onTextLayout = { layout ->
            val input = layout.layoutInput
            slot = input.constraints to input.style.copy(fontSize = fontSize, lineHeight = lineHeight)
            if (!wordFits(layout) && scale > .6f) stepped = scale * .92f
        })
}

private fun wordFits(layout: TextLayoutResult): Boolean {
    val shown = layout.layoutInput.text.text
    val splitsWord = (0 until layout.lineCount - 1).any { line ->
        val end = layout.getLineEnd(line)
        end in 1 until shown.length && splitsWordAt(shown, end)
    }
    return !splitsWord && !layout.hasVisualOverflow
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
    Text(AppLanguage.text(title).uppercase(), Modifier.padding(start = 15.dp, end = 15.dp, top = 12.dp, bottom = 10.dp)
        .languageSemantics { heading() }, translate = false,
        color = CameraColors.Faint, fontSize = 8.sp, lineHeight = 11.sp, letterSpacing = 1.4.sp, fontWeight = FontWeight.Bold)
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
        FrameChoice("photo_frame_${ratio.name}", AppLanguage.text(ratio.label), 1f / aspect.coerceAtLeast(.1f),
            preferences.photoCrop.ratio == ratio && preferences.selectedPhotoCropId == null) {
            onChange(preferences.copy(photoCrop = preferences.photoCrop.copy(ratio = ratio), selectedPhotoCropId = null))
        }
    } + preferences.savedPhotoCrops.map { saved ->
        val name = saved.name.ifBlank { saved.crop.label() }
        val aspect = saved.crop.sourceAspect(landscapeRaw).toFloat()
        FrameChoice("photo_frame_${saved.id}", if (saved.name.isBlank()) AppLanguage.text("Custom") else name,
            1f / aspect.coerceAtLeast(.1f), preferences.selectedPhotoCropId == saved.id && preferences.photoCrop == saved.crop,
            detail = saved.crop.label(), description = AppLanguage.format("Saved crop {name}", mapOf("name" to name))) {
            onChange(preferences.copy(photoCrop = saved.crop, selectedPhotoCropId = saved.id))
        }
    } + FrameChoice("photo_frame_custom", AppLanguage.text("Custom"), 1f, false, custom = true,
        description = "Create custom crop", onClick = onCustom)
    PhoneToolsFrameChoices(choices, tag = "Photo frame choices")
}

/**
 * A small choice of the tools menu, built like the capture mode switch: the choices sit in a recessed track and the
 * selected one is a raised segment.
 */
@Composable
internal fun RowScope.PhoneToolSegment(label: String, selected: Boolean, enabled: Boolean = true, tag: String = label,
    translate: Boolean = true, onClick: () -> Unit) {
    val shape = RoundedCornerShape(50)
    val raised by animateColorAsState(if (selected && enabled) CameraColors.MenuSelectedCard else Color.Transparent,
        tween(160), label = "Tool segment fill")
    val ink = when {
        !enabled -> CameraColors.Muted.copy(alpha = .4f)
        selected -> CameraColors.Text
        else -> CameraColors.Muted
    }
    Box(Modifier.weight(1f).heightIn(min = 34.dp)
        .shadow(if (selected && enabled) 2.dp else 0.dp, shape, clip = false)
        .clip(shape).background(raised)
        .selectable(selected, enabled, Role.RadioButton, onClick = onClick).testTag(tag).padding(horizontal = 4.dp, vertical = 4.dp),
        contentAlignment = Alignment.Center) {
        WordFitText(if (translate) AppLanguage.text(label) else label, ink, 12.sp, 15.sp, maxLines = 1,
            Modifier.fillMaxWidth(), textAlign = TextAlign.Center, translate = false, fontWeight = FontWeight.Bold)
    }
}

/** The recessed track that holds a row of [PhoneToolSegment]s. */
@Composable
internal fun Modifier.phoneToolSegmentTrack(): Modifier = paperWell(RoundedCornerShape(50)).padding(3.dp)

/**
 * A row of [PhoneToolSegment]s with a name in front, such as the video downscale. Without a name the switch takes
 * the full width, for a section whose heading already names it.
 */
@Composable
internal fun PhoneToolSegmentRow(name: String?, content: @Composable RowScope.() -> Unit) {
    Row(Modifier.fillMaxWidth().padding(horizontal = 12.dp), horizontalArrangement = Arrangement.spacedBy(6.dp),
        verticalAlignment = Alignment.CenterVertically) {
        if (name != null) WordFitText(name, CameraColors.Muted, 11.sp, 14.sp, maxLines = 2, Modifier.width(72.dp))
        Row(Modifier.weight(1f).phoneToolSegmentTrack().selectableGroup(), horizontalArrangement = Arrangement.spacedBy(2.dp),
            content = content)
    }
}

/** The Frame heading, with a switch between its kinds of choices (aspect or pixels) at its end. */
@Composable
internal fun PhoneToolsFrameHeader(switch: (@Composable RowScope.() -> Unit)? = null) {
    Row(Modifier.fillMaxWidth().padding(end = 12.dp), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.weight(1f)) { PhoneToolsSection("Frame") }
        if (switch != null) Row(Modifier.width(IntrinsicSize.Max).widthIn(min = 150.dp).phoneToolSegmentTrack().selectableGroup(),
            horizontalArrangement = Arrangement.spacedBy(2.dp), content = switch)
    }
}

/** One frame choice: the frame's shape drawn small, with its name under it. */
internal data class FrameChoice(val key: String, val label: String, val aspect: Float, val selected: Boolean,
    val enabled: Boolean = true, val detail: String? = null, val custom: Boolean = false, val description: String? = null,
    val onEdit: (() -> Unit)? = null, val onClick: () -> Unit)

/**
 * The frame choices as drawn shapes, as many side by side as fit at a readable size. More choices wrap onto
 * further rows, so none is cut off at the edge.
 */
@Composable
internal fun PhoneToolsFrameChoices(choices: List<FrameChoice>, tag: String) {
    BoxWithConstraints(Modifier.fillMaxWidth().padding(horizontal = 12.dp)) {
        val fontScale = kotlin.math.sqrt(LocalDensity.current.fontScale.coerceAtLeast(1f))
        val columns = (maxWidth / (54.dp * fontScale)).toInt().coerceIn(3, 8)
        Column(Modifier.fillMaxWidth().selectableGroup().testTag(tag), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            choices.chunked(columns).forEach { row ->
                Row(Modifier.fillMaxWidth().height(IntrinsicSize.Min), horizontalArrangement = Arrangement.spacedBy(2.dp)) {
                    row.forEach { FrameChoiceTile(it, Modifier.weight(1f).fillMaxHeight()) }
                    repeat(columns - row.size) { androidx.compose.foundation.layout.Spacer(Modifier.weight(1f)) }
                }
            }
        }
    }
}

@Composable
private fun FrameChoiceTile(choice: FrameChoice, modifier: Modifier) {
    val shape = RoundedCornerShape(12.dp)
    val border by animateColorAsState(if (choice.selected) CameraColors.Accent else Color.Transparent,
        tween(160), label = "Frame choice border")
    val target = if (!choice.enabled) CameraColors.Muted.copy(alpha = .4f)
        else if (choice.selected) CameraColors.Accent else CameraColors.Muted
    val ink by animateColorAsState(target, tween(160), label = "Frame choice ink")
    // The shape is drawn in a muted tone and named in full ink, until the choice is selected.
    val labelTarget = if (!choice.enabled) CameraColors.Muted.copy(alpha = .4f)
        else if (choice.selected) CameraColors.Accent else CameraColors.Text
    val labelInk by animateColorAsState(labelTarget, tween(160), label = "Frame choice label")
    Column(modifier.heightIn(min = 60.dp).clip(shape)
        .background(if (choice.selected) CameraColors.MenuSelectedCard else Color.Transparent)
        .border(1.5.dp, border, shape)
        .combinedClickable(enabled = choice.enabled, role = Role.RadioButton, onClick = choice.onClick,
            onLongClick = choice.onEdit, onLongClickLabel = if (choice.onEdit != null) AppLanguage.text("Edit saved crop") else null)
        .testTag(choice.key)
        .languageSemantics { language ->
            selected = choice.selected
            contentDescription = choice.description?.let(language::text)
                ?: language.format("Crop {value1}", mapOf("value1" to choice.label))
        }
        .padding(horizontal = 2.dp, vertical = 6.dp),
        horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(5.dp, Alignment.CenterVertically)) {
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
        WordFitText(choice.label, labelInk, 10.sp, 12.sp, maxLines = 1, Modifier.fillMaxWidth(), textAlign = TextAlign.Center,
            fontWeight = FontWeight.Bold, translate = false)
        choice.detail?.let {
            WordFitText(it, ink.copy(alpha = ink.alpha * .75f), 7.5.sp, 9.sp, maxLines = 1, Modifier.fillMaxWidth(),
                textAlign = TextAlign.Center, fontFamily = CameraTypography.Readout, translate = false)
        }
    }
}
