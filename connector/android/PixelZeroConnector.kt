package dev.pixelzero.connector

import android.content.Context
import android.net.Uri
import android.os.VibrationEffect
import android.os.Vibrator

/**
 * Default PixelZero Android Connector Bridge (Kotlin).
 * Copy or add methods here and expose them via `extern "C"` in pixelzero_jni_bridge.cpp.
 * PixelZero dispatches connector calls off the UI thread by default.
 */
object PixelZeroConnector {
    @JvmStatic
    fun deviceLabel(): String = "${android.os.Build.MANUFACTURER} ${android.os.Build.MODEL}"

    @JvmStatic
    fun triggerHaptic(context: Context, durationMs: Long) {
        val vibrator = context.getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator ?: return
        vibrator.vibrate(VibrationEffect.createOneShot(durationMs, VibrationEffect.DEFAULT_AMPLITUDE))
    }

    @JvmStatic
    fun pickDocumentSafUri(mimeType: String): String {
        // Wired to ActivityResultContracts.OpenDocument in the Android host Activity
        return Uri.parse("content://dev.pixelzero.saf/document?mime=$mimeType").toString()
    }
}
