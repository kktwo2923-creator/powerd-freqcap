package com.ktwo.freqcap.service

/** Main-thread state machine. A submission must return immediately and complete asynchronously. */
internal class ForegroundPoller(
    private val now: () -> Long,
    private val timer: Timer,
    private val submit: (Request) -> Boolean,
    private val publish: (String?) -> Unit,
    private val onTimeout: () -> Unit,
) {
    interface Timer {
        fun arm(callback: Runnable, delayMs: Long)
        fun cancel(callback: Runnable)
    }

    class Request internal constructor(
        internal val session: Long,
        internal val revision: Long,
        val deadlineMs: Long,
        val event: ForegroundWindowEvent?,
        val refresh: Boolean,
        val focusedOnly: Boolean,
    ) {
        @Volatile private var retired = false

        internal fun retire() { retired = true }
        fun canQuery(time: Long) = !retired && time < deadlineMs
    }

    private data class TimedEvent(val value: ForegroundWindowEvent, val time: Long)
    private var running = false
    private var session = 0L
    private var revision = 0L
    private var inFlight: Request? = null
    private var timedOut = false
    private var pendingSignal = false
    private var pendingEvent: TimedEvent? = null
    private var latestEvent: TimedEvent? = null
    private var nextPoll = 0L
    private var nextEvent = 0L
    private var retryAt = 0L
    private var lastPackage: String? = null
    private var lastPublished = 0L
    private val wake = Runnable { pump() }

    fun start() {
        if (running) return
        running = true
        session++
        val time = now()
        nextPoll = time
        nextEvent = time
        retryAt = time
        pump()
    }

    fun stop() {
        running = false
        timer.cancel(wake)
        pendingSignal = false
        pendingEvent = null
        latestEvent = null
        lastPackage = null
        inFlight?.retire()
        publish(null)
        // Do not clear inFlight. A timed-out or retired Binder call still owns the slot.
    }

    fun signal(event: ForegroundWindowEvent?) {
        if (!running) return
        pendingSignal = true
        if (event != null) {
            val time = now()
            val previous = latestEvent
            if (previous == null || event != previous.value || time - previous.time >= EVENT_TTL_MS) {
                revision++
                inFlight?.retire()
            }
            val current = TimedEvent(event, time)
            latestEvent = current
            pendingEvent = current
        }
        // An in-flight request already has a timeout timer (or has timed out).
        if (inFlight == null) pump()
    }

    fun complete(request: Request, pkg: String?, failed: Boolean = false, screenOff: Boolean = false) {
        if (request !== inFlight) return
        val time = now()
        if (running && request.session == session) {
            if (time >= request.deadlineMs) {
                expire()
            } else if (request.revision == revision) {
                when {
                    screenOff -> stop()
                    failed -> withdraw()
                    pkg == null && !request.focusedOnly -> withdraw()
                    pkg != null && (pkg != lastPackage || request.refresh) -> {
                        lastPackage = pkg
                        lastPublished = time
                        publish(pkg)
                    }
                }
            }
        }
        inFlight = null
        pump()
    }

    private fun withdraw() {
        if (lastPackage == null) return
        lastPackage = null
        publish(null)
    }

    private fun expire() {
        if (timedOut) return
        timedOut = true
        withdraw()
        onTimeout()
    }

    private fun pump() {
        timer.cancel(wake)
        if (!running) return
        val time = now()
        inFlight?.let { request ->
            if (request.session == session && !timedOut) {
                val left = request.deadlineMs - time
                if (left > 0) timer.arm(wake, left) else expire()
            }
            return
        }
        val due = maxOf(retryAt, if (pendingSignal) minOf(nextEvent, nextPoll) else nextPoll)
        if (time < due) {
            timer.arm(wake, due - time)
            return
        }
        val event = pendingEvent?.takeIf { time - it.time < EVENT_TTL_MS }?.value
        val refresh = lastPackage == null || time - lastPublished >= HEARTBEAT_MS
        val request = Request(session, revision, time + QUERY_BUDGET_MS, event, refresh,
            focusedOnly = !pendingSignal && !refresh)
        if (!submit(request)) {
            // A previous service instance may still be in Binder; retry without queuing work.
            retryAt = time + FOCUS_POLL_MS
            timer.arm(wake, FOCUS_POLL_MS)
            return
        }
        inFlight = request
        timedOut = false
        pendingSignal = false
        pendingEvent = null
        nextEvent = time + EVENT_INTERVAL_MS
        nextPoll = time + FOCUS_POLL_MS
        timer.arm(wake, QUERY_BUDGET_MS)
    }

    private companion object {
        const val QUERY_BUDGET_MS = 800L
        const val EVENT_INTERVAL_MS = 300L
        const val EVENT_TTL_MS = 1_000L
        const val FOCUS_POLL_MS = 1_000L
        const val HEARTBEAT_MS = 2_000L
    }
}
