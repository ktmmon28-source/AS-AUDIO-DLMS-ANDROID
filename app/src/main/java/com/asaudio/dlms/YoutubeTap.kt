package com.asaudio.dlms

import android.app.Activity
import android.content.Context
import android.graphics.Bitmap
import android.util.Base64
import android.util.Log
import android.view.View
import android.webkit.CookieManager
import android.webkit.JavascriptInterface
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import java.io.ByteArrayInputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * YouTube di dalam aplikasi. Audio video YouTube diambil lewat Web Audio
 * (yt_hook.js), dikirim sebagai PCM ke mesin DSP native, dan suara asli
 * dibisukan di sisi WebView supaya tidak terdengar dobel.
 */
class YoutubeTap(
    private val activity: Activity,
    private val container: FrameLayout,
    private val onDspChanged: (Boolean) -> Unit
) {
    private var view: WebView? = null
    private var shown = false

    @Volatile private var dspOn = false
    @Volatile private var streamRate = 48000

    // Diagnosis: dibaca halaman tiap detik
    private val chunkCount = java.util.concurrent.atomic.AtomicInteger(0)
    private val droppedCount = java.util.concurrent.atomic.AtomicInteger(0)
    @Volatile private var lastChunkAt = 0L
    @Volatile private var maxGapMs = 0L
    @Volatile private var maxGapAll = 0L
    private val gapsOver200 = java.util.concurrent.atomic.AtomicInteger(0)
    private val framesReceived = java.util.concurrent.atomic.AtomicLong(0)
    @Volatile private var startedAt = 0L
    @Volatile private var lastInfo = "-"
    @Volatile private var videoRate = 0.0

    // Laju data masuk yang diukur dalam jendela ~10 detik terakhir (1,000 = tepat waktu nyata)
    private val rateWindow = ArrayDeque<Pair<Long, Long>>()

    @Synchronized
    private fun windowRate(): Double {
        val now = android.os.SystemClock.elapsedRealtime()
        val frames = framesReceived.get()
        rateWindow.addLast(Pair(now, frames))
        while (rateWindow.size > 1 && now - rateWindow.first().first > 10000) {
            rateWindow.removeFirst()
        }
        val first = rateWindow.first()
        val dt = now - first.first
        if (dt < 3000) return 0.0
        return (frames - first.second).toDouble() * 1000.0 / dt / streamRate
    }

    fun stats(): String {
        val gap = maxGapMs
        maxGapMs = 0
        val queuedMs = NativeDsp.getPcmQueuedFrames() * 1000 / streamRate
        val elapsedMs = android.os.SystemClock.elapsedRealtime() - startedAt
        val audioMs = framesReceived.get() * 1000 / streamRate
        val ratio = if (elapsedMs > 0) audioMs.toDouble() / elapsedMs else 0.0
        return "masuk ${String.format("%.3f", windowRate())}x video ${String.format("%.3f", videoRate)}x | t ${elapsedMs / 1000}s | audio masuk ${audioMs / 1000}s (rasio " +
            String.format("%.3f", ratio) + ") | antrian ${queuedMs} ms | " +
            "laju ${String.format("%.4f", NativeDsp.getPcmRatio())} | stream ${NativeDsp.getPcmStreamState()} buka-ulang ${NativeDsp.getPcmRestarts()} | underrun ${NativeDsp.getPcmUnderruns()} | dibuang ${droppedCount.get()} | " +
            "jeda ${gap}/${maxGapAll} ms | jeda>200ms ${gapsOver200.get()} | $lastInfo"
    }

    private val density = activity.resources.displayMetrics.density

    private val hookJs: String by lazy {
        activity.assets.open("yt_hook.js").bufferedReader().use { it.readText() }
    }

    private val workletJs: ByteArray by lazy {
        activity.assets.open("yt_worklet.js").use { it.readBytes() }
    }

    companion object {
        private const val TAG = "AS_AUDIO_YT"
        private const val HOME = "https://m.youtube.com/"
        private const val MAX_QUEUED_FRAMES = 60000L // lebih dari ini dibuang agar tidak makin telat
        private const val PREBUFFER_FRAMES = 19200 // 400 ms penahan jitter
        private val ALLOWED = listOf("youtube.com", "youtu.be", "google.com", "gstatic.com")

        fun isAllowedHost(host: String?): Boolean {
            if (host == null) return false
            return ALLOWED.any { host == it || host.endsWith(".$it") }
        }

        // Ambil ID video dari tautan yang ditempel; null kalau bukan tautan YouTube
        fun toWatchUrl(raw: String): String? {
            val t = raw.trim()
            if (t.isEmpty()) return null
            val m = Regex("""(?:youtu\.be/|[?&]v=|/shorts/|/embed/|/live/)([A-Za-z0-9_-]{11})""")
                .find(t)
            if (m != null) return "https://m.youtube.com/watch?v=" + m.groupValues[1]
            if (Regex("^[A-Za-z0-9_-]{11}$").matches(t)) return "https://m.youtube.com/watch?v=$t"
            return null
        }
    }

    inner class Bridge {
        @JavascriptInterface
        fun pcm(b64: String) {
            if (!dspOn) return
            val now = android.os.SystemClock.elapsedRealtime()
            if (lastChunkAt != 0L) {
                val gap = now - lastChunkAt
                if (gap > maxGapMs) maxGapMs = gap
                if (gap > maxGapAll) maxGapAll = gap
                if (gap > 200) gapsOver200.incrementAndGet()
            }
            lastChunkAt = now
            chunkCount.incrementAndGet()
            try {
                val bytes = Base64.decode(b64, Base64.NO_WRAP)
                val n = bytes.size / 2
                if (n == 0) return
                framesReceived.addAndGet((n / 2).toLong())
                if (NativeDsp.getPcmQueuedFrames() > MAX_QUEUED_FRAMES) {
                    droppedCount.incrementAndGet()
                    return
                }
                val s = ShortArray(n)
                ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).asShortBuffer().get(s)
                var off = 0
                while (off < n) {
                    val w = NativeDsp.writePcm(s, off, n - off, 2)
                    if (w <= 0) break
                    off += w * 2
                }
            } catch (e: Exception) {
                Log.e(TAG, "pcm gagal", e)
            }
        }

        @JavascriptInterface
        fun rate(hz: Int) {
            if (hz < 8000 || hz > 192000) return
            if (hz == streamRate) return
            streamRate = hz
            if (dspOn) {
                NativeDsp.stopPcmStream()
                NativeDsp.setPcmPrebuffer(PREBUFFER_FRAMES)
                NativeDsp.startPcmStream(hz)
            }
        }

        @JavascriptInterface
        fun vrate(x: Double) {
            videoRate = x
        }

        @JavascriptInterface
        fun info(msg: String) {
            Log.i(TAG, msg)
            lastInfo = msg
        }
    }

    private fun ensureView(): WebView {
        view?.let { return it }
        val wv = KeepAliveWebView(activity)
        wv.settings.javaScriptEnabled = true
        wv.settings.domStorageEnabled = true
        wv.settings.mediaPlaybackRequiresUserGesture = false
        wv.settings.userAgentString = wv.settings.userAgentString.replace("; wv", "")
        CookieManager.getInstance().setAcceptCookie(true)
        CookieManager.getInstance().setAcceptThirdPartyCookies(wv, true)
        wv.addJavascriptInterface(Bridge(), "ASYT")
        wv.webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(
                v: WebView, request: WebResourceRequest
            ): Boolean {
                val uri = request.url
                val ok = (uri.scheme == "https" || uri.scheme == "http") &&
                        isAllowedHost(uri.host)
                return !ok
            }

            // Modul AudioWorklet disajikan dari alamat youtube.com sendiri supaya
            // lolos aturan keamanan halaman (CSP) yang menolak blob: dan data:.
            override fun shouldInterceptRequest(
                v: WebView, request: WebResourceRequest
            ): WebResourceResponse? {
                val u = request.url
                if (u.path == "/__astap.js" && isAllowedHost(u.host)) {
                    return WebResourceResponse(
                        "text/javascript", "utf-8", 200, "OK",
                        mapOf(
                            "Access-Control-Allow-Origin" to "*",
                            "Cache-Control" to "no-store"
                        ),
                        ByteArrayInputStream(workletJs)
                    )
                }
                return null
            }

            override fun onPageStarted(v: WebView, url: String?, favicon: Bitmap?) {
                v.evaluateJavascript(hookJs, null)
            }

            override fun onPageFinished(v: WebView, url: String?) {
                v.evaluateJavascript(hookJs, null)
                v.evaluateJavascript("window.__asSetDsp && window.__asSetDsp($dspOn);", null)
            }
        }
        wv.visibility = View.VISIBLE
        wv.translationX = -20000f
        container.addView(wv, FrameLayout.LayoutParams(10, 10))
        wv.loadUrl(HOME)
        view = wv
        return wv
    }

    /** Tampilkan overlay di kotak (px CSS) yang diberikan halaman. Thread UI. */
    fun show(x: Float, y: Float, w: Float, h: Float) {
        val wv = ensureView()
        val lp = FrameLayout.LayoutParams(
            (w * density).toInt().coerceAtLeast(1),
            (h * density).toInt().coerceAtLeast(1)
        )
        lp.leftMargin = (x * density).toInt()
        lp.topMargin = (y * density).toInt()
        wv.layoutParams = lp
        wv.translationX = 0f
        shown = true
    }

    /** Sembunyikan dari layar tapi tetap hidup supaya video terus berjalan. */
    fun hide() {
        view?.translationX = -20000f
        shown = false
    }

    fun load(raw: String): Boolean {
        val url = toWatchUrl(raw) ?: return false
        ensureView().loadUrl(url)
        return true
    }

    fun home() {
        ensureView().loadUrl(HOME)
    }

    fun setDsp(on: Boolean) {
        if (on == dspOn) return
        if (on) {
            Thread({
                // beri waktu pemutar MP3 menutup stream-nya
                Thread.sleep(350)
                NativeDsp.setPcmPrebuffer(PREBUFFER_FRAMES)
                if (NativeDsp.startPcmStream(streamRate)) {
                    dspOn = true
                    synchronized(this@YoutubeTap) { rateWindow.clear() }
                    chunkCount.set(0); droppedCount.set(0); maxGapMs = 0; maxGapAll = 0; lastChunkAt = 0L
                    gapsOver200.set(0); framesReceived.set(0)
                    startedAt = android.os.SystemClock.elapsedRealtime()
                    activity.runOnUiThread {
                        view?.evaluateJavascript("window.__asSetDsp && window.__asSetDsp(true);", null)
                        onDspChanged(true)
                    }
                } else {
                    activity.runOnUiThread { onDspChanged(false) }
                }
            }, "ASAudio-YT-Start").start()
        } else {
            dspOn = false
            NativeDsp.stopPcmStream()
            NativeDsp.setPcmPrebuffer(0)
            view?.evaluateJavascript("window.__asSetDsp && window.__asSetDsp(false);", null)
            onDspChanged(false)
        }
    }

    fun isDspOn(): Boolean = dspOn

    /** Aplikasi pindah ke latar / kembali. Thread UI. */
    fun setBackground(bg: Boolean) {
        val wv = view ?: return
        wv.resumeTimers()
        wv.evaluateJavascript("window.__asBg && window.__asBg($bg);", null)
    }

    /** Jeda / lanjutkan video dari luar (tombol notifikasi). Thread UI. */
    fun pauseVideo() {
        view?.evaluateJavascript("window.__asPause && window.__asPause();", null)
    }

    fun resumeVideo() {
        view?.evaluateJavascript("window.__asResume && window.__asResume();", null)
    }

    /** Dipanggil saat pemutar MP3 mulai: lepas mesin dan jeda video. */
    fun yieldToMp3() {
        if (!dspOn) return
        dspOn = false
        NativeDsp.setPcmPrebuffer(0)
        view?.evaluateJavascript(
            "window.__asSetDsp && window.__asSetDsp(false); window.__asPause && window.__asPause();",
            null
        )
        onDspChanged(false)
    }

    fun goBackIfPossible(): Boolean {
        val wv = view ?: return false
        if (shown && wv.canGoBack()) {
            wv.goBack()
            return true
        }
        return false
    }

    fun destroy() {
        if (dspOn) {
            dspOn = false
            NativeDsp.stopPcmStream()
            NativeDsp.setPcmPrebuffer(0)
        }
        view?.let {
            container.removeView(it)
            it.destroy()
        }
        view = null
    }
}

/**
 * WebView yang tidak pernah diberi tahu bahwa jendelanya tersembunyi, supaya
 * Chromium tidak menjeda media saat aplikasi ditinggal atau layar dikunci.
 */
private class KeepAliveWebView(context: Context) : WebView(context) {
    override fun onWindowVisibilityChanged(visibility: Int) {
        if (visibility == View.VISIBLE) super.onWindowVisibilityChanged(View.VISIBLE)
    }

    // Layar mati tidak boleh membuat Chromium menganggap halaman tersembunyi
    override fun onScreenStateChanged(screenState: Int) {
        if (screenState == View.SCREEN_STATE_ON) super.onScreenStateChanged(screenState)
    }
}
