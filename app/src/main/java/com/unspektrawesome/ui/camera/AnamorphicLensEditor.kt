package com.unspektrawesome.ui.camera

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.unspektrawesome.camera.Size2d
import com.unspektrawesome.language.LocalAppLanguage
import com.unspektrawesome.settings.RawEdgeCrop
import java.math.BigDecimal
import java.math.RoundingMode

private val DesqueezePresets = listOf(1f, 1.33f, 1.55f, 1.6f, 1.8f, 2f)

/** A desqueeze factor as people write it: 1.33×, 1.6×, 2×. */
internal fun desqueezeText(factor: Float): String =
    BigDecimal(factor.toDouble()).setScale(2, RoundingMode.HALF_UP).stripTrailingZeros().toPlainString() + "×"

@Composable
internal fun AnamorphicLensEditor(value: RawEdgeCrop, size: Size2d, onChange: (RawEdgeCrop) -> Unit) {
    val factor = value.desqueezeFactor
    var expanded by remember { mutableStateOf(false) }
    var custom by rememberSaveable { mutableStateOf(factor !in DesqueezePresets) }
    var text by rememberSaveable { mutableStateOf(if (factor == 1f) "" else factor.toString()) }
    fun parse(input: String) = input.replace(',', '.').toFloatOrNull()
        ?.takeIf { it.isFinite() && it in RawEdgeCrop.MIN_DESQUEEZE..RawEdgeCrop.MAX_DESQUEEZE }
    Column(Modifier.fillMaxWidth()) {
        AnamorphicStage(factor, size, custom)
        DiagramDropdownField("DESQUEEZE", if (custom) "Custom" else if (factor == 1f) "Off" else desqueezeText(factor), null,
            expanded, translateValue = custom || factor == 1f, number = 1,
            onExpand = { expanded = true }, onDismiss = { expanded = false }) {
            DesqueezePresets.forEach { preset ->
                DiagramMenuItem(if (preset == 1f) "Off" else desqueezeText(preset), !custom && factor == preset,
                    translate = preset == 1f) {
                    custom = false
                    expanded = false
                    onChange(value.copy(desqueeze = preset))
                }
            }
            DiagramMenuItem("Custom", custom) {
                custom = true
                text = if (factor == 1f) "" else factor.toString()
                expanded = false
            }
        }
        if (custom) SensorArtField(text, {
            if (it.length <= 5 && it.all { c -> c.isDigit() || c == '.' || c == ',' }) {
                text = it
                parse(it)?.let { factor -> onChange(value.copy(desqueeze = factor)) }
            }
        }, "Desqueeze factor", Modifier.padding(horizontal = 4.dp), keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
            error = if (parse(text) == null) "Enter a desqueeze factor from 1.05 to 2.5." else null)
        DiagramHint("For an anamorphic clip-on lens. Stretches the picture back to its true width in the viewfinder, videos and photos. Videos keep their width and become less tall; photos keep their height and become wider. Panoramas are not stretched.")
    }
}

/** The squeezed sensor picture, with a circle drawn as the lens records it, and the stretched result. */
@Composable
private fun AnamorphicStage(factor: Float, size: Size2d, custom: Boolean) {
    val renderer = LocalAppLanguage.current.renderer
    val active = factor > 1f
    val (frameWidth, frameHeight) = sensorArtFit(size.width, size.height, minOf(88f, 196f / factor).dp, 66.dp)
    val y0 = 30.dp
    val left = 14.dp
    val right = left + frameWidth + 34.dp
    val stretchedWidth = frameWidth * factor
    val middle = y0 + frameHeight / 2
    val radius = frameHeight * .33f
    val selected = if (custom) DesqueezePresets.size else DesqueezePresets.indexOf(factor)
    val ratio = BigDecimal(size.width.toDouble() * factor / size.height).setScale(2, RoundingMode.HALF_UP)
        .stripTrailingZeros().toPlainString()
    SensorArtStage(176.dp, "Anamorphic lens") {
        DiagramDrawing {
            box(left, y0, frameWidth, frameHeight, 0.dp, Diagram.Ink, 1.5.dp)
            oval(left + frameWidth / 2, middle, radius / factor, radius, SensorArt.Soft)
            arrow(left + frameWidth + 6.dp, middle, right - 6.dp, middle, if (active) CameraColors.Accent else Diagram.Line, 1.dp)
            box(right, y0, stretchedWidth, frameHeight, 0.dp, if (active) CameraColors.Accent else Diagram.Line, 1.5.dp,
                dashed = !active, fill = if (active) SensorArt.AccentFill else null)
            circle(right + stretchedWidth / 2, middle, radius, if (active) CameraColors.Accent else SensorArt.Dim)
            callout(right + stretchedWidth / 2, y0 + frameHeight, right + stretchedWidth / 2, 112.dp, active)
            line(14.dp, 150.dp, 230.dp, 150.dp, Diagram.Line, 1.dp)
            repeat(DesqueezePresets.size + 1) { index ->
                val x = (14 + index * 36).dp
                val on = index == selected
                line(x, 146.dp, x, 154.dp, if (on) CameraColors.Accent else Diagram.Hint, 1.dp, dashed = index == DesqueezePresets.size)
                if (on) dot(x, 150.dp, 3.5.dp)
            }
        }
        DiagramText("Squeezed by the lens", Modifier.at(left - 2.dp, 9.dp), size = 9f, maxWidth = frameWidth + 30.dp)
        DiagramText("Stretched back", Modifier.at(right, 9.dp), size = 9f, maxWidth = 150.dp,
            color = if (active) CameraColors.Accent else Diagram.Hint)
        Column(Modifier.at((right + stretchedWidth / 2 - 40.dp).coerceAtLeast(right - 20.dp), 114.dp).width(110.dp)) {
            DiagramLabel("Desqueeze", if (active) desqueezeText(factor) else renderer.text("Off"), active = active,
                maxWidth = 110.dp, valueTranslate = false)
            DiagramText(ratio + ":1", translate = false, mono = true, size = 9f, color = if (active) CameraColors.Accent else Diagram.Hint,
                maxWidth = 110.dp)
        }
        SensorArtMarker(1, 300.dp, 6.dp)
        val labels = DesqueezePresets.map { if (it == 1f) renderer.text("Off") else desqueezeText(it) } + renderer.text("Custom")
        labels.forEachIndexed { index, label ->
            val tick = 14 + index * 36
            val last = index == labels.lastIndex
            DiagramText(label, Modifier.at((if (last) tick - 12 else tick - 17).dp, 158.dp).width(if (last) 100.dp else 34.dp),
                translate = false, mono = true, size = 8.5f, color = if (index == selected) CameraColors.Accent else Diagram.Hint,
                maxWidth = if (last) 100.dp else 34.dp, align = if (last) TextAlign.Start else TextAlign.Center, maxLines = 1)
        }
    }
}
