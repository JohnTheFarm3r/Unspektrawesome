package com.unspektrawesome.ui.camera

import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.RepeatMode
import androidx.compose.animation.core.animateFloat
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.infiniteRepeatable
import androidx.compose.animation.core.rememberInfiniteTransition
import androidx.compose.animation.core.tween
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.spring
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.DialogProperties
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.vulkan.ShaderPreparationState
import kotlin.math.cos
import kotlin.math.sin

@Composable
internal fun ShaderPreparationDialog(state: ShaderPreparationState, onHide: () -> Unit) {
    var confirmHide by rememberSaveable { mutableStateOf(false) }
    val fraction = (state.completed.toFloat() / state.total.coerceAtLeast(1)).coerceIn(0f, 1f)
    val preparing = !state.failed && !confirmHide
    CameraDialogWindow(onDismiss = { if (confirmHide) confirmHide = false else confirmHide = true },
        properties = DialogProperties(dismissOnClickOutside = false),
        modifier = Modifier.testTag("Shader preparation dialog"), header = {
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Text(when {
                    state.failed -> "Shader preparation incomplete"
                    confirmHide -> "Hide shader preparation?"
                    else -> "Compiling shaders"
                }, Modifier.weight(1f), color = CameraColors.Text, fontWeight = FontWeight.SemiBold)
                if (preparing) {
                    Text("${(fraction * 100).toInt()}%", Modifier.padding(start = 12.dp).semantics {
                        progressBarRangeInfo = ProgressBarRangeInfo(fraction, 0f..1f)
                    }, translate = false, color = CameraColors.Accent, fontFamily = CameraTypography.Readout,
                        fontWeight = FontWeight.SemiBold, fontSize = 15.sp)
                }
            }
        }, footer = {
            FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.End),
                verticalArrangement = Arrangement.spacedBy(6.dp)) {
                when {
                    state.failed -> CameraDialogAction("Continue", primary = true, onClick = onHide)
                    confirmHide -> {
                        CameraDialogAction("Keep waiting", primary = true, onClick = { confirmHide = false })
                        CameraDialogAction("Continue anyway", primary = false, onClick = onHide)
                    }
                    else -> CameraDialogAction("Hide", primary = false, onClick = { confirmHide = true })
                }
            }
        }) {
            if (state.failed) {
                Text("Some shaders could not be prepared. The app will try again when they are needed.",
                    color = CameraColors.Muted, fontSize = 14.sp, lineHeight = 21.sp)
            } else if (confirmHide) {
                Text("Shader compilation uses a lot of resources. If you continue now, the camera may be slow and taking photos may be unavailable until compilation finishes.",
                    color = CameraColors.Muted, fontSize = 14.sp, lineHeight = 21.sp)
            } else {
                Box(Modifier.fillMaxWidth().padding(vertical = 8.dp), contentAlignment = Alignment.Center) {
                    ApertureProgress(fraction, Modifier.size(176.dp))
                }
                Text("Shader compilation can take from a few seconds up to 1-2 minutes, depending on your device.",
                    color = CameraColors.Muted, fontSize = 14.sp, lineHeight = 21.sp)
            }
    }
}

/**
 * Lens iris that opens and turns with the progress, inside a ring that fills to show how much is done.
 * Drawn on a 230 unit square; the centre dot pulses so the screen keeps moving while one step takes long.
 */
@Composable
private fun ApertureProgress(fraction: Float, modifier: Modifier = Modifier) {
    // A spring keeps its speed when the target moves, so the iris keeps up with fast progress instead of
    // restarting a slow glide at every step.
    val shown by animateFloatAsState(fraction, spring(dampingRatio = Spring.DampingRatioNoBouncy,
        stiffness = Spring.StiffnessMedium), label = "Aperture progress")
    val pulse by rememberInfiniteTransition(label = "Aperture pulse").animateFloat(0f, 1f,
        infiniteRepeatable(tween(800, easing = FastOutSlowInEasing), RepeatMode.Reverse), label = "Aperture pulse")
    val accent = CameraColors.Accent
    val border = CameraColors.MenuBorder
    val lens = CameraColors.Background
    val bladeLight = CameraColors.Surface
    val bladeDark = CameraColors.MenuCard
    Canvas(modifier.clearAndSetSemantics {}) {
        val unit = size.minDimension / 230f
        val c = center
        val ringRadius = 106f * unit
        drawCircle(border, ringRadius, c, style = Stroke(4f * unit))
        drawArc(accent, -90f, 360f * shown, useCenter = false, topLeft = Offset(c.x - ringRadius, c.y - ringRadius),
            size = Size(ringRadius * 2f, ringRadius * 2f), style = Stroke(4f * unit, cap = StrokeCap.Round))
        val lensRadius = 92f * unit
        drawCircle(lens, lensRadius, c)
        val opening = (10f + 44f * shown) * unit
        val outer = 130f * unit
        val turn = shown * 240f
        fun point(radius: Float, degrees: Float): Offset {
            val angle = Math.toRadians((degrees + turn).toDouble())
            return Offset(c.x + radius * cos(angle).toFloat(), c.y + radius * sin(angle).toFloat())
        }
        clipPath(Path().apply { addOval(Rect(c, lensRadius)) }) {
            for (blade in 0 until 6) {
                val start = 60f * blade
                val corners = listOf(point(opening, start), point(opening, start + 60f),
                    point(outer, start + 100f), point(outer, start + 30f))
                val path = Path().apply {
                    moveTo(corners[0].x, corners[0].y)
                    corners.drop(1).forEach { lineTo(it.x, it.y) }
                    close()
                }
                drawPath(path, if (blade % 2 == 0) bladeLight else bladeDark)
                drawPath(path, border, style = Stroke(1.dp.toPx()))
            }
        }
        drawCircle(border, lensRadius, c, style = Stroke(1.dp.toPx()))
        drawCircle(accent.copy(alpha = .35f + .65f * pulse), 8f * unit * (.7f + .3f * pulse), c)
    }
}
