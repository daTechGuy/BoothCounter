package com.boothcounter.camera

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Bundle
import android.util.Size
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.Preview
import androidx.camera.core.resolutionselector.AspectRatioStrategy
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size as GSize
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import kotlin.math.roundToInt

class MainActivity : ComponentActivity() {

    private lateinit var ctrl: CounterController

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        ctrl = CounterController.get(this)
        setContent {
            val scheme = if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme()
            MaterialTheme(colorScheme = scheme) {
                Surface(Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) {
                    App()
                }
            }
        }
    }

    private fun setDim(dim: Boolean) {
        window.attributes = window.attributes.apply {
            screenBrightness = if (dim) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        }
    }

    private fun exportCsv() {
        if (!ctrl.logFile.exists()) return
        val uri = FileProvider.getUriForFile(this, "$packageName.files", ctrl.logFile)
        val send = Intent(Intent.ACTION_SEND).apply {
            type = "text/csv"
            putExtra(Intent.EXTRA_STREAM, uri)
            putExtra(Intent.EXTRA_SUBJECT, "BoothCounter camera counts")
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        startActivity(Intent.createChooser(send, "Share counts CSV"))
    }

    @Composable
    private fun App() {
        var granted by remember {
            mutableStateOf(ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED)
        }
        val ask = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted = it }
        LaunchedEffect(Unit) { if (!granted) ask.launch(Manifest.permission.CAMERA) }

        if (!granted) {
            Column(Modifier.fillMaxSize().padding(24.dp), verticalArrangement = Arrangement.Center, horizontalAlignment = Alignment.CenterHorizontally) {
                Text("BoothCounter needs the camera to count people.", fontSize = 18.sp)
                Text("Video is analysed on the phone and never saved or sent.", color = MaterialTheme.colorScheme.onSurfaceVariant)
                Spacer(Modifier.height(16.dp))
                Button(onClick = { ask.launch(Manifest.permission.CAMERA) }) { Text("Allow camera") }
            }
            return
        }

        val s by ctrl.state.collectAsState()
        var dim by remember { mutableStateOf(false) }
        var confirmErase by remember { mutableStateOf(false) }

        Box(Modifier.fillMaxSize()) {
            Row(Modifier.fillMaxSize().padding(12.dp), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Box(Modifier.weight(1.45f).fillMaxHeight(), contentAlignment = Alignment.Center) {
                    Box(Modifier.aspectRatio(4f / 3f)) {
                        CameraPreview(Modifier.fillMaxSize())
                        Overlay(s, Modifier.fillMaxSize())
                    }
                }
                Column(
                    Modifier.weight(1f).fillMaxHeight().verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    Stats(s)
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        if (s.running) {
                            Button(onClick = { ctrl.stop() }, colors = ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.error)) { Text("Stop") }
                        } else {
                            Button(onClick = { ctrl.start() }, enabled = s.ready) { Text("Start counting") }
                        }
                        OutlinedButton(onClick = { dim = true; setDim(true) }) { Text("Dim") }
                    }
                    OutlinedTextField(
                        value = s.showName,
                        onValueChange = { ctrl.setShowName(it.take(40)) },
                        label = { Text("Show name") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                    Setting("Counting line", "${(s.config.linePos * 100).roundToInt()}% across", s.config.linePos, 0.1f..0.9f) {
                        ctrl.setConfig(s.config.copy(linePos = it))
                    }
                    Setting("Booth zone starts", "${(s.config.zoneTop * 100).roundToInt()}% down", s.config.zoneTop, 0.2f..0.95f) {
                        ctrl.setConfig(s.config.copy(zoneTop = it))
                    }
                    Setting("Stop after", "${s.config.dwellSec.roundToInt()} s in the zone", s.config.dwellSec, 3f..30f) {
                        ctrl.setConfig(s.config.copy(dwellSec = it.roundToInt().toFloat()))
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(onClick = { exportCsv() }) { Text("Share CSV") }
                        TextButton(onClick = { confirmErase = true }) { Text("Erase data", color = MaterialTheme.colorScheme.error) }
                    }
                    Text(
                        "Point the phone across the aisle. People are counted when they cross the yellow line; " +
                            "a stop is someone whose feet stay in the shaded booth zone. Video is never saved.",
                        fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    s.error?.let { Text(it, color = MaterialTheme.colorScheme.error) }
                }
            }

            if (dim) {
                Box(
                    Modifier.fillMaxSize().background(Color.Black).clickable { dim = false; setDim(false) },
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        if (s.running) "Counting · ${s.passersby} passed · ${s.stops} stopped\nTap to wake" else "Not counting\nTap to wake",
                        color = Color(0xFF555555), fontSize = 16.sp,
                    )
                }
            }
        }

        if (confirmErase) {
            AlertDialog(
                onDismissRequest = { confirmErase = false },
                title = { Text("Erase all logged counts?") },
                text = { Text("This deletes the CSV on this phone and cannot be undone. Share it first if you need it.") },
                confirmButton = { TextButton(onClick = { ctrl.erase(); confirmErase = false }) { Text("Erase", color = MaterialTheme.colorScheme.error) } },
                dismissButton = { TextButton(onClick = { confirmErase = false }) { Text("Cancel") } },
            )
        }
    }

    @Composable
    private fun Stats(s: UiState) {
        val draw = if (s.passersby > 0) "${(100f * s.stops / s.passersby).roundToInt()}%" else "–"
        Row(horizontalArrangement = Arrangement.spacedBy(16.dp)) {
            Stat("Passed", s.passersby.toString())
            Stat("Stopped", s.stops.toString())
            Stat("Draw rate", draw)
        }
        Text(
            (if (s.running) "Session ${s.session} · ${s.minutes} min logged" else if (s.ready) "Not counting – aim the camera, then Start" else "Loading detector…") +
                " · ${s.inView} in view · ${"%.0f".format(s.fps)} fps",
            fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        if (s.history.isNotEmpty()) {
            val bar = MaterialTheme.colorScheme.primary
            Canvas(Modifier.fillMaxWidth().height(48.dp)) {
                val mx = (s.history.maxOrNull() ?: 1).coerceAtLeast(1)
                val w = size.width / 60f
                s.history.forEachIndexed { i, v ->
                    val h = size.height * v / mx
                    drawRect(bar, Offset((60 - s.history.size + i) * w, size.height - h), GSize(w * 0.8f, h))
                }
            }
            Text("Passersby per minute, last hour", fontSize = 12.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }

    @Composable
    private fun Stat(label: String, value: String) {
        Column {
            Text(label, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Text(value, fontSize = 34.sp, fontWeight = FontWeight.Bold)
        }
    }

    @Composable
    private fun Setting(label: String, value: String, v: Float, range: ClosedFloatingPointRange<Float>, onChange: (Float) -> Unit) {
        Column {
            Row {
                Text(label, fontSize = 14.sp, modifier = Modifier.weight(1f))
                Text(value, fontSize = 14.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            Slider(value = v, onValueChange = onChange, valueRange = range)
        }
    }

    @Composable
    private fun Overlay(s: UiState, modifier: Modifier) {
        Canvas(modifier) {
            val w = size.width
            val h = size.height
            drawRect(Color(0x3326A69A), Offset(0f, s.config.zoneTop * h), GSize(w, h - s.config.zoneTop * h))
            drawLine(Color(0xFFFFD54F), Offset(s.config.linePos * w, 0f), Offset(s.config.linePos * w, h), strokeWidth = 4f)
            for (t in s.tracks) {
                val c = when {
                    t.stopped -> Color(0xFF26A69A)
                    t.inZone -> Color(0xFF80CBC4)
                    else -> Color.White
                }
                drawRect(c, Offset(t.box.left * w, t.box.top * h), GSize(t.box.width * w, t.box.height * h), style = Stroke(width = 4f))
            }
        }
    }

    @Composable
    private fun CameraPreview(modifier: Modifier) {
        val ctx = this
        val previewView = remember { PreviewView(ctx).apply { scaleType = PreviewView.ScaleType.FIT_CENTER } }
        DisposableEffect(Unit) {
            val future = ProcessCameraProvider.getInstance(ctx)
            var provider: ProcessCameraProvider? = null
            future.addListener({
                val p = future.get()
                provider = p
                val ratio = ResolutionSelector.Builder()
                    .setAspectRatioStrategy(AspectRatioStrategy.RATIO_4_3_FALLBACK_AUTO_STRATEGY)
                    .build()
                val preview = Preview.Builder().setResolutionSelector(ratio).build()
                    .also { it.setSurfaceProvider(previewView.surfaceProvider) }
                val analysis = ImageAnalysis.Builder()
                    .setResolutionSelector(
                        ResolutionSelector.Builder()
                            .setAspectRatioStrategy(AspectRatioStrategy.RATIO_4_3_FALLBACK_AUTO_STRATEGY)
                            .setResolutionStrategy(ResolutionStrategy(Size(640, 480), ResolutionStrategy.FALLBACK_RULE_CLOSEST_HIGHER_THEN_LOWER))
                            .build()
                    )
                    .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
                    .setOutputImageFormat(ImageAnalysis.OUTPUT_IMAGE_FORMAT_RGBA_8888)
                    .build()
                analysis.setAnalyzer(ctrl.executor) { ctrl.analyze(it) }
                p.unbindAll()
                p.bindToLifecycle(ctx, CameraSelector.DEFAULT_BACK_CAMERA, preview, analysis)
            }, ContextCompat.getMainExecutor(ctx))
            onDispose { provider?.unbindAll() }
        }
        AndroidView({ previewView }, modifier)
    }
}
