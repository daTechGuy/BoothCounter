package com.boothcounter.camera

import android.content.Context
import android.graphics.Bitmap
import com.google.mediapipe.framework.image.BitmapImageBuilder
import com.google.mediapipe.tasks.core.BaseOptions
import com.google.mediapipe.tasks.vision.core.RunningMode
import com.google.mediapipe.tasks.vision.objectdetector.ObjectDetector

/** On-device person detection (MediaPipe EfficientDet-Lite0). Nothing leaves the phone. */
class PersonDetector(context: Context, minScore: Float = 0.35f) : AutoCloseable {

    private val detector: ObjectDetector = ObjectDetector.createFromOptions(
        context,
        ObjectDetector.ObjectDetectorOptions.builder()
            .setBaseOptions(BaseOptions.builder().setModelAssetPath(MODEL).build())
            .setRunningMode(RunningMode.IMAGE)
            .setMaxResults(25)
            .setScoreThreshold(minScore)
            .setCategoryAllowlist(listOf("person"))
            .build()
    )

    fun detect(bitmap: Bitmap): List<Box> {
        val w = bitmap.width.toFloat()
        val h = bitmap.height.toFloat()
        val result = detector.detect(BitmapImageBuilder(bitmap).build())
        return result.detections().map { d ->
            val r = d.boundingBox()
            Box(r.left / w, r.top / h, r.right / w, r.bottom / h)
        }
    }

    override fun close() = detector.close()

    companion object {
        const val MODEL = "efficientdet_lite0.tflite"
    }
}
