package com.boothcounter.camera

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Matrix
import android.os.SystemClock
import androidx.camera.core.ImageProxy
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit

data class UiState(
    val ready: Boolean = false,
    val error: String? = null,
    val running: Boolean = false,
    val session: Int = 0,
    val showName: String = "",
    val config: CountConfig = CountConfig(),
    val passersby: Int = 0,
    val stops: Int = 0,
    val inView: Int = 0,
    val fps: Float = 0f,
    val minutes: Int = 0,
    val tracks: List<TrackView> = emptyList(),
    val history: List<Int> = emptyList(), // passersby per minute, last 60
)

/**
 * Owns the detector, the counting engine and the log file. All work runs on one
 * background thread ([executor]), which CameraX also uses for frames.
 * One instance per app process, so it survives the screen being recreated.
 */
class CounterController private constructor(private val ctx: Context) {

    val executor: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor()
    private val prefs = ctx.getSharedPreferences("booth", Context.MODE_PRIVATE)
    private val engine = CountingEngine(loadConfig())
    private var detector: PersonDetector? = null
    val logFile = File(ctx.filesDir, "logs/booth-camera.csv")

    private val _state = MutableStateFlow(
        UiState(showName = prefs.getString("show", "") ?: "", config = engine.config, session = prefs.getInt("session", 0))
    )
    val state: StateFlow<UiState> = _state

    private var running = false
    private var session = prefs.getInt("session", 0)
    private var minuteIndex = 0
    private var minuteStart = 0L
    private val history = ArrayDeque<Int>()
    private var lastFrameMs = 0L
    private var fps = 0f
    private val timeFmt = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US)

    init {
        executor.execute {
            try {
                detector = PersonDetector(ctx)
                _state.update { it.copy(ready = true) }
                // the phone restarted or the app was killed mid-show: carry on
                if (prefs.getBoolean("running", false)) startNow()
            } catch (e: Exception) {
                _state.update { it.copy(error = "Could not load the person detector: ${e.message}") }
            }
        }
        executor.scheduleWithFixedDelay({ tick() }, 1, 1, TimeUnit.SECONDS)
    }

    // ------------------------------------------------------------ frames
    fun analyze(image: ImageProxy) {
        try {
            val det = detector ?: return
            val bmp = upright(image)
            val boxes = det.detect(bmp)
            val now = SystemClock.elapsedRealtime()
            if (lastFrameMs > 0) {
                val inst = 1000f / (now - lastFrameMs).coerceAtLeast(1)
                fps = if (fps == 0f) inst else fps * 0.9f + inst * 0.1f
            }
            lastFrameMs = now
            val views = engine.update(boxes, now, count = running)
            _state.update {
                it.copy(
                    tracks = views, inView = engine.inViewNow, fps = fps,
                    passersby = engine.totalPassersby, stops = engine.totalStops,
                )
            }
        } catch (e: Exception) {
            _state.update { it.copy(error = "Detection error: ${e.message}") }
        } finally {
            image.close()
        }
    }

    private fun upright(image: ImageProxy): Bitmap {
        val bmp = image.toBitmap()
        val rot = image.imageInfo.rotationDegrees
        if (rot == 0) return bmp
        val m = Matrix().apply { postRotate(rot.toFloat()) }
        return Bitmap.createBitmap(bmp, 0, 0, bmp.width, bmp.height, m, true)
    }

    // ------------------------------------------------------------ minutes
    private fun tick() {
        if (!running) return
        val m = floorMinute(System.currentTimeMillis())
        if (m != minuteStart) closeMinute(m)
    }

    private fun floorMinute(t: Long) = t - t % 60_000

    private fun closeMinute(next: Long) {
        val s = engine.closeMinute()
        minuteIndex++
        val name = cleanName(prefs.getString("show", "") ?: "")
        appendLine(
            "$session,$minuteIndex,${timeFmt.format(Date(minuteStart))},$name," +
                "${s.passersby},${s.stops},${"%.2f".format(Locale.US, s.avgInView)},${s.peakInView}\n"
        )
        history.addLast(s.passersby)
        while (history.size > 60) history.removeFirst()
        minuteStart = next
        _state.update { it.copy(minutes = minuteIndex, history = history.toList()) }
    }

    private fun appendLine(line: String) {
        logFile.parentFile?.mkdirs()
        val isNew = !logFile.exists() || logFile.length() == 0L
        FileOutputStream(logFile, true).use { out ->
            if (isNew) out.write(HEADER.toByteArray())
            out.write(line.toByteArray())
            out.fd.sync() // on disk now, so a dead battery loses at most this minute
        }
    }

    // ------------------------------------------------------------ controls
    fun start() = executor.execute { if (!running) startNow() }

    private fun startNow() {
        session = prefs.getInt("session", 0) + 1
        prefs.edit().putInt("session", session).putBoolean("running", true).apply()
        engine.resetSession()
        minuteIndex = 0
        minuteStart = floorMinute(System.currentTimeMillis())
        history.clear()
        running = true
        _state.update { it.copy(running = true, session = session, passersby = 0, stops = 0, minutes = 0, history = emptyList()) }
    }

    fun stop() = executor.execute {
        if (!running) return@execute
        closeMinute(0) // save the partial minute
        running = false
        prefs.edit().putBoolean("running", false).apply()
        _state.update { it.copy(running = false) }
    }

    fun setShowName(name: String) {
        prefs.edit().putString("show", name).apply()
        _state.update { it.copy(showName = name) }
    }

    fun setConfig(c: CountConfig) {
        engine.config = c
        prefs.edit()
            .putFloat("line", c.linePos).putFloat("zone", c.zoneTop).putFloat("dwell", c.dwellSec)
            .apply()
        _state.update { it.copy(config = c) }
    }

    private fun loadConfig() = CountConfig(
        linePos = prefs.getFloat("line", 0.5f),
        zoneTop = prefs.getFloat("zone", 0.6f),
        dwellSec = prefs.getFloat("dwell", 8f),
    )

    fun erase() = executor.execute {
        logFile.delete()
        history.clear()
        _state.update { it.copy(history = emptyList()) }
    }

    companion object {
        const val HEADER = "session,minute,local_time,show,passersby,stops,avg_in_view,peak_in_view\n"

        @Volatile private var instance: CounterController? = null
        fun get(ctx: Context): CounterController =
            instance ?: synchronized(this) { instance ?: CounterController(ctx.applicationContext).also { instance = it } }

        /** Keep show names safe for CSV. */
        fun cleanName(s: String) = s.filter { it.isLetterOrDigit() || it in " -_.'&#/()!" }.trim().take(40)
    }
}
