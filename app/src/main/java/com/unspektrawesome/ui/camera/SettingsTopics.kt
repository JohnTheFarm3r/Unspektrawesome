package com.unspektrawesome.ui.camera

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.ScrollState
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.Layout
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.unspektrawesome.language.LanguageText as Text
import com.unspektrawesome.language.LocalAppLanguage
import com.unspektrawesome.settings.AppDisplaySize

/**
 * One topic of a settings page: a title with its current values in the overview list, and the
 * drawing and rows that open when it is tapped.
 */
internal class SettingsTopic(
    val title: String,
    val summary: String?,
    val symbol: SettingsSymbol,
    val group: String? = null,
    val content: @Composable ColumnScope.(ScrollState) -> Unit,
)

/** The topic whose rows are being composed, so search can open it before scrolling to a row. */
internal class SettingsTopicMark(val title: String, val hidden: Boolean)

internal val LocalSettingsTopic = compositionLocalOf<SettingsTopicMark?> { null }

/** True when [label] is the title of the open topic, so its section label would only repeat the page title. */
@Composable
internal fun repeatsTopicTitle(label: String): Boolean = LocalSettingsTopic.current?.let { !it.hidden && it.title == label } == true

/**
 * A settings page shown as a short list of topics. Tapping a topic opens a page with only its
 * drawing and settings. Large screens show the list and the open topic side by side.
 */
@Composable
internal fun SettingsTopicPage(
    topics: List<SettingsTopic>,
    modifier: Modifier = Modifier,
    forcedTopic: String? = null,
    header: (@Composable ColumnScope.() -> Unit)? = null,
    footer: (@Composable ColumnScope.() -> Unit)? = null,
    onTopicChanged: (String?) -> Unit = {},
) {
    val page = LocalSettingsSearchPage.current
    val search = LocalSettingsSearch.current
    val large = AppDisplaySize.isLargeScreen(LocalConfiguration.current)
    var chosen by rememberSaveable { mutableStateOf<String?>(null) }
    LaunchedEffect(forcedTopic) { if (forcedTopic != null) chosen = forcedTopic }
    val request = search?.topicRequest
    LaunchedEffect(request) {
        if (request != null && request.page == page && topics.any { it.title == request.topic }) {
            chosen = request.topic
            search.topicRequest = null
        }
    }
    val open = topics.firstOrNull { it.title == chosen } ?: if (large) topics.firstOrNull() else null
    LaunchedEffect(open?.title) { onTopicChanged(open?.title) }
    BackHandler(enabled = !large && open != null) { chosen = null }
    val listScroll = rememberScrollState()
    Box(modifier.fillMaxSize()) {
        if (large) {
            Row(Modifier.fillMaxSize()) {
                TopicList(topics, open?.title, listScroll, header, footer, Modifier.widthIn(max = 380.dp).weight(.42f)) { chosen = it }
                Box(Modifier.width(1.dp).fillMaxHeight().background(Diagram.Hairline))
                CameraPageTransition(open?.title, Modifier.weight(.58f).fillMaxHeight(),
                    order = { title -> topics.indexOfFirst { it.title == title } }) { title ->
                    topics.firstOrNull { it.title == title }?.let { TopicDetail(it, showBack = false) { chosen = null } }
                }
            }
        } else {
            CameraPageTransition(open?.title, Modifier.fillMaxSize(), order = { if (it == null) 0 else 1 }) { title ->
                val topic = topics.firstOrNull { it.title == title }
                if (topic == null) TopicList(topics, null, listScroll, header, footer, Modifier.fillMaxSize()) { chosen = it }
                else TopicDetail(topic, showBack = true) { chosen = null }
            }
        }
        // While searching, closed topics are composed without being shown so their rows can be found.
        if (search?.searching == true) {
            topics.filter { it.title != open?.title }.forEach { topic ->
                CompositionLocalProvider(LocalSettingsTopic provides SettingsTopicMark(topic.title, hidden = true)) {
                    val scroll = rememberScrollState()
                    Layout({ Column { topic.content(this, scroll) } }) { measurables, constraints ->
                        measurables.forEach { it.measure(constraints.copy(minHeight = 0, maxHeight = Constraints.Infinity)) }
                        layout(0, 0) {}
                    }
                }
            }
        }
    }
}

@Composable
private fun TopicList(topics: List<SettingsTopic>, selected: String?, scroll: ScrollState,
    header: (@Composable ColumnScope.() -> Unit)?, footer: (@Composable ColumnScope.() -> Unit)?,
    modifier: Modifier, onOpen: (String) -> Unit) {
    DiagramPage(scroll, modifier.testTag("Settings topics")) {
        header?.invoke(this)
        val groups = topics.fold(mutableListOf<Pair<String?, MutableList<SettingsTopic>>>()) { list, topic ->
            if (list.isEmpty() || list.last().first != topic.group) list.add(topic.group to mutableListOf())
            list.last().second.add(topic)
            list
        }
        groups.forEach { (group, items) ->
            if (group != null) {
                val shown = LocalAppLanguage.current.renderer.text(group)
                Text(shown.uppercase(), translate = false, color = Diagram.Hint, fontSize = 10.sp, lineHeight = 14.sp,
                    letterSpacing = 1.4.sp, fontWeight = FontWeight.Medium,
                    modifier = Modifier.padding(start = 6.dp, end = 4.dp, top = 18.dp, bottom = 6.dp).semantics { heading() })
            } else Spacer(Modifier.height(10.dp))
            // See-through like the other settings cards, so the moving background shows softly behind.
            Column(Modifier.fillMaxWidth().clip(Diagram.StageShape).pageCardBackground(Diagram.StageShape)
                .border(1.dp, CameraColors.MenuBorder, Diagram.StageShape)) {
                items.forEachIndexed { index, topic ->
                    TopicRow(topic, topic.title == selected, divider = index > 0) { onOpen(topic.title) }
                }
            }
        }
        footer?.invoke(this)
    }
}

@Composable
private fun TopicRow(topic: SettingsTopic, selected: Boolean, divider: Boolean, onClick: () -> Unit) {
    Column {
        if (divider) Box(Modifier.fillMaxWidth().padding(start = 62.dp).height(1.dp).background(Diagram.Hairline))
        Row(Modifier.fillMaxWidth().heightIn(min = 64.dp)
            .then(if (selected) Modifier.border(1.dp, CameraColors.Accent, Diagram.StageShape) else Modifier)
            .clickable(role = Role.Button, onClick = onClick).testTag("Settings topic ${topic.title}")
            .padding(horizontal = 12.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
            Box(Modifier.size(38.dp).clip(Diagram.ControlShape).background(Diagram.Glass)
                .border(1.dp, Diagram.Border, Diagram.ControlShape), contentAlignment = Alignment.Center) {
                SettingsIcon(topic.symbol, Modifier.size(18.dp), if (selected) CameraColors.Accent else CameraColors.Muted)
            }
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(topic.title, color = if (selected) CameraColors.Accent else CameraColors.Text, fontSize = 14.5.sp,
                    lineHeight = 19.sp, fontWeight = FontWeight.Medium)
                topic.summary?.takeIf { it.isNotBlank() }?.let {
                    Text(it, translate = false, color = CameraColors.Accent, fontSize = 11.5.sp, lineHeight = 15.sp,
                        fontFamily = Diagram.Mono)
                }
            }
            SettingsIcon(SettingsSymbol.Back, Modifier.size(14.dp).graphicsLayer { rotationZ = 180f }, Diagram.Hint)
        }
    }
}

@Composable
private fun TopicDetail(topic: SettingsTopic, showBack: Boolean, onBack: () -> Unit) {
    val scroll = rememberScrollState()
    CompositionLocalProvider(LocalSettingsTopic provides SettingsTopicMark(topic.title, hidden = false)) {
        DiagramPage(scroll, Modifier.testTag("Settings topic page")) {
            Row(Modifier.fillMaxWidth().padding(start = 2.dp, end = 4.dp, top = 6.dp, bottom = 4.dp),
                verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                if (showBack) DiagramButton("Back", Modifier.testTag("Back to settings topics"), symbol = SettingsSymbol.Back, onClick = onBack)
                Text(topic.title, color = CameraColors.Text, fontSize = 18.sp, lineHeight = 24.sp, fontWeight = FontWeight.SemiBold,
                    modifier = Modifier.weight(1f).semantics { heading() })
            }
            topic.content(this, scroll)
        }
    }
}
