package com.unspektrawesome.ui.camera

import androidx.compose.foundation.background
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.drawOutline
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

/** How a raised surface is drawn where the controls sit over the live picture. */
internal enum class OverPicture {
    /** Takes the controls' shade, at the opacity chosen in settings, as the buttons do. */
    SHADE,
    /** Leaves the picture showing, for panels whose band already carries the shade. */
    CLEAR,
    /** Keeps its own solid fill, so a selection stays visible on any picture. */
    SOLID,
}

/**
 * A raised Paper surface: a soft shadow under it and a faint highlight along its top edge.
 * Over the live picture it follows [overPicture].
 */
@Composable
internal fun Modifier.paperRaised(shape: Shape, color: Color = CameraColors.Surface, elevation: Dp = 2.dp,
    overPicture: OverPicture = OverPicture.SHADE): Modifier {
    val onPicture = LocalControlsOverPicture.current && overPicture != OverPicture.SOLID
    if (onPicture && overPicture == OverPicture.CLEAR) return clip(shape)
    return paperRaisedFill(shape, if (onPicture) LocalCameraControlBackground.current else color, elevation, onPicture)
}

@Composable
private fun Modifier.paperRaisedFill(shape: Shape, fill: Color, elevation: Dp, overPicture: Boolean): Modifier {
    val highlight = if (overPicture) CameraColors.PictureHighlight else CameraColors.Highlight
    val shadowColor = Color.Black.copy(alpha = .5f)
    return (if (fill.alpha > .5f) shadow(elevation, shape, clip = false, ambientColor = shadowColor, spotColor = shadowColor) else this)
        .clip(shape).background(fill)
        .drawWithContent {
            drawContent()
            if (highlight.alpha > 0f) {
                val outline = shape.createOutline(size, layoutDirection, this)
                val edge = 1.dp.toPx()
                drawOutline(outline, Brush.verticalGradient(0f to highlight, .35f to Color.Transparent, endY = size.height),
                    style = Stroke(edge))
            }
        }
}

/** A recessed Paper well, such as the track of a segmented switch: darker than the band, with an inner shadow. */
@Composable
internal fun Modifier.paperWell(shape: Shape): Modifier {
    val overPicture = LocalControlsOverPicture.current
    val fill = if (overPicture) LocalCameraControlBackground.current.let { it.copy(alpha = minOf(1f, it.alpha + .15f)) }
        else CameraColors.Well
    val inner = Color.Black.copy(alpha = .6f)
    return clip(shape).background(fill).drawWithContent {
        drawContent()
        // Over the live picture the dark inner shadow reads as a black line, so the well stays flat there.
        if (overPicture) return@drawWithContent
        val outline = shape.createOutline(size, layoutDirection, this)
        val depth = 4.dp.toPx()
        drawOutline(outline, Brush.verticalGradient(0f to inner, depth / size.height.coerceAtLeast(1f) to Color.Transparent,
            endY = size.height), style = Stroke(depth))
    }
}
