package com.kyant.backdrop.catalog.components

import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.PointerInputChange
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.consumePositionChange

/** Catalog Slider 的稳定拖动实现：在 Initial pass 抢占完整指针序列。 */
@Composable
internal fun Modifier.sliderDrag(
    enabled: Boolean = true,
    trackWidthPx: () -> Float,
    valueRange: ClosedFloatingPointRange<Float>,
    onValue: (Float) -> Unit,
    onDragStart: () -> Unit = {},
    onDragStop: () -> Unit = {},
): Modifier = pointerInput(enabled, valueRange) {
    if (!enabled) return@pointerInput

    awaitEachGesture {
        val down = awaitFirstDown(
            requireUnconsumed = false,
            pass = PointerEventPass.Initial,
        )
        val w = trackWidthPx().coerceAtLeast(1f)
        var dragging = false
        var last = down

        while (true) {
            val event = awaitPointerEvent(PointerEventPass.Initial)
            val change = event.changes.firstOrNull { it.id == down.id } ?: break
            last = change

            if (!change.pressed) break

            if (!dragging && change.position != down.position) {
                dragging = true
                onDragStart()
            }

            if (dragging) {
                change.consumePositionChange()
                val frac = (change.position.x / w).coerceIn(0f, 1f)
                onValue(valueRange.start + (valueRange.endInclusive - valueRange.start) * frac)
            }
        }

        if (!dragging) {
            val frac = (last.position.x / w).coerceIn(0f, 1f)
            onValue(valueRange.start + (valueRange.endInclusive - valueRange.start) * frac)
        } else {
            onDragStop()
        }
    }
}
