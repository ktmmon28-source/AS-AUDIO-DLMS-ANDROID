package com.asaudio.dlms

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.drawable.Icon
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.util.Log

/**
 * Layanan latar: menjaga proses tetap hidup dan CPU tetap bangun selama mesin
 * audio berjalan (layar mati / aplikasi ditinggal), dan menampilkan notifikasi
 * dengan tombol Jeda/Lanjut dan Stop. Berhenti sendiri kalau mesin audio
 * sudah tidak berjalan.
 */
class PlaybackService : Service() {

    companion object {
        const val ACTION_START = "com.asaudio.dlms.PLAY_START"
        const val ACTION_TOGGLE = "com.asaudio.dlms.PLAY_TOGGLE"
        const val ACTION_STOP = "com.asaudio.dlms.PLAY_STOP"
        // siaran ke MainActivity (hanya di dalam aplikasi ini)
        const val ACTION_CONTROL = "com.asaudio.dlms.PLAY_CONTROL"
        const val EXTRA_CMD = "cmd"            // "toggle" | "stop"
        const val EXTRA_LABEL = "label"
        const val EXTRA_PAUSED = "paused"

        private const val TAG = "AS_AUDIO_PLAY"
        private const val CHANNEL_ID = "AS_AUDIO_PLAYBACK"
        private const val NOTIFICATION_ID = 2002
        private const val POLL_MS = 2000L
        private const val IDLE_POLLS_TO_STOP = 4
        private const val WAKE_LOCK_MAX_MS = 12L * 60L * 60L * 1000L

        /** Mulai, atau perbarui teks/status notifikasi kalau sudah berjalan. */
        fun start(context: Context, label: String, paused: Boolean = false) {
            val intent = Intent(context, PlaybackService::class.java)
                .setAction(ACTION_START)
                .putExtra(EXTRA_LABEL, label)
                .putExtra(EXTRA_PAUSED, paused)
            try {
                context.startForegroundService(intent)
            } catch (e: Exception) {
                Log.w(TAG, "Layanan latar tidak bisa dimulai", e)
            }
        }
    }

    private val handler = Handler(Looper.getMainLooper())
    private var wakeLock: PowerManager.WakeLock? = null
    private var label = "Audio"
    private var paused = false
    private var idlePolls = 0
    private var foregroundStarted = false

    private val poll = object : Runnable {
        override fun run() {
            // Status stream Oboe: 3 = Starting, 4 = Started. -1 = tidak ada stream.
            val state = try { NativeDsp.getPcmStreamState() } catch (e: Throwable) { -1 }
            if (state == 3 || state == 4) {
                idlePolls = 0
            } else {
                idlePolls++
                if (idlePolls >= IDLE_POLLS_TO_STOP) {
                    stopForegroundAndSelf()
                    return
                }
            }
            handler.postDelayed(this, POLL_MS)
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_TOGGLE -> {
                // layanan memegang tampilan Jeda/Lanjut; aplikasi yang menjalankan perintahnya
                paused = !paused
                getSystemService(NotificationManager::class.java)
                    .notify(NOTIFICATION_ID, buildNotification())
                sendControl("toggle")
                return START_NOT_STICKY
            }
            ACTION_STOP -> {
                sendControl("stop")
                // cadangan kalau aplikasi sudah tidak aktif untuk menerima siaran
                Thread({ try { NativeDsp.stopPcmStream() } catch (e: Throwable) {} },
                    "ASAudio-PlayStop").start()
                stopForegroundAndSelf()
                return START_NOT_STICKY
            }
            ACTION_START -> {
                label = intent.getStringExtra(EXTRA_LABEL) ?: label
                paused = intent.getBooleanExtra(EXTRA_PAUSED, false)
            }
            else -> {
                // dihidupkan ulang sistem tanpa perintah: tidak ada yang diputar
                stopSelf()
                return START_NOT_STICKY
            }
        }

        createChannel()
        val notification = buildNotification()
        if (!foregroundStarted) {
            startForeground(
                NOTIFICATION_ID, notification,
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
            )
            foregroundStarted = true
            acquireWakeLock()
        } else {
            getSystemService(NotificationManager::class.java)
                .notify(NOTIFICATION_ID, notification)
        }

        idlePolls = 0
        handler.removeCallbacks(poll)
        // beri waktu mesin audio membuka stream sebelum mulai memeriksa
        handler.postDelayed(poll, 4000L)
        return START_NOT_STICKY
    }

    private fun sendControl(cmd: String) {
        sendBroadcast(
            Intent(ACTION_CONTROL).setPackage(packageName).putExtra(EXTRA_CMD, cmd)
        )
    }

    private fun stopForegroundAndSelf() {
        handler.removeCallbacks(poll)
        stopForeground(STOP_FOREGROUND_REMOVE)
        foregroundStarted = false
        stopSelf()
    }

    private fun acquireWakeLock() {
        if (wakeLock?.isHeld == true) return
        val pm = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "asaudio:playback").apply {
            setReferenceCounted(false)
            acquire(WAKE_LOCK_MAX_MS)
        }
    }

    private fun createChannel() {
        val channel = NotificationChannel(
            CHANNEL_ID, "AS AUDIO Pemutaran", NotificationManager.IMPORTANCE_LOW
        )
        getSystemService(NotificationManager::class.java).createNotificationChannel(channel)
    }

    private fun servicePending(action: String, requestCode: Int): PendingIntent =
        PendingIntent.getService(
            this, requestCode,
            Intent(this, PlaybackService::class.java).setAction(action),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )

    private fun buildNotification(): Notification {
        val open = PendingIntent.getActivity(
            this, 0,
            Intent(this, MainActivity::class.java).addFlags(
                Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
            ),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
        val toggleIcon = Icon.createWithResource(
            this,
            if (paused) android.R.drawable.ic_media_play else android.R.drawable.ic_media_pause
        )
        val stopIcon = Icon.createWithResource(
            this, android.R.drawable.ic_menu_close_clear_cancel
        )
        return Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_stat_audio)
            .setContentTitle("AS AUDIO DLMS")
            .setContentText(label + if (paused) " • dijeda" else " • DSP aktif")
            .setContentIntent(open)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setVisibility(Notification.VISIBILITY_PUBLIC)
            .addAction(
                Notification.Action.Builder(
                    toggleIcon, if (paused) "Lanjut" else "Jeda",
                    servicePending(ACTION_TOGGLE, 1)
                ).build()
            )
            .addAction(
                Notification.Action.Builder(
                    stopIcon, "Stop", servicePending(ACTION_STOP, 2)
                ).build()
            )
            .setStyle(Notification.MediaStyle().setShowActionsInCompactView(0, 1))
            .build()
    }

    override fun onDestroy() {
        handler.removeCallbacks(poll)
        wakeLock?.let { if (it.isHeld) it.release() }
        wakeLock = null
        super.onDestroy()
    }
}
