package com.ktwo.freqcap.service

import android.accessibilityservice.AccessibilityService
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.graphics.Rect
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.util.AtomicFile
import android.util.Log
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityWindowInfo
import android.view.inputmethod.InputMethodManager
import java.io.File

/** Window events accelerate the daemon's own foreground detection; no root or shared storage. */
class ForegroundPublisherService : AccessibilityService() {
    private val main = Handler(Looper.getMainLooper())
    private val power by lazy { getSystemService(PowerManager::class.java) }
    private val topApp by lazy {
        AtomicFile(File(createDeviceProtectedStorageContext().filesDir, "topapp.txt"))
    }
    private var writerThread: HandlerThread? = null
    private var writer: Handler? = null
    private var receiverRegistered = false
    private var connected = false
    private var sampling = false
    private var imePackages = emptySet<String>()
    private var lastPackage: String? = null
    private var pendingEvent: ForegroundWindowEvent? = null
    private var lastEvaluation = -EVENT_INTERVAL_MS
    private var lastHeartbeat = 0L

    private val screenReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            when (intent.action) {
                Intent.ACTION_SCREEN_OFF -> stopSampling()
                Intent.ACTION_SCREEN_ON -> startSampling()
            }
        }
    }

    private val trailingEvaluation = Runnable {
        if (canSample()) evaluateEvent()
    }

    private val poll = object : Runnable {
        override fun run() {
            if (!canSample()) {
                if (sampling) stopSampling()
                return
            }
            val now = SystemClock.uptimeMillis()
            // Leave the window-state event time to settle before sampling an older window snapshot.
            if (now - lastEvaluation >= EVENT_INTERVAL_MS) {
                val heartbeat = now - lastHeartbeat >= HEARTBEAT_MS
                if (heartbeat) lastHeartbeat = now
                observe(event = null, refresh = heartbeat, focusedOnly = !heartbeat)
            }
            main.postDelayed(this, FOCUS_POLL_MS)
        }
    }

    override fun onServiceConnected() {
        super.onServiceConnected()
        if (writer == null) {
            val thread = HandlerThread("freqcap-foreground-io").apply { start() }
            writerThread = thread
            writer = Handler(thread.looper)
        }
        connected = true
        if (!receiverRegistered) {
            val filter = IntentFilter().apply {
                addAction(Intent.ACTION_SCREEN_OFF)
                addAction(Intent.ACTION_SCREEN_ON)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                registerReceiver(screenReceiver, filter, Context.RECEIVER_NOT_EXPORTED)
            } else {
                registerReceiver(screenReceiver, filter)
            }
            receiverRegistered = true
        }
        stopSampling() // Invalidate any file left from a previous connection or process death.
        startSampling()
    }

    private fun canSample() = connected && sampling && power?.isInteractive == true

    private fun startSampling() {
        if (!connected || sampling || power?.isInteractive != true) return
        sampling = true
        imePackages = runCatching {
            getSystemService(InputMethodManager::class.java)?.inputMethodList.orEmpty()
                .map { it.packageName }.toSet()
        }.getOrDefault(emptySet())
        lastHeartbeat = SystemClock.uptimeMillis()
        observe(event = null, refresh = true, focusedOnly = false)
        main.postDelayed(poll, FOCUS_POLL_MS)
    }

    private fun stopSampling() {
        sampling = false
        main.removeCallbacks(poll)
        main.removeCallbacks(trailingEvaluation)
        pendingEvent = null
        lastPackage = null
        lastEvaluation = -EVENT_INTERVAL_MS
        publish(null)
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {
        if (event == null || !canSample()) return
        when (event.eventType) {
            AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED -> {
                val pkg = event.packageName?.toString()
                if (pkg != null && isForegroundPackage(pkg, imePackages)) {
                    pendingEvent = ForegroundWindowEvent(event.windowId, pkg)
                }
            }
            AccessibilityEvent.TYPE_WINDOWS_CHANGED -> Unit // Its package can belong to a removed window.
            else -> return
        }
        val remaining = EVENT_INTERVAL_MS - (SystemClock.uptimeMillis() - lastEvaluation)
        main.removeCallbacks(trailingEvaluation)
        if (remaining > 0) main.postDelayed(trailingEvaluation, remaining)
        else evaluateEvent()
    }

    private fun evaluateEvent() {
        lastEvaluation = SystemClock.uptimeMillis()
        val event = pendingEvent
        pendingEvent = null
        observe(event, refresh = false, focusedOnly = false)
    }

    private fun observe(event: ForegroundWindowEvent?, refresh: Boolean, focusedOnly: Boolean) {
        if (!canSample()) return
        val snapshot = applicationWindows(event?.windowId)
        val pkg = selectForegroundPackage(event, snapshot, imePackages, focusedOnly)
        if (pkg == null) {
            // A focus-only poll can miss during animation. A full observation
            // with no usable app must hand back to the daemon's cpuset reader.
            if (!focusedOnly && lastPackage != null) {
                lastPackage = null
                publish(null)
            }
            return
        }
        if (refresh || pkg != lastPackage) {
            lastPackage = pkg
            lastHeartbeat = SystemClock.uptimeMillis()
            publish(pkg)
        }
    }

    private fun applicationWindows(eventWindowId: Int?): List<ForegroundWindow> {
        val snapshot = runCatching { windows }.getOrNull().orEmpty()
        val bounds = Rect()
        return buildList {
            for (window in snapshot) {
                try {
                    val isApplication = window.type == AccessibilityWindowInfo.TYPE_APPLICATION
                    if (!isApplication && window.id != eventWindowId) continue
                    if (!isApplication) {
                        add(ForegroundWindow(window.id, null, false, 0L, isApplication = false))
                        continue
                    }
                    window.getBoundsInScreen(bounds)
                    val area = bounds.width().coerceAtLeast(0).toLong() * bounds.height().coerceAtLeast(0)
                    val root = window.root
                    try {
                        add(ForegroundWindow(window.id, root?.packageName?.toString(), window.isFocused, area))
                    } finally {
                        @Suppress("DEPRECATION")
                        root?.recycle()
                    }
                } catch (_: RuntimeException) {
                    // A window can disappear during animation. Keep the other candidates.
                } finally {
                    @Suppress("DEPRECATION")
                    runCatching { window.recycle() }
                }
            }
        }
    }

    /** Serialize 2s mtime refreshes and clears; an obsolete queued package cannot follow a clear. */
    private fun publish(pkg: String?) {
        val io = writer ?: return
        io.removeCallbacksAndMessages(null)
        io.post {
            try {
                if (pkg == null || power?.isInteractive != true) {
                    topApp.delete()
                } else {
                    val stream = topApp.startWrite()
                    try {
                        stream.write(pkg.toByteArray(Charsets.UTF_8))
                        topApp.finishWrite(stream)
                    } catch (error: Exception) {
                        topApp.failWrite(stream)
                        throw error
                    }
                }
            } catch (error: Exception) {
                Log.w(TAG, "Could not update the foreground hint", error)
            }
        }
    }

    private fun disconnect() {
        connected = false
        stopSampling()
        if (receiverRegistered) {
            unregisterReceiver(screenReceiver)
            receiverRegistered = false
        }
    }

    override fun onUnbind(intent: Intent?): Boolean {
        disconnect()
        return true
    }

    override fun onInterrupt() = Unit

    override fun onDestroy() {
        disconnect()
        writerThread?.quitSafely() // Finish the clear queued above before exiting the I/O thread.
        writer = null
        writerThread = null
        super.onDestroy()
    }

    private companion object {
        const val TAG = "ForegroundPublisher"
        const val EVENT_INTERVAL_MS = 300L
        const val FOCUS_POLL_MS = 1_000L
        const val HEARTBEAT_MS = 2_000L
    }
}
