package com.ktwo.freqcap.ui

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.ktwo.freqcap.R
import kotlinx.coroutines.delay
import top.yukonga.miuix.kmp.basic.Text
import top.yukonga.miuix.kmp.basic.TextButton
import top.yukonga.miuix.kmp.theme.MiuixTheme

/**
 * 开屏页：公益图居中显示，屏幕两侧由模糊填充；
 * 右上角「跳过 (3s)」倒计时；结束后「由深入浅」淡出（内容 alpha 渐弱 + 背景暗场加深）。
 */
@Composable
fun SplashOverlay(onDismiss: () -> Unit) {
    val ctx = LocalContext.current
    val painter = painterResource(R.drawable.splash_ad)

    var visible by remember { mutableStateOf(true) }
    var countdown by remember { mutableIntStateOf(3) }

    LaunchedEffect(Unit) {
        // 3 秒倒计时（每秒一次），结束后自动淡出
        repeat(3) {
            delay(1000)
            countdown -= 1
        }
        visible = false
    }
    LaunchedEffect(visible) {
        if (!visible) {
            delay(650) // 与淡出动画等长，动画结束后真正移除
            onDismiss()
        }
    }

    // 由深入浅：可见 → 淡出（内容变淡 + 暗场加深）
    val fade by animateFloatAsState(
        targetValue = if (visible) 1f else 0f,
        animationSpec = tween(durationMillis = 600),
        label = "splashFade",
    )

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(Color.Black)
            .graphicsLayer { alpha = fade },
    ) {
        // 模糊填充：图片放大裁切 + 大半径模糊，填满两侧空白
        Image(
            painter = painter,
            contentDescription = null,
            contentScale = ContentScale.Crop,
            modifier = Modifier
                .fillMaxSize()
                .softBlur(28.dp)
                .graphicsLayer { alpha = 0.55f },
        )
        // 居中原图（比例不满屏时两侧即为上面的模糊填充）
        Image(
            painter = painter,
            contentDescription = null,
            contentScale = ContentScale.Fit,
            modifier = Modifier.fillMaxSize(),
        )
        // 暗场：淡出时逐渐加深（由深入浅的「深」）
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color.Black.copy(alpha = (1f - fade) * 0.45f)),
        )

        // 右上角跳过 (3s)
        TextButton(
            text = "跳过 (${countdown}s)",
            onClick = { visible = false },
            modifier = Modifier
                .align(Alignment.TopEnd)
                .padding(top = 48.dp, end = 20.dp),
        )

        // 底部署名（跟随 Miuix 文字色，深色模式可读）
        Text(
            text = "Ktwo",
            fontSize = 11.sp,
            color = MiuixTheme.colorScheme.onSurfaceContainerVariant.copy(alpha = 0.7f),
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .padding(bottom = 32.dp),
        )
    }
}
