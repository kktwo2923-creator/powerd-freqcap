package com.ktwo.freqcap.ui

import android.accessibilityservice.AccessibilityServiceInfo
import android.content.ComponentName
import android.content.Context
import android.provider.Settings
import android.view.accessibility.AccessibilityManager
import androidx.compose.runtime.Composable
import androidx.compose.runtime.State
import androidx.compose.runtime.produceState
import androidx.compose.ui.platform.LocalContext
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import com.ktwo.freqcap.data.ForegroundAssistLink
import com.ktwo.freqcap.service.ForegroundPublisherService
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext

private fun readForegroundAssist(context: Context): ForegroundAssistLink {
    val component = ComponentName(context, ForegroundPublisherService::class.java)
    // This list is Android's saved user choice, not the current list of live connections.
    val saved = runCatching {
        val resolver = context.contentResolver
        val services = Settings.Secure.getString(resolver, Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES)
        services?.split(':')?.any { ComponentName.unflattenFromString(it) == component }
    }.getOrNull()
    val bound = runCatching {
        context.getSystemService(AccessibilityManager::class.java)
            ?.getEnabledAccessibilityServiceList(AccessibilityServiceInfo.FEEDBACK_ALL_MASK)
            ?.any { item ->
                val info = item.resolveInfo.serviceInfo
                info.packageName == component.packageName && info.name == component.className
            }
    }.getOrNull()
    val enabled = saved ?: if (bound == true) true else null
    return ForegroundAssistLink(enabled, bound)
}

/** Read only while the relevant UI is visible; never starts/binds or changes Android settings. */
@Composable
internal fun foregroundAssistLink(): State<ForegroundAssistLink> {
    val context = LocalContext.current.applicationContext
    val owner = LocalLifecycleOwner.current
    return produceState(ForegroundAssistLink(null, null), owner, context) {
        owner.lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
            while (isActive) {
                value = withContext(Dispatchers.IO) { readForegroundAssist(context) }
                delay(2_000L)
            }
        }
    }
}
