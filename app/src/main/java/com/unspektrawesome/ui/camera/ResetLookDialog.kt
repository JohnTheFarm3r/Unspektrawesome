package com.unspektrawesome.ui.camera

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import com.unspektrawesome.language.LanguageText as Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.R

@Composable
internal fun ResetLookDialog(rotation: Float, onDismiss: () -> Unit, onConfirm: () -> Unit) {
    CameraCenteredDialog(onDismiss, modifier = Modifier.testTag("Reset look dialog"), rotation = rotation) {
        Box(Modifier.size(56.dp).clip(CircleShape).background(CameraColors.Accent.copy(alpha = .16f)),
            contentAlignment = Alignment.Center) {
            CameraIcon(R.drawable.ic_sleek_rotate_ccw, Modifier.size(24.dp), color = CameraColors.Accent)
        }
        Text("Reset look?", Modifier.padding(top = 6.dp), color = CameraColors.Text, fontSize = 18.sp, lineHeight = 23.sp,
            fontWeight = FontWeight.Bold, textAlign = TextAlign.Center)
        Text("This restores all current spektrafilm settings to their defaults. Saved custom profiles will be kept.",
            color = CameraColors.Muted, fontSize = 13.sp, lineHeight = 19.sp, textAlign = TextAlign.Center)
        Box(Modifier.padding(top = 12.dp)) {
            CameraDialogButtonRow {
                CameraDialogButton("Cancel", primary = false, onClick = onDismiss, modifier = Modifier.weight(1f))
                CameraDialogButton("Reset look", primary = true, onClick = onConfirm, modifier = Modifier.weight(1f),
                    icon = R.drawable.ic_sleek_rotate_ccw)
            }
        }
    }
}

/** Asked when the profile editor is left with changes that are not saved as a profile. */
@Composable
internal fun LeaveEditorDialog(rotation: Float, onDismiss: () -> Unit, onLeave: () -> Unit) {
    CameraCenteredDialog(onDismiss, modifier = Modifier.testTag("Leave editor dialog"), rotation = rotation) {
        Box(Modifier.size(56.dp).clip(CircleShape).background(CameraColors.Accent.copy(alpha = .16f)),
            contentAlignment = Alignment.Center) {
            CameraIcon(R.drawable.ic_lucide_bookmark_plus, Modifier.size(24.dp), color = CameraColors.Accent)
        }
        Text("Leave without saving?", Modifier.padding(top = 6.dp), color = CameraColors.Text, fontSize = 18.sp,
            lineHeight = 23.sp, fontWeight = FontWeight.Bold, textAlign = TextAlign.Center)
        Text("Your changes are not saved as a profile. They stay on the camera until you pick another look.",
            color = CameraColors.Muted, fontSize = 13.sp, lineHeight = 19.sp, textAlign = TextAlign.Center)
        Box(Modifier.padding(top = 12.dp)) {
            CameraDialogButtonRow {
                CameraDialogButton("Keep editing", primary = false, onClick = onDismiss, modifier = Modifier.weight(1f))
                CameraDialogButton("Leave", primary = true, onClick = onLeave, modifier = Modifier.weight(1f))
            }
        }
    }
}
