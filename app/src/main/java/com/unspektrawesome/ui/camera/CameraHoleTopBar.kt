package com.unspektrawesome.ui.camera

import android.os.Build
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.layout.Layout
import androidx.compose.ui.layout.boundsInRoot
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.onPlaced
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt

/**
 * The front camera hole at the top of the window, in window pixels, or null when the screen reports none there.
 * The exact outline is used where the phone provides it; otherwise the reported box, which reaches up to the
 * screen edge, is narrowed to a circle resting on its bottom.
 */
@Composable
internal fun rememberCameraHole(): Rect? {
    // Reading the inset follows rotation and fold changes.
    val top = WindowInsets.displayCutout.getTop(LocalDensity.current)
    val cutout = LocalView.current.rootWindowInsets?.displayCutout ?: return null
    if (top <= 0) return null
    val box = cutout.boundingRectTop.takeUnless { it.isEmpty } ?: return null
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        cutout.cutoutPath?.let { path ->
            // Only the filled area counts: some phones add zero-width lines to the screen edge to the outline.
            val area = android.graphics.Region().apply {
                setPath(path, android.graphics.Region(-10000, -10000, 10000, 10000))
            }.bounds
            if (!area.isEmpty && area.top < box.bottom)
                return Rect(area.left.toFloat(), area.top.toFloat(), area.right.toFloat(), area.bottom.toFloat())
        }
    }
    val size = minOf(box.width(), box.height()).toFloat()
    val center = box.exactCenterX()
    return Rect(center - size / 2, box.bottom - size, center + size / 2, box.bottom.toFloat())
}

/**
 * The phone's top bar around the front camera hole. The buttons keep their order and share the space on both
 * sides of the hole, beside it; the tools menu shows only as a small arrow just under the hole, wherever it is.
 */
@Composable
internal fun CameraHoleTopBar(
    hole: Rect,
    cells: List<@Composable RowScope.() -> Unit>,
    menuOpen: Boolean,
    menuKey: Modifier,
    maxWidth: Dp,
    modifier: Modifier,
    onMenuBounds: (Rect) -> Unit,
) {
    // Where the bar sits in the window, to line the buttons up with the hole.
    var origin by remember { mutableStateOf(Offset.Zero) }
    Layout(modifier = modifier.onPlaced { origin = it.positionInRoot() }, content = {
        cells.forEach { cell -> Row(Modifier.fillMaxSize(), verticalAlignment = Alignment.CenterVertically) { cell() } }
        Box(Modifier.size(44.dp, 22.dp).onGloballyPositioned { onMenuBounds(it.boundsInRoot()) }.then(menuKey),
            contentAlignment = Alignment.TopCenter) { TopMenuArrow(menuOpen) }
    }) { measurables, constraints ->
        val width = constraints.maxWidth
        val cellHeight = 48.dp.roundToPx()
        val margin = 10.dp.roundToPx()
        val minCell = 40.dp.roundToPx()
        val band = minOf(width, maxWidth.roundToPx())
        val bandLeft = (width - band) / 2 + 4.dp.roundToPx()
        val bandRight = (width + band) / 2 - 4.dp.roundToPx()
        val holeLeft = (hole.left - origin.x).roundToInt()
        val holeRight = (hole.right - origin.x).roundToInt()
        val holeMiddle = (holeLeft + holeRight) / 2
        val holeCenterY = (hole.center.y - origin.y).roundToInt()
        val holeBottom = (hole.bottom - origin.y).roundToInt()
        val gapLeft = minOf(holeLeft - margin, holeMiddle - 22.dp.roundToPx())
        val gapRight = maxOf(holeRight + margin, holeMiddle + 22.dp.roundToPx())
        val leftSpan = (gapLeft - bandLeft).coerceAtLeast(0)
        val rightSpan = (bandRight - gapRight).coerceAtLeast(0)
        val count = measurables.size - 1
        // Each side takes buttons in proportion to its room, as far as its room allows.
        val leftRoom = leftSpan / minCell
        val rightRoom = rightSpan / minCell
        val share = if (leftSpan + rightSpan == 0) 0 else (count * leftSpan.toFloat() / (leftSpan + rightSpan)).roundToInt()
        val leftCount = share.coerceIn((count - rightRoom).coerceIn(0, count), minOf(leftRoom, count).coerceAtLeast((count - rightRoom).coerceIn(0, count)))
        val rightCount = count - leftCount
        // Buttons sit level with the hole, but never above the window's top edge.
        val cellTop = (holeCenterY - cellHeight / 2).coerceAtLeast(-origin.y.roundToInt() + 2.dp.roundToPx())
        // Each group is drawn a little tighter than its room and kept centered in it.
        val leftCell = if (leftCount == 0) 0 else (leftSpan * TIGHTEN / leftCount).roundToInt()
        val rightCell = if (rightCount == 0) 0 else (rightSpan * TIGHTEN / rightCount).roundToInt()
        val leftStart = bandLeft + (leftSpan - leftCell * leftCount) / 2
        val rightStart = gapRight + (rightSpan - rightCell * rightCount) / 2
        val placeables = measurables.dropLast(1).mapIndexed { index, measurable ->
            measurable.measure(Constraints.fixed(if (index < leftCount) leftCell else rightCell, cellHeight))
        }
        val arrow = measurables.last().measure(Constraints())
        val bottom = maxOf(cellTop + cellHeight, holeBottom + arrow.height)
        layout(width, bottom.coerceIn(constraints.minHeight, constraints.maxHeight)) {
            placeables.forEachIndexed { index, placeable ->
                val x = if (index < leftCount) leftStart + index * leftCell else rightStart + (index - leftCount) * rightCell
                placeable.place(x, cellTop)
            }
            // The arrow's drawing has empty space above it, so it is tucked up to sit right under the hole.
            arrow.place(holeMiddle - arrow.width / 2, holeBottom - 3.dp.roundToPx())
        }
    }
}

private const val TIGHTEN = .9f
