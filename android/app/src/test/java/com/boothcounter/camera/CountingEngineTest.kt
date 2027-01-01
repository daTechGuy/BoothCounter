package com.boothcounter.camera

import org.junit.Assert.assertEquals
import org.junit.Test

class CountingEngineTest {

    private fun person(cx: Float, bottom: Float = 0.5f, w: Float = 0.12f, h: Float = 0.4f) =
        Box(cx - w / 2, bottom - h, cx + w / 2, bottom)

    /** Simulates frames at [fps] for [seconds]; [where] gives the boxes at time t (s). */
    private fun run(e: CountingEngine, seconds: Float, fps: Int = 5, start: Long = 0, where: (Float) -> List<Box>): Long {
        val frames = (seconds * fps).toInt()
        var now = start
        for (i in 0..frames) {
            now = start + (i * 1000L / fps)
            e.update(where(i.toFloat() / fps), now)
        }
        return now
    }

    @Test
    fun walkerCrossingLineIsOnePasserby() {
        val e = CountingEngine()
        run(e, 3f) { t -> listOf(person(0.1f + t * 0.27f)) } // left to right across the frame
        assertEquals(1, e.totalPassersby)
        assertEquals(0, e.totalStops)
    }

    @Test
    fun twoWalkersOppositeDirections() {
        val e = CountingEngine()
        run(e, 3f) { t -> listOf(person(0.1f + t * 0.27f, bottom = 0.45f), person(0.9f - t * 0.27f, bottom = 0.5f)) }
        assertEquals(2, e.totalPassersby)
    }

    @Test
    fun personStandingInBoothZoneIsAStopAndAPasserby() {
        val e = CountingEngine(CountConfig(zoneTop = 0.6f, dwellSec = 8f))
        run(e, 10f) { listOf(person(0.3f, bottom = 0.9f)) } // close to camera, left of the line
        assertEquals(1, e.totalStops)
        assertEquals(1, e.totalPassersby)
    }

    @Test
    fun shortVisitIsNotAStop() {
        val e = CountingEngine(CountConfig(dwellSec = 8f))
        run(e, 5f) { listOf(person(0.3f, bottom = 0.9f)) }
        assertEquals(0, e.totalStops)
    }

    @Test
    fun briefDropoutKeepsSamePerson() {
        val e = CountingEngine()
        // walks across, but the detector misses them for 0.6 s in the middle
        run(e, 3f) { t -> if (t in 1.2f..1.8f) emptyList() else listOf(person(0.1f + t * 0.27f)) }
        assertEquals(1, e.totalPassersby)
    }

    @Test
    fun jitterOnTheLineDoesNotCount() {
        val e = CountingEngine()
        run(e, 5f) { t -> listOf(person(0.5f + if ((t * 5).toInt() % 2 == 0) 0.01f else -0.01f)) }
        assertEquals(0, e.totalPassersby)
    }

    @Test
    fun notCountingWhenPaused() {
        val e = CountingEngine()
        var now = 0L
        for (i in 0..15) {
            now = i * 200L
            e.update(listOf(person(0.1f + i * 0.054f)), now, count = false)
        }
        assertEquals(0, e.totalPassersby)
    }

    @Test
    fun closeMinuteReportsAndResets() {
        val e = CountingEngine()
        run(e, 3f) { t -> listOf(person(0.1f + t * 0.27f)) }
        val m = e.closeMinute()
        assertEquals(1, m.passersby)
        assertEquals(1, m.peakInView)
        assertEquals(0, e.closeMinute().passersby)
        assertEquals(1, e.totalPassersby)
    }
}
