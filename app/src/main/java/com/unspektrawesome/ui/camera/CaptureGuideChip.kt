package com.unspektrawesome.ui.camera

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.language.LocalTextOverPicture
import com.unspektrawesome.language.LanguageText as Text

internal enum class GuideChipSurface { GLASS, SOLID, LIME }

internal val GuideLabelStyle = TextStyle(fontFamily = EditorSans, fontWeight = FontWeight.Medium, fontSize = 13.sp,
    lineHeight = 16.sp)

/** A short instruction for the capture guides: an icon and one line of text on a rounded chip. */
@Composable
internal fun CaptureGuideChip(text: String, icon: Int, modifier: Modifier = Modifier,
    surface: GuideChipSurface = GuideChipSurface.GLASS, warning: Boolean = false, iconRotation: Float = 0f,
    arguments: Map<String, Any?>? = null, iconSize: Dp = 15.dp) {
    val shape = RoundedCornerShape(12.dp)
    val background = when (surface) {
        GuideChipSurface.GLASS -> CameraColors.GuideGlass
        GuideChipSurface.SOLID -> CameraColors.GuideChip
        GuideChipSurface.LIME -> CameraColors.Accent.copy(alpha = .92f)
    }
    val ring = when {
        surface == GuideChipSurface.LIME -> null
        warning -> CameraColors.Warning.copy(alpha = if (surface == GuideChipSurface.GLASS) .55f else .6f)
        else -> CameraColors.OnViewfinder.copy(alpha = if (surface == GuideChipSurface.GLASS) .08f else .06f)
    }
    val ink = if (surface == GuideChipSurface.LIME) CameraColors.OnAccent else CameraColors.OnViewfinder
    val iconInk = when {
        surface == GuideChipSurface.LIME -> CameraColors.OnAccent
        warning -> CameraColors.Warning
        else -> CameraColors.Accent
    }
    CompositionLocalProvider(LocalTextOverPicture provides false) {
        Row(modifier.heightIn(min = 34.dp).clip(shape).background(background, shape)
            .then(if (ring != null) Modifier.border(1.dp, ring, shape) else Modifier)
            .padding(horizontal = if (surface == GuideChipSurface.SOLID) 13.dp else 12.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Icon(painterResource(icon), null, Modifier.size(iconSize).rotate(iconRotation), tint = iconInk)
            Text(text, arguments = arguments, color = ink, maxLines = 2, style = GuideLabelStyle)
        }
    }
}
