package com.ktwo.freqcap.service

import android.accessibilityservice.AccessibilityService
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Rect
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.util.AtomicFile
import android.util.Log
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityWindowInfo
import android.view.inputmethod.InputMethodManager
import java.io.File
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

/** Window events accelerate the daemon's own foreground detection; no root or shared storage. */
class ForegroundPublisherService : AccessibilityService() {
    private val main = Handler(Looper.getMainLooper())
    private val power by lazy { getSystemService(PowerManager::class.java) }
    private val topApp by lazy {
        AtomicFile(File(createDeviceProtectedStorageContext().filesDir, "topapp.txt"))
    }
    private var connected = false
    private var receiverRegistered = false
    private var nextSlowLog = 0L
    // These fields are only used by the shared query worker, never by event dispatch.
    private var imeSession = Long.MIN_VALUE
    private var imePackages = emptySet<String>()

    private val poller = ForegroundPoller(SystemClock::elapsedRealtime, object : ForegroundPoller.Timer {
        override fun arm(callback: Runnable, delayMs: Long) { main.postDelayed(callback, delayMs) }
        override fun cancel(callback: Runnable) { main.removeCallbacks(callback) }
    }, ::submit, ::publish, ::logSlowQuery)

    private val screenReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (!connected) return
            when (intent.action) {
                Intent.ACTION_SCREEN_OFF -> poller.stop()
                Intent.ACTION_SCREEN_ON -> restartSampling()
            }
        }
    }

    override fun onServiceConnected() {
        super.onServiceConnected()
        if (!receiverRegistered) {
            val filter = IntentFilter().apply {
                addAction(Intent.ACTION_SCREEN_OFF)
                addAction(Intent.ACTION_SCREEN_ON)
            }
            try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    registerReceiver(screenReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
                } else {
                    registerReceiver(screenReceiver, filter)
                }
                receiverRegistered = true
            } catch (error: RuntimeException) {
                // Some ROMs restrict dynamic receivers. The worker still checks isInteractive;
                // after it pauses, the next window event can wake the sampler.
                Log.w(TAG, "Screen observer unavailable; using window events and power checks", error)
            }
        }
        connected = true
        restartSampling()
    }

    private fun restartSampling() {
        poller.stop() // Retire stale files and requests from the previous screen state or binding.
        poller.start()
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {
        if (!connected || event == null) return
        if (!receiverRegistered) poller.start() // Idempotent; query() checks power before reading any window.
        when (event.eventType) {
            AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED -> {
                val pkg = event.packageName?.toString()
                val fresh = SystemClock.uptimeMillis() - event.eventTime in 0..EVENT_MAX_AGE_MS
                val hint = if (fresh && event.windowId >= 0 && pkg != null && isForegroundPackage(pkg, emptySet())) {
                    ForegroundWindowEvent(event.windowId, pkg)
                } else null
                poller.signal(hint)
            }
            AccessibilityEvent.TYPE_WINDOWS_CHANGED -> poller.signal(null)
        }
    }

    private data class Observation(val pkg: String? = null, val failed: Boolean = false, val screenOff: Boolean = false)

    private fun submit(request: ForegroundPoller.Request): Boolean {
        if (!queryBusy.compareAndSet(false, true)) return false
        try {
            queryWorker.execute {
                val result = try {
                    query(request)
                } catch (_: RuntimeException) {
                    Observation(failed = true)
                } finally {
                    // A timeout does not cancel the Binder call. Release only once it returns.
                    queryBusy.set(false)
                }
                main.post { poller.complete(request, result.pkg, result.failed, result.screenOff) }
            }
        } catch (_: RejectedExecutionException) {
            queryBusy.set(false)
            return false
        }
        return true
    }

    private fun query(request: ForegroundPoller.Request): Observation {
        fun usable() = request.canQuery(SystemClock.elapsedRealtime())
        val failed = Observation(failed = true)
        if (!usable()) return failed
        val screen = power ?: return failed
        if (!screen.isInteractive) return Observation(screenOff = true)
        if (!usable()) return failed
        if (imeSession != request.session) {
            val names = runCatching {
                getSystemService(InputMethodManager::class.java)?.inputMethodList.orEmpty()
                    .map { it.packageName }.toSet()
            }.getOrNull()
            if (names != null) {
                imePackages = names
                imeSession = request.session
            }
        }
        if (!usable()) return failed
        // Both calls can wait on Binder. A missing interactive-window list does not
        // imply that Android has also lost its independent active-root connection.
        val snapshot = try { windows.orEmpty() } catch (_: RuntimeException) { emptyList() }
        try {
            if (!usable()) return failed
            val byId = HashMap<Int, AccessibilityWindowInfo>()
            val candidates = ArrayList<ForegroundWindow>()
            val bounds = Rect()
            for (window in snapshot) {
                if (!usable()) return failed
                val id = window.id
                val app = window.type == AccessibilityWindowInfo.TYPE_APPLICATION
                if (!app) {
                    candidates.add(ForegroundWindow(id, null, false, 0, isApplication = false))
                    continue
                }
                window.getBoundsInScreen(bounds)
                val area = bounds.width().coerceAtLeast(0).toLong() * bounds.height().coerceAtLeast(0)
                candidates.add(ForegroundWindow(id, null, window.isFocused, area, active = window.isActive))
                byId[id] = window
            }
            // Only the root's identity is needed. Avoid default subtree prefetch on API 33+.
            fun identity(window: AccessibilityWindowInfo?): Pair<Int, String>? {
                if (!usable()) return null
                return try {
                    val root = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        if (window == null) getRootInActiveWindow(0) else window.getRoot(0)
                    } else {
                        if (window == null) rootInActiveWindow else window.root
                    } ?: return null
                    try {
                        val name = root.packageName?.toString() ?: return null
                        root.windowId to name
                    } finally {
                        @Suppress("DEPRECATION")
                        root.recycle()
                    }
                } catch (_: RuntimeException) {
                    null // A switching application can invalidate an individual window.
                }
            }
            val pkg = selectForegroundPackage(request.event, candidates, imePackages, request.focusedOnly,
                maxRootReads = MAX_ROOT_READS, readActiveRoot = { identity(null) }) { candidate ->
                byId[candidate.id]?.let { identity(it) }?.takeIf { it.first == candidate.id }?.second
            }
            return if (usable()) Observation(pkg) else failed
        } finally {
            @Suppress("DEPRECATION")
            for (window in snapshot) runCatching { window.recycle() }
        }
    }

    private fun logSlowQuery() {
        val time = SystemClock.elapsedRealtime()
        if (time < nextSlowLog) return
        nextSlowLog = time + LOG_INTERVAL_MS
        Log.w(TAG, "Window query exceeded its budget; falling back to system foreground detection", null)
    }

    private fun publish(pkg: String?) {
        pendingWrite.set(HintWrite({ topApp }, pkg, SystemClock.elapsedRealtime() + WRITE_BUDGET_MS))
        drainWrites()
    }

    private fun disconnect() {
        if (connected) {
            connected = false
            poller.stop()
        }
        if (receiverRegistered) {
            receiverRegistered = false
            runCatching { unregisterReceiver(screenReceiver) }
        }
    }

    override fun onUnbind(intent: Intent?): Boolean {
        disconnect()
        return true
    }

    override fun onInterrupt() = Unit

    override fun onDestroy() {
        disconnect()
        super.onDestroy()
    }

    private class HintWrite(val file: () -> AtomicFile, val pkg: String?, val expires: Long) {
        fun current() = pendingWrite.get() === this && SystemClock.elapsedRealtime() < expires
    }

    private companion object {
        const val TAG = "ForegroundPublisher"
        const val EVENT_MAX_AGE_MS = 1_000L
        const val MAX_ROOT_READS = 2
        const val WRITE_BUDGET_MS = 1_000L
        const val LOG_INTERVAL_MS = 60_000L

        // Share the slot across reconnects and service recreation. The worker must never
        // be replaced while a blocking framework call is still in flight.
        val queryBusy = AtomicBoolean()
        val queryWorker = worker("freqcap-foreground-query")
        val pendingWrite = AtomicReference<HintWrite?>()
        val writeBusy = AtomicBoolean()
        val writeWorker = worker("freqcap-foreground-io")
        var nextWriteLog = 0L // Accessed only on the serial write worker.

        fun worker(name: String) = ThreadPoolExecutor(0, 1, 20L, TimeUnit.SECONDS,
            LinkedBlockingQueue(1)) { task -> Thread(task, name).apply { isDaemon = true } }

        fun drainWrites() {
            if (!writeBusy.compareAndSet(false, true)) return
            writeWorker.execute {
                try {
                    while (true) {
                        val job = pendingWrite.get() ?: break
                        try {
                            writeHint(job)
                        } catch (error: Exception) {
                            val now = SystemClock.elapsedRealtime()
                            if (now >= nextWriteLog) {
                                nextWriteLog = now + LOG_INTERVAL_MS
                                Log.w(TAG, "Could not update the foreground hint", error)
                            }
                        }
                        pendingWrite.compareAndSet(job, null)
                    }
                } finally {
                    writeBusy.set(false)
                    if (pendingWrite.get() != null) drainWrites()
                }
            }
        }

        fun writeHint(job: HintWrite) {
            val pkg = job.pkg
            if (pkg == null) {
                job.file().delete()
                return
            }
            if (!job.current()) return
            val file = job.file()
            val stream = file.startWrite()
            try {
                stream.write(pkg.toByteArray(Charsets.UTF_8))
                if (!job.current()) {
                    file.failWrite(stream)
                    return
                }
                file.finishWrite(stream)
            } catch (error: Exception) {
                file.failWrite(stream)
                throw error
            }
            // finishWrite can block in fsync. Never leave a late result as a fresh hint.
            if (!job.current()) file.delete()
        }
    }
}
