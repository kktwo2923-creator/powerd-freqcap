package com.ktwo.freqcap.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.kyant.backdrop.drawBackdrop
import com.kyant.backdrop.effects.lens
import com.kyant.backdrop.effects.vibrancy
import com.kyant.shapes.RoundedRectangle
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.theme.MiuixTheme

/**
 * Catalog 风格液态玻璃弹窗。
 *
 * 玻璃参数与 Catalog 的 ScrollContainerContent 一致：
 * RoundedRectangle(32) + vibrancy() + lens(16, 32)，
 * 保留默认高光（边缘 specular）与外阴影。
 */
@Composable
fun GlassDialog(
    title: String,
    onDismiss: () -> Unit,
    modifier: Modifier = Modifier,
    shapeRadius: androidx.compose.ui.unit.Dp = 32.dp,
    content: @Composable androidx.compose.foundation.layout.ColumnScope.() -> Unit,
) {
    val backdrop = LocalLayerBackdrop.current
    val glassOn = AppSettings.glassOn && backdrop != null

    Dialog(
        onDismissRequest = onDismiss,
        properties = DialogProperties(usePlatformDefaultWidth = false),
    ) {
        val panel = @Composable { inner: @Composable androidx.compose.foundation.layout.ColumnScope.() -> Unit ->
            if (glassOn && backdrop != null) {
                Box(
                    modifier = modifier
                        .fillMaxWidth()
                        .drawBackdrop(
                            backdrop = backdrop,
                            shape = { RoundedRectangle(shapeRadius) },
                            effects = {
                                vibrancy()
                                lens(16f.dp.toPx(), 32f.dp.toPx())
                            },
                            onDrawSurface = {
                                drawRect(Color(0xFFFAFAFA).copy(alpha = 0.08f))
                            },
                        )
                ) {
                    Column(modifier = Modifier.fillMaxWidth().padding(24.dp)) {
                        Text(
                            text = title,
                            fontSize = 19.sp,
                            fontWeight = FontWeight.SemiBold,
                            color = MiuixTheme.colorScheme.onSurface,
                        )
                        Spacer8()
                        inner()
                    }
                }
            } else {
                Column(
                    modifier = modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShapeCompat(shapeRadius))
                        .background(MiuixTheme.colorScheme.surfaceContainer)
                        .padding(24.dp)
                ) {
                    Text(
                        text = title,
                        fontSize = 19.sp,
                        fontWeight = FontWeight.SemiBold,
                        color = MiuixTheme.colorScheme.onSurface,
                    )
                    Spacer8()
                    inner()
                }
            }
        }

        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 24.dp),
            verticalArrangement = Arrangement.Center,
        ) {
            panel {
                content()
            }
        }
    }
}

@Composable
private fun Spacer8() {
    Box(modifier = Modifier.height(8.dp))
}

/** 单选项行：标题 + 选中勾。 */
@Composable
fun GlassOptionRow(
    text: String,
    selected: Boolean,
    onClick: () -> Unit,
    danger: Boolean = false,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShapeCompat(14.dp))
            .clickable { onClick() }
            .padding(vertical = 14.dp, horizontal = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = text,
            fontSize = 15.sp,
            color = if (danger) Color(0xFFE94634) else MiuixTheme.colorScheme.onSurface,
            modifier = Modifier.weight(1f),
        )
        if (selected) {
            Text(
                text = "✓",
                fontSize = 16.sp,
                fontWeight = FontWeight.Bold,
                color = AppSettings.accentForTheme(),
            )
        }
    }
}

/** 弹窗内的操作按钮行（纯文本动作）。 */
@Composable
fun GlassActionRow(
    text: String,
    onClick: () -> Unit,
    danger: Boolean = false,
) {
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShapeCompat(14.dp))
            .clickable { onClick() }
            .padding(vertical = 14.dp, horizontal = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = text,
            fontSize = 15.sp,
            color = if (danger) Color(0xFFE94634) else AppSettings.accentForTheme(),
        )
    }
}

/** 弹窗底部说明文字。 */
@Composable
fun GlassDialogHint(text: String) {
    Text(
        text = text,
        fontSize = 12.sp,
        lineHeight = 18.sp,
        color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
        modifier = Modifier.padding(top = 6.dp),
    )
}

/** 主/次按钮行。 */
@Composable
fun GlassDialogButtons(
    confirmText: String = "确定",
    dismissText: String = "取消",
    onConfirm: () -> Unit,
    onDismiss: () -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth().padding(top = 16.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp, Alignment.End),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            text = dismissText,
            fontSize = 14.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainerVariant,
            modifier = Modifier
                .clip(RoundedCornerShapeCompat(24.dp))
                .clickable { onDismiss() }
                .padding(horizontal = 16.dp, vertical = 9.dp),
        )
        Text(
            text = confirmText,
            fontSize = 14.sp,
            fontWeight = FontWeight.SemiBold,
            color = AppSettings.accentForTheme(),
            modifier = Modifier
                .clip(RoundedCornerShapeCompat(24.dp))
                .clickable { onConfirm() }
                .padding(horizontal = 18.dp, vertical = 9.dp),
        )
    }
}

@Composable
private fun RoundedCornerShapeCompat(radius: androidx.compose.ui.unit.Dp) = RoundedCornerShape(radius)
