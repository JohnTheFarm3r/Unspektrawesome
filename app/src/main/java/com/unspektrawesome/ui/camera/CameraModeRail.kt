package com.unspektrawesome.ui.camera

import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.language.LocalAppLanguage
import com.unspektrawesome.language.languageSemantics
import com.unspektrawesome.language.LanguageText as Text
import kotlin.math.roundToInt

/**
 * The capture modes as a segmented switch: a recessed track with the chosen mode raised out of it. The segments share
 * the width equally, and the track scrolls only when long translated names do not fit.
 */
@Composable
internal fun CameraModeRail(
    mode: CaptureMode,
    enabled: Boolean,
    onSelect: (CaptureMode) -> Unit,
    modifier: Modifier = Modifier,
) {
    val renderer = LocalAppLanguage.current.renderer
    val labels = CaptureMode.entries.map { renderer.text(it.label) }
    val density = LocalDensity.current
    val textStyle = TextStyle(fontSize = 10.sp, lineHeight = 13.sp, letterSpacing = .8.sp, fontWeight = FontWeight.Bold)
    val measurer = rememberTextMeasurer()
    val sizes = labels.map { measurer.measure(it, textStyle, softWrap = false, maxLines = 1).size }
    val needed = sizes.map { size -> with(density) { size.width.toDp() + 16.dp } }
    val trackHeight = with(density) { sizes.maxOf { it.height }.toDp() + 21.dp }.coerceAtLeast(34.dp)
    val scroll = rememberScrollState()
    val track = RoundedCornerShape(50)
    Box(modifier.fillMaxWidth().height(trackHeight + 10.dp).padding(horizontal = 14.dp, vertical = 5.dp)
        .testTag("Capture mode rail")) {
        BoxWithConstraints(Modifier.fillMaxSize().paperWell(track).padding(3.dp)) {
            val equal = maxWidth / labels.size
            val cells = needed.map { maxOf(it, equal) }
            val viewportWidth = maxWidth
            LaunchedEffect(mode, labels, cells, viewportWidth, scroll.maxValue) {
                val center = cells.take(mode.ordinal).fold(0.dp) { sum, width -> sum + width } + cells[mode.ordinal] / 2
                val offset = with(density) { (center - viewportWidth / 2).toPx().roundToInt() }
                scroll.animateScrollTo(offset.coerceIn(0, scroll.maxValue))
            }
            Row(Modifier.fillMaxHeight().horizontalScroll(scroll, overscrollEffect = null).selectableGroup(),
                verticalAlignment = Alignment.CenterVertically) {
                CaptureMode.entries.forEachIndexed { index, candidate ->
                    val selected = candidate == mode
                    val color = if (selected) CameraColors.Text else CameraColors.Faint
                    Box(Modifier.width(cells[index]).fillMaxHeight()
                        .then(if (selected) Modifier.paperRaised(track, CameraColors.MenuSelectedCard, 1.dp, OverPicture.SOLID) else Modifier)
                        .clip(track)
                        .selectable(selected, enabled = enabled, role = Role.Tab, onClick = { onSelect(candidate) })
                        .testTag("Capture mode ${candidate.name}")
                        .languageSemantics { language -> contentDescription = language.text(candidate.label) },
                        contentAlignment = Alignment.Center) {
                        OutlinedCameraText(candidate.label, color.copy(alpha = if (enabled) 1f else .45f), textStyle)
                    }
                }
            }
        }
    }
}
