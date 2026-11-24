package com.kyant.backdrop.catalog.components

import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import kotlin.math.abs

/**
 * 给 Catalog 组件补上「按住即可拖动」的连续手势。
 *
 * 背景：Catalog 的 LiquidSlider/LiquidToggle 原本只有 tap 与 DampedDragAnimation 的
 * press 反馈，长按拖不动（滑块位置不跟手）。这里在组件最外层加一层
 * detectDragGestures，把拖动位移换算成值/开关状态并直接写回，
 * 内部原有的 tap 逻辑保留（点击仍可用）。
 */
internal fun androidx.compose.ui.Modifier.dragValue(
    enabled: Boolean = true,
    onDrag: (dx: Float, width: Float) -> Unit,
    onTap: ((x: Float, width: Float) -> Unit)? = null,
) = this
    .then(
        if (onTap != null) {
            pointerInput(enabled) {
                detectTapGestures { pos ->
                    onTap(pos.x, size.width.toFloat().coerceAtLeast(1f))
                }
            }
        } else {
            Modifier
        }
    )
    .then(
        if (enabled) {
            pointerInput(enabled) {
                detectDragGestures(
                    onDragStart = { /* 位置更新由 onDrag 处理 */ },
                    onDragEnd = { },
                    onDragCancel = { },
                ) { change, dragAmount ->
                    change.consume()
                    onDrag(dragAmount.x, size.width.toFloat().coerceAtLeast(1f))
                }
            }
        } else {
            Modifier
        }
    )
