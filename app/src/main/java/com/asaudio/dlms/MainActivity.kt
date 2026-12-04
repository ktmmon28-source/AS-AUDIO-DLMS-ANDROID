
package com.asaudio.dlms
import android.util.Log
import android.widget.Toast
import android.widget.FrameLayout
import android.Manifest
import android.app.Activity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.webkit.JavascriptInterface
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebView
import android.webkit.WebViewClient
import org.json.JSONObject
import android.app.AlertDialog
class MainActivity : Activity() {

    private lateinit var webView: WebView
    private lateinit var nativeMp3Player: Mp3NativePlayer
    private lateinit var yt: YoutubeTap

private var nativeMp3Uris = mutableListOf<Uri>()
private var nativeMp3CurrentIndex = -1
    private lateinit var projectionManager: MediaProjectionManager
    private var receiverRegistered = false

    private var filePathCallback: ValueCallback<Array<Uri>>? = null

    companion object {
        private const val REQUEST_CAPTURE_PERMISSION = 1001
        private const val REQUEST_AUDIO_PERMISSION = 1002
        private const val REQUEST_FILE_PICKER = 1003
    }

    private val captureStatusReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context?, intent: Intent?) {
            val status = intent?.getStringExtra(
                AudioCaptureService.EXTRA_STATUS
            ) ?: return

            val left = intent.getFloatExtra(
                AudioCaptureService.EXTRA_LEFT_LEVEL, 0f
            ).coerceIn(0f, 1f)

            val right = intent.getFloatExtra(
                AudioCaptureService.EXTRA_RIGHT_LEVEL, 0f
            ).coerceIn(0f, 1f)

            val safeStatus = JSONObject.quote(status)

            webView.post {
                webView.evaluateJavascript(
                    "window.onAudioCaptureUpdate($safeStatus, $left, $right);",
                    null
                )
            }
        }
    }

    // Layar penuh: bilah status dan navigasi disembunyikan (geser dari tepi
    // untuk memunculkannya sebentar), konten sampai ke area poni kamera.
    private fun enterFullScreen() {
        window.attributes = window.attributes.also {
            it.layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        if (Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior =
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility =
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) enterFullScreen()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        try {
            val dspStatus = NativeDsp.getEngineStatus()
            Log.i("AS_AUDIO_DSP", dspStatus)
        } catch (e: LinkageError) {
            Log.e("AS_AUDIO_DSP", "Native DSP library error", e)
            Toast.makeText(this, "Native DSP library error", Toast.LENGTH_LONG).show()
        }
        projectionManager =
            getSystemService(MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        
        webView = WebView(this)
        nativeMp3Player = Mp3NativePlayer(
    context = this,
    onStatus = { message ->
        runOnUiThread {
            webView.evaluateJavascript(
                "window.onNativeMp3Status(${JSONObject.quote(message)});",
                null
            )
        }
    },
    onError = { message ->
        runOnUiThread {
            webView.evaluateJavascript(
                "window.onNativeMp3Error(${JSONObject.quote(message)});",
                null
            )
        }
    }
)
        webView.settings.javaScriptEnabled = true
        webView.settings.domStorageEnabled = true
        webView.settings.mediaPlaybackRequiresUserGesture = false

        webView.addJavascriptInterface(AndroidBridge(), "Android")

        webView.webViewClient = WebViewClient()

        webView.webChromeClient = object : WebChromeClient() {
            override fun onShowFileChooser(
                webView: WebView?,
                callback: ValueCallback<Array<Uri>>?,
                fileChooserParams: FileChooserParams?
            ): Boolean {

                filePathCallback?.onReceiveValue(null)
                this@MainActivity.filePathCallback = callback

                val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                    addCategory(Intent.CATEGORY_OPENABLE)
                    type = "audio/*"
                    putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
                }

                return try {
                    startActivityForResult(
                        intent,
                        REQUEST_FILE_PICKER
                    )
                    true
                } catch (e: Exception) {
                    this@MainActivity.filePathCallback?.onReceiveValue(null)
                    this@MainActivity.filePathCallback = null
                    false
                }
            }
        }

        val root = FrameLayout(this)
        root.addView(webView, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT))
        yt = YoutubeTap(this, root) { on ->
            webView.evaluateJavascript("window.onYtDsp && window.onYtDsp($on);", null)
        }
        setContentView(root)
        enterFullScreen()

        registerCaptureReceiver()

        webView.loadUrl("file:///android_asset/index.html")
    }
private fun runPcmEngineTest(): Boolean {
    NativeDsp.stopTestTone()

    if (!NativeDsp.startPcmStream(48000)) {
        Toast.makeText(this, "PCM stream gagal dibuka", Toast.LENGTH_LONG).show()
        return false
    }

    Toast.makeText(this, "Tes PCM stereo dimulai", Toast.LENGTH_SHORT).show()

    Thread({
        try {
            val sampleRate = 48000
            val channels = 2
            val bufferFrames = 1024
            val samples = ShortArray(bufferFrames * channels)

            var phase = 0.0
            val phaseStep = 2.0 * Math.PI * 440.0 / sampleRate
            var remainingFrames = sampleRate * 2

            while (remainingFrames > 0) {
                val frames = minOf(bufferFrames, remainingFrames)

                for (i in 0 until frames) {
                    val value = (12000.0 * kotlin.math.sin(phase)).toInt().toShort()
                    samples[i * 2] = value
                    samples[i * 2 + 1] = value

                    phase += phaseStep
                    if (phase >= 2.0 * Math.PI) {
                        phase -= 2.0 * Math.PI
                    }
                }

                var offset = 0
                val sampleCount = frames * channels

                while (offset < sampleCount) {
                    val written = NativeDsp.writePcm(
                        samples, offset, sampleCount - offset, channels
                    )

                    if (written > 0) {
                        offset += written * channels
                    } else {
                        Thread.sleep(2)
                    }
                }

                remainingFrames -= frames
            }

            while (NativeDsp.getPcmQueuedFrames() > 0) {
                Thread.sleep(5)
            }
        } catch (e: Exception) {
            Log.e("AS_AUDIO_DSP", "PCM test failed", e)
        } finally {
            NativeDsp.stopPcmStream()
        }
    }, "ASAudioPcmTest").start()

return true
}
private fun playNativeMp3(index: Int) {
    if (index < 0 || index >= nativeMp3Uris.size) {
        return
    }

    nativeMp3CurrentIndex = index
    yt.yieldToMp3()

    val uri = nativeMp3Uris[index]

    Thread({
        nativeMp3Player.play(uri)
    }, "ASAudio-MP3-Control").start()
}


private fun pauseNativeMp3() {
    nativeMp3Player.pause()
}

private fun resumeNativeMp3() {
    nativeMp3Player.resume()
}

private fun stopNativeMp3() {
    nativeMp3Player.stop()
}

private fun nextNativeMp3() {
    if (nativeMp3Uris.isEmpty()) return

    val nextIndex =
        (nativeMp3CurrentIndex + 1) % nativeMp3Uris.size

    playNativeMp3(nextIndex)
}

private fun previousNativeMp3() {
    if (nativeMp3Uris.isEmpty()) return

    val previousIndex =
        (nativeMp3CurrentIndex - 1 + nativeMp3Uris.size) %
        nativeMp3Uris.size

    playNativeMp3(previousIndex)
}
    private fun registerCaptureReceiver() {
        val filter = IntentFilter(
            AudioCaptureService.ACTION_CAPTURE_STATUS
        )

        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(
                captureStatusReceiver,
                filter,
                Context.RECEIVER_NOT_EXPORTED
            )
        } else {
            @Suppress("DEPRECATION")
            registerReceiver(captureStatusReceiver, filter)
        }

        receiverRegistered = true
    }

    inner class AndroidBridge {
    @JavascriptInterface
    fun setOutput(channel: Int, delayMs: Float, gainDb: Float, mute: Boolean, invert: Boolean) {
        NativeDsp.setOutput(channel, delayMs, gainDb, mute, invert)
    }

    @JavascriptInterface
    fun setMonoSum(on: Boolean) {
        NativeDsp.setMonoSum(on)
    }

    @JavascriptInterface
    fun setCompressor(
        on: Boolean,
        thresholdDb: Float,
        ratio: Float,
        attackMs: Float,
        releaseMs: Float,
        makeupDb: Float
    ) {
        NativeDsp.setCompressor(on, thresholdDb, ratio, attackMs, releaseMs, makeupDb)
    }

    @JavascriptInterface
    fun setLimiter(on: Boolean, ceilingDb: Float, releaseMs: Float) {
        NativeDsp.setLimiter(on, ceilingDb, releaseMs)
    }

    @JavascriptInterface
    fun getCompReduction(): Float = NativeDsp.getCompReduction()

    @JavascriptInterface
    fun getLimiterReduction(): Float = NativeDsp.getLimiterReduction()

    @JavascriptInterface
    fun setCrossover(channel: Int, filter: Int, type: Int, freq: Float) {
        NativeDsp.setCrossover(channel, filter, type, freq)
    }

    @JavascriptInterface
    fun setEqBand(channel: Int, band: Int, freq: Float, gainDb: Float, q: Float) {
        NativeDsp.setEqBand(channel, band, freq, gainDb, q)
    }

    @JavascriptInterface
    fun setEqBypass(bypass: Boolean) {
        NativeDsp.setEqBypass(bypass)
    }

    @JavascriptInterface
    fun setInputGain(leftDb: Float, rightDb: Float, muteL: Boolean, muteR: Boolean) {
        NativeDsp.setInputGain(leftDb, rightDb, muteL, muteR)
    }

    @JavascriptInterface
fun playMp3(index: Int) {
    runOnUiThread {
        playNativeMp3(index)
    }
}

@JavascriptInterface
fun pauseMp3() {
    runOnUiThread {
        pauseNativeMp3()
    }
}

@JavascriptInterface
fun resumeMp3() {
    runOnUiThread {
        resumeNativeMp3()
    }
}

@JavascriptInterface
fun nextMp3() {
    runOnUiThread {
        nextNativeMp3()
    }
}

@JavascriptInterface
fun previousMp3() {
    runOnUiThread {
        previousNativeMp3()
    }
}
        @JavascriptInterface
        fun ytShow(x: Double, y: Double, w: Double, h: Double) {
            runOnUiThread { yt.show(x.toFloat(), y.toFloat(), w.toFloat(), h.toFloat()) }
        }

        @JavascriptInterface
        fun ytHide() {
            runOnUiThread { yt.hide() }
        }

        @JavascriptInterface
        fun ytLoad(url: String): Boolean {
            var ok = false
            val latch = java.util.concurrent.CountDownLatch(1)
            runOnUiThread { ok = yt.load(url); latch.countDown() }
            latch.await(2, java.util.concurrent.TimeUnit.SECONDS)
            return ok
        }

        @JavascriptInterface
        fun ytStats(): String {
            return yt.stats()
        }

        @JavascriptInterface
        fun ytHome() {
            runOnUiThread { yt.home() }
        }

        @JavascriptInterface
        fun ytSetDsp(on: Boolean) {
            runOnUiThread {
                if (on) {
                    nativeMp3Player.stop()
                }
                yt.setDsp(on)
            }
        }

        @JavascriptInterface
        fun requestAudioCapture() {
            runOnUiThread {
                if (checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                    != PackageManager.PERMISSION_GRANTED
                ) {
                    requestPermissions(
                        arrayOf(Manifest.permission.RECORD_AUDIO),
                        REQUEST_AUDIO_PERMISSION
                    )
                } else {
                    requestProjectionPermission()
                }
            }
        }

  @JavascriptInterface
fun genStart(mode: Int, freq: Float, levelDb: Float, channel: Int): Boolean {
    return NativeDsp.genStart(mode, freq, levelDb, channel)
}

  @JavascriptInterface
fun genStop() {
    NativeDsp.genStop()
}

  @JavascriptInterface
fun genState(): Int = NativeDsp.genState()

  // Spektrum dikirim sebagai teks "n,n,n,..." (dBFS x 10, bilangan bulat)
  @JavascriptInterface
fun getSpectrum(): String {
    val v = NativeDsp.getSpectrum()
    val sb = StringBuilder()
    for (i in v.indices) {
        if (i > 0) sb.append(',')
        sb.append((v[i] * 10f).toInt())
    }
    return sb.toString()
}

  @JavascriptInterface
fun getClip(): Boolean {
    return NativeDsp.getPcmClip()
}

  @JavascriptInterface
fun getMp3LeftLevel(): Float {
    return NativeDsp.getPcmLeftLevel()
}

@JavascriptInterface
fun getMp3RightLevel(): Float {
    return NativeDsp.getPcmRightLevel()
}
    }
    private fun requestProjectionPermission() {
        val captureIntent =
            projectionManager.createScreenCaptureIntent()

        startActivityForResult(
            captureIntent,
            REQUEST_CAPTURE_PERMISSION
        )
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray
    ) {
        super.onRequestPermissionsResult(
            requestCode,
            permissions,
            grantResults
        )

        if (requestCode == REQUEST_AUDIO_PERMISSION) {
            if (grantResults.isNotEmpty() &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED
            ) {
                requestProjectionPermission()
            } else {
                webView.evaluateJavascript(
                    "window.onCapturePermissionResult(false);",
                    null
                )
            }
        }
    }

    @Deprecated("Deprecated in Android API")
    override fun onActivityResult(
        requestCode: Int,
        resultCode: Int,
        data: Intent?
    ) {
        super.onActivityResult(requestCode, resultCode, data)

        if (requestCode == REQUEST_FILE_PICKER) {
            val results: Array<Uri>? =
                if (resultCode == RESULT_OK && data != null) {
                    val clipData = data.clipData

                    when {
                        clipData != null -> {
                            Array(clipData.itemCount) { index ->
                                clipData.getItemAt(index).uri
                            }
                        }

                        data.data != null -> {
                            arrayOf(data.data!!)
                        }

                        else -> null
                    }
                } else {
                    null
                }
    if (results != null) {
    nativeMp3Uris.clear()
    nativeMp3Uris.addAll(results)
    nativeMp3CurrentIndex = 0

    results.forEach { uri ->
        try {
            contentResolver.takePersistableUriPermission(
                uri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION
            )
        } catch (_: Exception) {
        }
    }
}

filePathCallback?.onReceiveValue(results)
filePathCallback = null
return
        }

        if (requestCode == REQUEST_CAPTURE_PERMISSION) {
            if (resultCode == RESULT_OK && data != null) {
                try {
                    AudioCaptureService.start(
                        this,
                        resultCode,
                        data
                    )

                    webView.evaluateJavascript(
                        "window.onCapturePermissionResult(true);",
                        null
                    )

                } catch (e: Exception) {
                    webView.evaluateJavascript(
                        "window.onCapturePermissionResult(false);",
                        null
                    )
                }
            } else {
                webView.evaluateJavascript(
                    "window.onCapturePermissionResult(false);",
                    null
                )
            }
        }
    }

    override fun onDestroy() {
    nativeMp3Player.stop()
    yt.destroy()

    filePathCallback?.onReceiveValue(null)
    filePathCallback = null

    if (receiverRegistered) {
        unregisterReceiver(captureStatusReceiver)
        receiverRegistered = false
    }

    super.onDestroy()
    }

    override fun onBackPressed() {
        if (yt.goBackIfPossible()) {
            return
        }
        if (webView.canGoBack()) {
            webView.goBack()
        } else {
            super.onBackPressed()
        }
    }
} 
