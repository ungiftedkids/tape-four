package hr.juso.tapefour

import android.Manifest
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.os.IBinder
import android.util.Log

/** Keeps the synth audible and the tape rolling while the screen is off or another app is open. */
class DeckService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val mic = checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        val type = ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK or
            if (mic && android.os.Build.VERSION.SDK_INT >= 30) ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE else 0
        runCatching { startForeground(1, notification(), type) }.onFailure { Log.w("TapeFour", "foreground: $it"); stopSelf() }
        if (intent?.action == "off") Deck.get(this).shutdown()
        return START_NOT_STICKY
    }

    override fun onTaskRemoved(rootIntent: Intent?) = Deck.get(this).shutdown()

    private fun notification(): Notification {
        getSystemService(NotificationManager::class.java).createNotificationChannel(NotificationChannel("deck", "Tape deck", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, DeckActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val off = PendingIntent.getService(this, 1, Intent(this, DeckService::class.java).setAction("off"), PendingIntent.FLAG_IMMUTABLE)
        return Notification.Builder(this, "deck").setSmallIcon(R.drawable.ic_stat).setContentTitle("Tape Four is on")
            .setContentText("Your synth plays through the phone").setContentIntent(open).setOngoing(true)
            .addAction(Notification.Action.Builder(null, "Turn off", off).build()).build()
    }
}
