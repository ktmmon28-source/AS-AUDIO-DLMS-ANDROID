package com.asaudio.dlms

import android.annotation.SuppressLint
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.util.Log

/**
 * Mikrofon HP untuk analyzer (RTA). Mono 48 kHz, 16 bit.
 * Memakai sumber UNPROCESSED (tanpa AGC / peredam bising) bila HP mendukung,
 * kalau tidak, sumber MIC biasa.
 */
object MicMeter {
    private const val TAG = "AS_AUDIO_MIC"
    private const val RATE = 48000

    @Volatile
    private var running = false
    private var record: AudioRecord? = null
    private var worker: Thread? = null

    fun isRunning(): Boolean = running

    @SuppressLint("MissingPermission")
    @Synchronized
    fun start(): Boolean {
        if (running) return true

        val minBuffer = AudioRecord.getMinBufferSize(
            RATE,
            AudioFormat.CHANNEL_IN_MONO,
            AudioFormat.ENCODING_PCM_16BIT
        )
        if (minBuffer <= 0) return false
        val size = maxOf(minBuffer * 2, 8192)

        var rec: AudioRecord? = null
        val sources = intArrayOf(
            MediaRecorder.AudioSource.UNPROCESSED,
            MediaRecorder.AudioSource.MIC
        )
        for (source in sources) {
            try {
                val candidate = AudioRecord(
                    source,
                    RATE,
                    AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT,
                    size
                )
                if (candidate.state == AudioRecord.STATE_INITIALIZED) {
                    rec = candidate
                    break
                }
                candidate.release()
            } catch (e: Exception) {
                Log.w(TAG, "Sumber mikrofon $source gagal: ${e.message}")
            }
        }
        if (rec == null) return false

        try {
            NativeDsp.micReset()
            rec.startRecording()
        } catch (e: Exception) {
            Log.w(TAG, "Mikrofon tidak mau mulai: ${e.message}")
            rec.release()
            return false
        }
        if (rec.recordingState != AudioRecord.RECORDSTATE_RECORDING) {
            rec.release()
            return false
        }

        record = rec
        running = true
        val reader = rec
        worker = Thread {
            val buffer = ShortArray(2048)
            while (running) {
                val n = reader.read(buffer, 0, buffer.size)
                if (n > 0) {
                    NativeDsp.micWrite(buffer, n)
                } else if (n < 0) {
                    break
                }
            }
            running = false
        }.also {
            it.isDaemon = true
            it.start()
        }
        return true
    }

    @Synchronized
    fun stop() {
        running = false
        val t = worker
        worker = null
        try {
            t?.join(500)
        } catch (e: InterruptedException) {
            Thread.currentThread().interrupt()
        }
        val rec = record
        record = null
        if (rec != null) {
            try {
                rec.stop()
            } catch (e: Exception) {
                Log.w(TAG, "stop: ${e.message}")
            }
            rec.release()
        }
        NativeDsp.setRtaSource(0)
    }
}
