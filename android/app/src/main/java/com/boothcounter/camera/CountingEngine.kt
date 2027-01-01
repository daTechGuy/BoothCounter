package com.boothcounter.camera

import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

/** A detected person, in normalized image coordinates (0..1, origin top-left). */
data class Box(val left: Float, val top: Float, val right: Float, val bottom: Float) {
    val cx get() = (left + right) / 2f
    val cy get() = (top + bottom) / 2f
    val width get() = right - left
    val height get() = bottom - top

    fun iou(o: Box): Float {
        val ix = max(0f, min(right, o.right) - max(left, o.left))
        val iy = max(0f, min(bottom, o.bottom) - max(top, o.top))
        val inter = ix * iy
        val union = width * height + o.width * o.height - inter
        return if (union <= 0f) 0f else inter / union
    }
}

/**
 * linePos  - x position (0..1) of the vertical counting line across the aisle
 * zoneTop  - people whose feet (box bottom) are below this y (0..1) are in the
 *            booth zone, i.e. close to the camera / your table
 * dwellSec - seconds in the booth zone that count as a stop
 * maxGapMs - how long a person may go undetected and still be the same person
 */
data class CountConfig(
    val linePos: Float = 0.5f,
    val zoneTop: Float = 0.6f,
    val dwellSec: Float = 8f,
    val maxGapMs: Long = 1500,
)

data class TrackView(val id: Int, val box: Box, val inZone: Boolean, val stopped: Boolean)

data class MinuteStats(val passersby: Int, val stops: Int, val avgInView: Float, val peakInView: Int)

/**
 * Tracks people between frames and counts:
 *  - a passerby when a person crosses the counting line (or stops at the booth
 *    without crossing it), once per person
 *  - a stop when a person spends dwellSec in the booth zone, once per person
 *
 * Not thread-safe: call everything from one thread.
 */
class CountingEngine(@Volatile var config: CountConfig = CountConfig()) {

    private class Track(val id: Int, var box: Box, var lastSeenMs: Long) {
        var vx = 0f // velocity, frame widths / heights per ms
        var vy = 0f
        var side = 0
        var passCounted = false
        var zoneMs = 0L
        var inZone = false
        var stopCounted = false
    }

    private val tracks = mutableListOf<Track>()
    private var nextId = 1

    var totalPassersby = 0
        private set
    var totalStops = 0
        private set
    var inViewNow = 0
        private set

    private var minutePassersby = 0
    private var minuteStops = 0
    private var minuteFrames = 0
    private var minuteSumInView = 0L
    private var minutePeakInView = 0

    /** Feed one frame's detections. Counts only when [count] is true. */
    fun update(boxes: List<Box>, nowMs: Long, count: Boolean = true): List<TrackView> {
        val cfg = config
        tracks.removeAll { nowMs - it.lastSeenMs > cfg.maxGapMs }

        // match detections to where each track is predicted to be now:
        // overlap first, then nearness
        data class Cand(val t: Track, val d: Int, val score: Float)
        val cands = ArrayList<Cand>()
        for (t in tracks) {
            val dt = (nowMs - t.lastSeenMs).toFloat()
            val p = Box(t.box.left + t.vx * dt, t.box.top + t.vy * dt, t.box.right + t.vx * dt, t.box.bottom + t.vy * dt)
            for ((i, b) in boxes.withIndex()) {
            val iou = p.iou(b)
            val dist = hypot(p.cx - b.cx, p.cy - b.cy)
            val reach = 0.75f * max(p.width, b.width)
            val score = when {
                iou >= 0.2f -> 1f + iou
                dist < reach -> 1f - dist / reach
                else -> continue
            }
            cands.add(Cand(t, i, score))
            }
        }
        cands.sortByDescending { it.score }
        val usedT = HashSet<Track>()
        val usedD = HashSet<Int>()
        for (c in cands) {
            if (c.t in usedT || c.d in usedD) continue
            usedT.add(c.t)
            usedD.add(c.d)
            val dt = (nowMs - c.t.lastSeenMs).coerceIn(0, cfg.maxGapMs)
            val b = boxes[c.d]
            if (dt > 0) {
                c.t.vx = 0.5f * c.t.vx + 0.5f * (b.cx - c.t.box.cx) / dt
                c.t.vy = 0.5f * c.t.vy + 0.5f * (b.cy - c.t.box.cy) / dt
            }
            c.t.box = b
            c.t.lastSeenMs = nowMs
            step(c.t, dt, cfg, count)
        }
        for ((i, b) in boxes.withIndex()) {
            if (i in usedD) continue
            val t = Track(nextId++, b, nowMs)
            tracks.add(t)
            step(t, 0, cfg, count)
        }

        inViewNow = boxes.size
        if (count) {
            minuteFrames++
            minuteSumInView += boxes.size
            minutePeakInView = max(minutePeakInView, boxes.size)
        }
        return tracks.filter { it.lastSeenMs == nowMs }
            .map { TrackView(it.id, it.box, it.inZone, it.stopCounted) }
    }

    private fun step(t: Track, dtMs: Long, cfg: CountConfig, count: Boolean) {
        // line crossing, with a small dead band so jitter on the line doesn't count
        val d = t.box.cx - cfg.linePos
        val side = if (d > 0.02f) 1 else if (d < -0.02f) -1 else 0
        if (side != 0) {
            if (t.side != 0 && side != t.side) countPass(t, count)
            t.side = side
        }

        // time in the booth zone
        val inZone = t.box.bottom >= cfg.zoneTop
        if (inZone && t.inZone) t.zoneMs += dtMs
        t.inZone = inZone
        if (!t.stopCounted && t.zoneMs >= (cfg.dwellSec * 1000).toLong()) {
            t.stopCounted = true
            if (count) {
                totalStops++
                minuteStops++
            }
            countPass(t, count) // they walked by too, even if they never crossed the line
        }
    }

    private fun countPass(t: Track, count: Boolean) {
        if (t.passCounted) return
        t.passCounted = true
        if (count) {
            totalPassersby++
            minutePassersby++
        }
    }

    /** Returns this minute's numbers and starts a new minute. */
    fun closeMinute(): MinuteStats {
        val s = MinuteStats(
            minutePassersby,
            minuteStops,
            if (minuteFrames > 0) minuteSumInView.toFloat() / minuteFrames else 0f,
            minutePeakInView,
        )
        minutePassersby = 0
        minuteStops = 0
        minuteFrames = 0
        minuteSumInView = 0
        minutePeakInView = 0
        return s
    }

    fun resetSession() {
        tracks.clear()
        totalPassersby = 0
        totalStops = 0
        closeMinute()
    }
}
