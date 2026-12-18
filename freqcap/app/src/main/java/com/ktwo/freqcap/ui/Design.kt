package com.ktwo.freqcap.ui

import com.kyant.backdrop.drawBackdrop
import com.kyant.shapes.Capsule
import com.kyant.backdrop.effects.blur
import com.kyant.backdrop.effects.lens
import com.kyant.backdrop.effects.vibrancy
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.animation.core.animateFloat
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.graphics.drawscope.translate
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlin.math.roundToInt
import top.yukonga.miuix.kmp.basic.Card
import top.yukonga.miuix.kmp.basic.Icon
import top.yukonga.miuix.kmp.basic.Slider
import top.yukonga.miuix.kmp.basic.SmallTitle
import top.yukonga.miuix.kmp.basic.Switch
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.basic.TextButton
import top.yukonga.miuix.kmp.basic.TextField
import top.yukonga.miuix.kmp.theme.MiuixTheme

/** 内容层：AppShell 把页面录进 Kyant LayerBackdrop，玻璃面板从中采样做 blur/lens。 */
val LocalLayerBackdrop = androidx.compose.runtime.compositionLocalOf<com.kyant.backdrop.backdrops.LayerBackdrop?> { null }

/** 设计令牌：与 WebUI 对齐的尺寸。 */
object Tok {
    val PagePad = 20.dp
    val CardRadius = 20.dp
    val CardInner = 20.dp
    val CardGap = 16.dp
    val Green = Color(0xFF07C160)
    val Amber = Color(0xFFE8A33D)
    val Red = Color(0xFFE94634)
    val GradientStart = Color(0xFF2563EB)
    val GradientEnd = Color(0xFF7C3AED)

    // ── 液态玻璃 ─────────────────────────────────────────────────────────
    /** 卡片玻璃底色不透明度（浅色下越低越透）。 */
    const val GlassCardAlpha = 0.86f

    /** 悬浮底栏玻璃不透明度。 */
    const val GlassBarAlpha = 0.88f
}

/** 真·模糊：Android 12(S, API 31) 起可用 RenderEffect，低版本自动退化为不模糊。 */
fun Modifier.softBlur(radius: Dp): Modifier =
    if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.S) {
        this.blur(radius, edgeTreatment = androidx.compose.ui.draw.BlurredEdgeTreatment.Unbounded)
    } else {
        this
    }

/**
 * 液态玻璃容器：半透明层 + 镜面渐变描边 + 外阴影 + 顶缘高光。
 * [sweep] 为 0~1 的高光扫掠位置（null 表示静态，不扫掠）。
 */
@Composable
fun GlassSurface(
    modifier: Modifier = Modifier,
    shape: Shape = RoundedCornerShape(Tok.CardRadius),
    alpha: Float = if (com.ktwo.freqcap.ui.AppSettings.glassOn) Tok.GlassCardAlpha else 1f,
    elevation: Dp = 10.dp,
    sweep: Float? = null,
    content: @Composable BoxScope.() -> Unit,
) {
    val scheme = MiuixTheme.colorScheme
    val isLight = scheme.background.luminance() > 0.5f
    val base = scheme.surfaceContainer
    val topAlpha = (alpha + 0.10f).coerceAtMost(1f)
    Box(
        modifier = modifier
            .shadow(elevation, shape, clip = false, ambientColor = Color.Black.copy(alpha = 0.10f), spotColor = Color.Black.copy(alpha = 0.12f))
            .clip(shape)
            .background(
                Brush.linearGradient(
                    colors = listOf(
                        base.copy(alpha = topAlpha),
                        base.copy(alpha = (alpha - 0.08f).coerceAtLeast(0.25f)),
                    )
                )
            )
            .border(
                width = 1.dp,
                brush = Brush.linearGradient(
                    colors = listOf(
                        Color.White.copy(alpha = if (isLight) 0.85f else 0.28f),
                        Color.White.copy(alpha = if (isLight) 0.25f else 0.06f),
                        Color.White.copy(alpha = if (isLight) 0.55f else 0.14f),
                    )
                ),
                shape = shape,
            ),
    ) {
        // 顶缘高光（玻璃厚度感）
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(1.dp)
                .align(Alignment.TopCenter)
                .background(
                    Brush.horizontalGradient(
                        listOf(
                            Color.White.copy(alpha = 0f),
                            Color.White.copy(alpha = if (isLight) 0.75f else 0.25f),
                            Color.White.copy(alpha = 0f),
                        )
                    )
                )
        )
        if (sweep != null && com.ktwo.freqcap.ui.AppSettings.glassOn) {
            // 液态高光扫掠
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(1.2.dp)
                    .align(Alignment.TopCenter)
                    .background(
                        Brush.horizontalGradient(
                            listOf(
                                Color.White.copy(alpha = 0f),
                                Color.White.copy(alpha = 0.9f),
                                Color.White.copy(alpha = 0f),
                            ),
                            startX = -600f + sweep * 2400f,
                            endX = 600f + sweep * 2400f,
                        )
                    )
            )
        }
        content()
    }
}

/** 背景氛围层：三团模糊光斑，给玻璃层提供可透出的内容（低版本自动降级为不模糊）。 */
@Composable
fun GlassBackground() {
    val scheme = MiuixTheme.colorScheme
    val custom = com.ktwo.freqcap.ui.BackgroundImage.bitmap
    Box(modifier = Modifier.fillMaxSize().background(scheme.background)) {
        if (custom != null) {
            // 自定义背景图：整屏裁切绘制，玻璃可直接折射图中的色彩
            androidx.compose.foundation.Image(
                bitmap = custom,
                contentDescription = null,
                contentScale = androidx.compose.ui.layout.ContentScale.Crop,
                modifier = Modifier.fillMaxSize(),
            )
            // 轻微压暗/提亮，保证卡片文字可读（光斑已移除）
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .background(scheme.background.copy(alpha = if (scheme.background.luminance() > 0.5f) 0.18f else 0.30f))
            )
        }
    }
}

enum class BadgeKind { OK, WARN, MUTED }

/** 顶栏：大标题 + 状态徽标 + 版本号。 */
@Composable
fun PageHeader(badge: String, kind: BadgeKind, version: String) {
    Column(modifier = Modifier.fillMaxWidth().padding(top = 18.dp, bottom = 14.dp)) {
        Text(
            text = androidx.compose.ui.res.stringResource(com.ktwo.freqcap.R.string.app_name),
            fontSize = 34.sp,
            fontWeight = FontWeight.Bold,
            color = MiuixTheme.colorScheme.onBackground,
        )
        Spacer(Modifier.height(10.dp))
        Row(verticalAlignment = Alignment.CenterVertically) {
            StatusBadge(badge, kind)
            Spacer(Modifier.width(12.dp))
            Text(
                text = version,
                fontSize = 14.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
            )
        }
    }
}

@Composable
fun StatusBadge(text: String, kind: BadgeKind) {
    val dot = when (kind) {
        BadgeKind.OK -> Tok.Green
        BadgeKind.WARN -> Tok.Amber
        BadgeKind.MUTED -> MiuixTheme.colorScheme.onSurfaceContainerVariant
    }
    val bg = when (kind) {
        BadgeKind.OK -> Tok.Green.copy(alpha = 0.14f)
        BadgeKind.WARN -> Tok.Amber.copy(alpha = 0.16f)
        BadgeKind.MUTED -> MiuixTheme.colorScheme.surfaceContainerHigh
    }
    val fg = when (kind) {
        BadgeKind.OK -> Tok.Green
        BadgeKind.WARN -> Color(0xFFB8730E)
        BadgeKind.MUTED -> MiuixTheme.colorScheme.onSurfaceContainerVariant
    }
    Row(
        modifier = Modifier
            .clip(RoundedCornerShape(30.dp))
            .background(bg)
            .padding(horizontal = 14.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Box(Modifier.size(8.dp).clip(CircleShape).background(dot))
        Spacer(Modifier.width(6.dp))
        Text(text = text, fontSize = 13.sp, fontWeight = FontWeight.Medium, color = fg)
    }
}

/** 小标签（卡片右上角）。 */
@Composable
fun Tag(text: String, fg: Color, bg: Color) {
    Text(
        text = text,
        fontSize = 12.sp,
        fontWeight = FontWeight.Medium,
        color = fg,
        modifier = Modifier
            .clip(RoundedCornerShape(30.dp))
            .background(bg)
            .padding(horizontal = 12.dp, vertical = 4.dp),
    )
}

@Composable
fun SectionTitle(text: String) = SmallTitle(text = text)

/** 卡片容器：标题（可选图标）+ 右上角动作 + 内容。 */
@Composable
fun SettingCard(
    title: String? = null,
    icon: ImageVector? = null,
    trailing: @Composable (() -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth().padding(bottom = Tok.CardGap)) {
        val backdrop = com.ktwo.freqcap.ui.LocalLayerBackdrop.current
        if (com.ktwo.freqcap.ui.AppSettings.glassOn && backdrop != null) {
            // 真液态玻璃：从 LayerBackdrop 采样，提亮 + 模糊（卡片多，不上 lens shader 省 GPU）
            androidx.compose.foundation.layout.Box(
                modifier = Modifier
                    .fillMaxWidth()
                    // Catalog ScrollContainerContent 同款：RoundedRectangle(32) + vibrancy + lens(16,32)，
                    // 保留默认高光（边缘 specular）与外阴影 —— 这就是「Catalog 卡片边框」
                    .drawBackdrop(
                        backdrop = backdrop,
                        shape = { com.kyant.shapes.RoundedRectangle(Tok.CardRadius) },
                        effects = {
                            vibrancy()
                            lens(16f.dp.toPx(), 32f.dp.toPx())
                        },
                        onDrawSurface = {
                            drawRect(Color(0xFFFAFAFA).copy(alpha = 0.08f))
                        },
                    )
            ) {
                Column(modifier = Modifier.fillMaxWidth().padding(Tok.CardInner)) {
                    if (title != null) {
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            if (icon != null) {
                                Icon(
                                    imageVector = icon,
                                    contentDescription = null,
                                    tint = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
                                    modifier = Modifier.size(18.dp),
                                )
                                Spacer(Modifier.width(8.dp))
                            }
                            Text(
                                text = title,
                                fontSize = 17.sp,
                                fontWeight = FontWeight.SemiBold,
                                color = MiuixTheme.colorScheme.onSurfaceContainer,
                                modifier = Modifier.weight(1f),
                            )
                            trailing?.invoke()
                        }
                        Spacer(Modifier.height(12.dp))
                    }
                    content()
                }
            }
        } else {
        GlassSurface(
            shape = RoundedCornerShape(Tok.CardRadius),
            alpha = Tok.GlassCardAlpha,
            elevation = 8.dp,
            modifier = Modifier.fillMaxWidth(),
        ) {
            Column(modifier = Modifier.fillMaxWidth().padding(Tok.CardInner)) {
            if (title != null) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    if (icon != null) {
                        Icon(
                            imageVector = icon,
                            contentDescription = null,
                            tint = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
                            modifier = Modifier.size(18.dp),
                        )
                        Spacer(Modifier.width(8.dp))
                    }
                    Text(
                        text = title,
                        fontSize = 17.sp,
                        fontWeight = FontWeight.SemiBold,
                        color = MiuixTheme.colorScheme.onSurfaceContainer,
                        modifier = Modifier.weight(1f),
                    )
                    trailing?.invoke()
                }
                Spacer(Modifier.height(12.dp))
            }
            content()
            }
        }
        }
    }
}

@Composable
fun CardDesc(text: String) {
    Text(
        text = text,
        fontSize = 13.sp,
        lineHeight = 22.sp,
        color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
    )
}

@Composable
fun HintText(text: String) {
    Text(
        text = text,
        fontSize = 12.sp,
        lineHeight = 18.sp,
        color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
    )
}

@Composable
fun FieldLabel(text: String, modifier: Modifier = Modifier) {
    Text(
        text = text,
        fontSize = 15.sp,
        fontWeight = FontWeight.Medium,
        color = MiuixTheme.colorScheme.onSurfaceContainer,
        modifier = modifier,
    )
}

@Composable
fun FreqTag(text: String) {
    if (text.isEmpty()) return
    Text(
        text = text,
        fontSize = 12.sp,
        color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
        modifier = Modifier
            .padding(start = 8.dp)
            .clip(RoundedCornerShape(30.dp))
            .border(1.dp, MiuixTheme.colorScheme.outline, RoundedCornerShape(30.dp))
            .padding(horizontal = 10.dp, vertical = 2.dp),
    )
}

/** 百分比滑杆字段：标签 + 频率胶囊 + 右侧百分比 + 滑杆 + 提示。 */
@Composable
fun PctSliderField(
    label: String,
    value: Int,
    range: IntRange,
    freqTag: String? = null,
    hint: String? = null,
    onValueChange: (Int) -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth().padding(bottom = 14.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            FieldLabel(label)
            if (freqTag != null) FreqTag(freqTag)
            Spacer(Modifier.weight(1f))
            Text(
                text = "$value %",
                fontSize = 14.sp,
                fontWeight = FontWeight.SemiBold,
                color = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
            )
        }
        Spacer(Modifier.height(2.dp))
        val bd = com.ktwo.freqcap.ui.LocalLayerBackdrop.current
        if (com.ktwo.freqcap.ui.AppSettings.glassOn && bd != null) {
            com.kyant.backdrop.catalog.components.LiquidSlider(
                value = { value.toFloat() },
                onValueChange = { onValueChange(it.roundToInt()) },
                valueRange = range.first.toFloat()..range.last.toFloat(),
                visibilityThreshold = 0.5f,
                backdrop = bd,
                modifier = Modifier.fillMaxWidth().padding(horizontal = 4.dp),
            )
        } else {
            Slider(
                value = value.toFloat(),
                onValueChange = { onValueChange(it.roundToInt()) },
                valueRange = range.first.toFloat()..range.last.toFloat(),
                steps = (range.last - range.first - 1).coerceAtLeast(0),
                modifier = Modifier.fillMaxWidth(),
            )
        }
        if (hint != null) HintText(hint)
    }
}

/** 开关行：标签 + 说明 + 右侧开关。 */
@Composable
fun SwitchField(
    label: String,
    checked: Boolean,
    summary: String? = null,
    enabled: Boolean = true,
    onCheckedChange: (Boolean) -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth().padding(bottom = 12.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            FieldLabel(label, Modifier.weight(1f))
            val bd = com.ktwo.freqcap.ui.LocalLayerBackdrop.current
            if (enabled && com.ktwo.freqcap.ui.AppSettings.glassOn && bd != null) {
                com.kyant.backdrop.catalog.components.LiquidToggle(
                    selected = { checked },
                    onSelect = onCheckedChange,
                    backdrop = bd,
                )
            } else {
                Switch(checked = checked, onCheckedChange = onCheckedChange, enabled = enabled)
            }
        }
        if (summary != null) HintText(summary)
    }
}

/**
 * 设置页开关行：统一使用 Catalog 的 LiquidToggle。
 * 没有玻璃背景时退回 Miuix Switch，保证低端设备也能用。
 */
@Composable
fun GlassSwitchRow(
    title: String,
    summary: String? = null,
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(12.dp))
            .padding(vertical = 10.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = title,
                    fontSize = 15.sp,
                    color = MiuixTheme.colorScheme.onSurfaceContainer,
                )
                if (summary != null) {
                    Text(
                        text = summary,
                        fontSize = 12.sp,
                        lineHeight = 17.sp,
                        color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                        modifier = Modifier.padding(top = 3.dp),
                    )
                }
            }
            Spacer(Modifier.width(12.dp))
            val bd = com.ktwo.freqcap.ui.LocalLayerBackdrop.current
            if (bd != null) {
                com.kyant.backdrop.catalog.components.LiquidToggle(
                    selected = { checked },
                    onSelect = onCheckedChange,
                    backdrop = bd,
                )
            } else {
                Switch(checked = checked, onCheckedChange = onCheckedChange)
            }
        }
    }
}

/** 数字输入：标签一行，居中数字框一行。 */
@Composable
fun NumberField(
    label: String,
    value: String,
    unit: String,
    summary: String? = null,
    onValueChange: (String) -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth().padding(bottom = 18.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            FieldLabel(label, Modifier.weight(1f))
            Text(
                text = unit,
                fontSize = 13.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
            )
        }
        Spacer(Modifier.height(8.dp))
        TextField(
            value = value,
            onValueChange = onValueChange,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
            singleLine = true,
            modifier = Modifier.fillMaxWidth(),
        )
        if (summary != null) {
            Spacer(Modifier.height(6.dp))
            HintText(summary)
        }
    }
}

/** 文本输入：标签一行 + 全宽输入框。 */
@Composable
fun InputField(
    label: String,
    value: String,
    summary: String? = null,
    onValueChange: (String) -> Unit,
) {
    Column(modifier = Modifier.fillMaxWidth().padding(bottom = 16.dp)) {
        FieldLabel(label)
        Spacer(Modifier.height(8.dp))
        TextField(
            value = value,
            onValueChange = onValueChange,
            singleLine = true,
            modifier = Modifier.fillMaxWidth(),
        )
        if (summary != null) {
            Spacer(Modifier.height(6.dp))
            HintText(summary)
        }
    }
}

/** 分段选择：胶囊槽 + 选中白底。 */
@Composable
fun SegRow(options: List<String>, selected: Int, modifier: Modifier = Modifier, onSelect: (Int) -> Unit) {
    Row(
        modifier = modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(30.dp))
            .background(MiuixTheme.colorScheme.surfaceContainerHigh)
            .padding(3.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        options.forEachIndexed { index, text ->
            val active = index == selected
            Box(
                modifier = Modifier
                    .weight(1f)
                    .clip(RoundedCornerShape(20.dp))
                    .background(if (active) MiuixTheme.colorScheme.surfaceContainer else Color.Transparent)
                    .clickable { onSelect(index) }
                    .padding(vertical = 8.dp, horizontal = 4.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = text,
                    fontSize = 13.sp,
                    fontWeight = if (active) FontWeight.SemiBold else FontWeight.Normal,
                    color = if (active) MiuixTheme.colorScheme.onSurfaceContainer
                    else MiuixTheme.colorScheme.onSurfaceContainerVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    textAlign = TextAlign.Center,
                )
            }
        }
    }
}

/** 可折叠卡片头：标题 + 可选标签 + 右侧自定义内容 + 展开/收起。 */
@Composable
fun CollapsibleHeader(
    title: String,
    expanded: Boolean,
    onToggle: () -> Unit,
    enabledTag: String? = null,
    extra: @Composable (RowScope.() -> Unit)? = null,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(12.dp))
            .clickable { onToggle() }
            .padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = title,
            fontSize = 17.sp,
            fontWeight = FontWeight.SemiBold,
            color = MiuixTheme.colorScheme.onSurfaceContainer,
        )
        if (enabledTag != null) {
            Spacer(Modifier.width(8.dp))
            Tag(enabledTag, Tok.Green, Tok.Green.copy(alpha = 0.14f))
        }
        Spacer(Modifier.weight(1f))
        extra?.invoke(this)
        if (extra != null) Spacer(Modifier.width(8.dp))
        Text(
            text = if (expanded) "收起" else "展开",
            fontSize = 12.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
        )
    }
}

@Composable
fun PrimaryBtn(
    text: String,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    onClick: () -> Unit,
) {
    val bd = com.ktwo.freqcap.ui.LocalLayerBackdrop.current
    if (com.ktwo.freqcap.ui.AppSettings.glassOn && bd != null && enabled) {
        // Catalog LiquidButton：自身带液态玻璃 + 按压形变
        val accent = com.ktwo.freqcap.ui.AppSettings.accentForTheme()
        com.kyant.backdrop.catalog.components.LiquidButton(
            onClick = onClick,
            backdrop = bd,
            tint = accent.copy(alpha = 0.34f),
            modifier = modifier,
        ) {
            Text(
                text = text,
                fontSize = 15.sp,
                fontWeight = FontWeight.SemiBold,
                // 玻璃底是淡主色，文字用高对比的深色（浅色主题）/ 白（深色主题）
                color = if (MiuixTheme.colorScheme.background.luminance() > 0.5f) {
                    android.graphics.Color.parseColor("#0B1B33").let { androidx.compose.ui.graphics.Color(it) }
                } else {
                    androidx.compose.ui.graphics.Color.White
                },
            )
        }
    } else {
        MiuixButton(text, modifier, enabled, onClick)
    }
}

@Composable
fun SecondaryBtn(
    text: String,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    onClick: () -> Unit,
) {
    MiuixTextButton(text, modifier, enabled, onClick)
}

@Composable
private fun MiuixButton(text: String, modifier: Modifier, enabled: Boolean, onClick: () -> Unit) {
    top.yukonga.miuix.kmp.basic.Button(
        onClick = onClick,
        enabled = enabled,
        cornerRadius = 30.dp,
        minHeight = 44.dp,
        colors = top.yukonga.miuix.kmp.basic.ButtonDefaults.buttonColorsPrimary(),
        modifier = modifier,
    ) {
        Text(text = text, fontSize = 15.sp, fontWeight = FontWeight.Medium, color = Color.White)
    }
}

@Composable
private fun MiuixTextButton(text: String, modifier: Modifier, enabled: Boolean, onClick: () -> Unit) {
    TextButton(
        text = text,
        onClick = onClick,
        enabled = enabled,
        cornerRadius = 30.dp,
        minHeight = 44.dp,
        modifier = modifier,
    )
}

/** 小胶囊按钮（卡片右上角）。 */
@Composable
fun SmallButton(text: String, enabled: Boolean = true, onClick: () -> Unit) {
    TextButton(
        text = text,
        onClick = onClick,
        enabled = enabled,
        cornerRadius = 30.dp,
        minHeight = 32.dp,
        minWidth = 0.dp,
        insideMargin = PaddingValues(horizontal = 14.dp, vertical = 6.dp),
        modifier = Modifier.widthIn(min = 76.dp),
    )
}

/** 空状态：多行居中文本。 */
@Composable
fun EmptyState(lines: List<String>) {
    Column(
        modifier = Modifier.fillMaxWidth().padding(vertical = 26.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        for (l in lines) {
            Text(
                text = l,
                fontSize = 14.sp,
                lineHeight = 26.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
                textAlign = TextAlign.Center,
            )
        }
    }
}

/** 键值行（关于页）。 */
@Composable
fun KeyValueRow(label: String, value: String) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .padding(vertical = 10.dp),
        verticalAlignment = Alignment.Top,
    ) {
        Text(
            text = label,
            fontSize = 14.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainer,
            modifier = Modifier.width(84.dp),
        )
        Text(
            text = value,
            fontSize = 14.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
            textAlign = TextAlign.End,
            modifier = Modifier.weight(1f),
        )
    }
}

/** 等宽文本块（日志 / 诊断）。 */
@Composable
fun MonoBox(text: String, maxHeight: Int = 260, modifier: Modifier = Modifier) {
    val scrollState = rememberScrollState()
    LaunchedEffect(text) {
        // 日志刷新后自动滚到底部（与 WebUI 行为一致）
        runCatching { scrollState.scrollTo(scrollState.maxValue) }
    }
    Box(
        modifier = modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(14.dp))
            .background(MiuixTheme.colorScheme.surfaceContainerHigh)
            .heightIn(max = maxHeight.dp)
            .verticalScroll(scrollState)
            .padding(horizontal = 14.dp, vertical = 12.dp),
    ) {
        Text(
            text = text,
            fontFamily = FontFamily.Monospace,
            fontSize = 11.5.sp,
            lineHeight = 19.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainer,
        )
    }
}

/** 渐变图标块。 */
@Composable
fun GradientIconBox(size: Int, radius: Int, icon: ImageVector? = null, letter: String? = null) {
    Box(
        modifier = Modifier
            .size(size.dp)
            .clip(RoundedCornerShape(radius.dp))
            .background(Brush.linearGradient(listOf(Tok.GradientStart, Tok.GradientEnd))),
        contentAlignment = Alignment.Center,
    ) {
        if (icon != null) {
            Icon(
                imageVector = icon,
                contentDescription = null,
                tint = Color.White,
                modifier = Modifier.size((size * 0.45).dp),
            )
        } else if (letter != null) {
            Text(text = letter, fontSize = (size * 0.42).sp, fontWeight = FontWeight.Bold, color = Color.White)
        }
    }
}

/** 未保存计数胶囊。 */
@Composable
fun DirtyChip(count: Int) {
    if (count <= 0) return
    Text(
        text = "$count 项未保存",
        fontSize = 11.sp,
        fontWeight = FontWeight.Medium,
        color = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
        modifier = Modifier
            .clip(RoundedCornerShape(30.dp))
            .background(com.ktwo.freqcap.ui.AppSettings.accentForTheme().copy(alpha = 0.14f))
            .padding(horizontal = 10.dp, vertical = 3.dp),
    )
}

/** 页面骨架：纵向滚动 + 顶栏（标题 / 状态徽标 / 版本号）+ 底部为浮动导航预留空间。 */
@Composable
fun ScreenColumn(vm: com.ktwo.freqcap.ui.AppVm, content: @Composable ColumnScope.() -> Unit) {
    val telemetry by vm.telemetry.collectAsStateWithLifecycle()
    val prop by vm.prop.collectAsStateWithLifecycle()
    Column(
        modifier = Modifier
            .fillMaxSize()
            .statusBarsPadding()
            .imePadding()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = Tok.PagePad)
            .padding(bottom = 132.dp),
    ) {
        PageHeader(
            badge = com.ktwo.freqcap.util.Fmt.badgeText(telemetry),
            kind = badgeKind(telemetry),
            version = "版本 " + com.ktwo.freqcap.util.Fmt.versionText(prop.version),
        )
        content()
    }
}

fun badgeKind(sample: com.ktwo.freqcap.data.TelemetrySnapshot): BadgeKind = when {
    sample.freshness == com.ktwo.freqcap.data.Freshness.Stale || sample.liveStatus?.paused == true -> BadgeKind.WARN
    sample.statusOk -> BadgeKind.OK
    else -> BadgeKind.MUTED
}

@Composable
fun FooterText(text: String) {
    Box(modifier = Modifier.fillMaxWidth().padding(top = 8.dp), contentAlignment = Alignment.Center) {
        Text(
            text = text,
            fontSize = 12.sp,
            lineHeight = 22.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainerHigh,
            textAlign = TextAlign.Center,
        )
    }
}

@Composable
fun RowGap(w: Int) = Spacer(Modifier.width(w.dp))

@Composable
fun ColGap(h: Int) = Spacer(Modifier.height(h.dp))

@Composable
fun WeightedRow(content: @Composable RowScope.() -> Unit) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.spacedBy(10.dp),
        verticalAlignment = Alignment.CenterVertically,
        content = content,
    )
}

/** 确认弹窗（替代 WebUI 的原生 confirm）。 */
@Composable
fun ConfirmDialog(
    show: Boolean,
    text: String,
    confirmText: String = "确定",
    dismissText: String = "取消",
    onConfirm: () -> Unit,
    onDismiss: () -> Unit,
) {
    if (!show) return
    androidx.compose.ui.window.Dialog(onDismissRequest = onDismiss) {
        GlassSurface(
            shape = RoundedCornerShape(24.dp),
            alpha = 0.86f,
            elevation = 24.dp,
            modifier = Modifier.fillMaxWidth(),
        ) {
        Column(
            modifier = Modifier.fillMaxWidth().padding(20.dp),
        ) {
            Text(
                text = text,
                fontSize = 15.sp,
                lineHeight = 24.sp,
                color = MiuixTheme.colorScheme.onSurfaceContainer,
            )
            Spacer(Modifier.height(18.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                SecondaryBtn(text = dismissText, modifier = Modifier.weight(1f), onClick = onDismiss)
                PrimaryBtn(text = confirmText, modifier = Modifier.weight(1f), onClick = onConfirm)
            }
        }
        }
    }
}

/** 单选列表弹窗（下拉选择用）。 */
@Composable
fun ChoiceDialog(
    show: Boolean,
    title: String,
    options: List<String>,
    selected: Int,
    onPick: (Int) -> Unit,
    onDismiss: () -> Unit,
) {
    if (!show) return
    androidx.compose.ui.window.Dialog(onDismissRequest = onDismiss) {
        GlassSurface(
            shape = RoundedCornerShape(24.dp),
            alpha = 0.88f,
            elevation = 24.dp,
            modifier = Modifier.fillMaxWidth(),
        ) {
        Column(
            modifier = Modifier.fillMaxWidth().padding(vertical = 18.dp, horizontal = 16.dp),
        ) {
            Text(
                text = title,
                fontSize = 15.sp,
                fontWeight = FontWeight.SemiBold,
                color = MiuixTheme.colorScheme.onSurfaceContainer,
                modifier = Modifier.padding(bottom = 8.dp),
            )
            Column(modifier = Modifier.heightIn(max = 340.dp).verticalScroll(rememberScrollState())) {
                options.forEachIndexed { i, opt ->
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(12.dp))
                            .clickable {
                                onPick(i)
                                onDismiss()
                            }
                            .padding(vertical = 12.dp, horizontal = 8.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            text = opt,
                            fontSize = 15.sp,
                            color = MiuixTheme.colorScheme.onSurfaceContainer,
                            modifier = Modifier.weight(1f),
                        )
                        if (i == selected) {
                            Icon(
                                imageVector = Icons.Check,
                                contentDescription = null,
                                tint = com.ktwo.freqcap.ui.AppSettings.accentForTheme(),
                                modifier = Modifier.size(18.dp),
                            )
                        }
                    }
                }
            }
        }
        }
    }
}

/** 可点击的选择字段（下拉外观）。 */
@Composable
fun SelectField(text: String, onClick: () -> Unit) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(30.dp))
            .background(MiuixTheme.colorScheme.surfaceContainerHigh)
            .clickable { onClick() }
            .padding(horizontal = 18.dp, vertical = 14.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = text,
            fontSize = 15.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainer,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
            modifier = Modifier.weight(1f),
        )
        Text(text = "▾", fontSize = 13.sp, color = MiuixTheme.colorScheme.onSurfaceContainerVariant)
    }
}
