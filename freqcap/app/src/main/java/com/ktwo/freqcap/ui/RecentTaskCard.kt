package com.ktwo.freqcap.ui

import android.app.Activity
import android.app.ActivityManager
import android.content.Intent
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

/** Changes the current task's visibility without finishing the activity or touching its services. */
internal object RecentTaskCard {
    private val gate = Mutex()

    suspend fun apply(activity: Activity, hidden: Boolean): Boolean = gate.withLock {
        withContext(Dispatchers.IO) {
            try {
                val id = activity.taskId
                if (id < 0) return@withContext false
                val manager = activity.getSystemService(ActivityManager::class.java) ?: return@withContext false
                for (task in manager.appTasks) {
                    val info = try { task.taskInfo } catch (_: RuntimeException) { continue }
                    if (info?.taskId != id) continue
                    if (isHidden(info) != hidden) task.setExcludeFromRecents(hidden)
                    val updated = task.taskInfo
                    return@withContext updated?.taskId == id && isHidden(updated) == hidden
                }
                false
            } catch (_: RuntimeException) {
                false // A task may disappear while the Activity is being recreated.
            }
        }
    }

    private fun isHidden(info: ActivityManager.RecentTaskInfo): Boolean =
        (info.baseIntent.flags and Intent.FLAG_ACTIVITY_EXCLUDE_FROM_RECENTS) != 0
}
