package hr.juso.tapefour

import android.Manifest
import android.graphics.Bitmap
import android.graphics.Canvas
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.os.Looper
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.robolectric.shadows.AudioDeviceInfoBuilder
import org.robolectric.shadows.ShadowDialog
import org.robolectric.shadows.ShadowLooper
import org.robolectric.util.ReflectionHelpers
import java.io.File
import java.util.concurrent.TimeUnit

/** The real app and the real engine on a PC, with a simulated synth and speaker. Run hosttest/build_jni.sh first. */
@RunWith(RobolectricTestRunner::class)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@Config(sdk = [34], qualifiers = "w411dp-h869dp-xhdpi")
class DeckTest {
    private lateinit var view: View
    private lateinit var deck: Deck
    private val shots = File("build/shots").apply { mkdirs() }

    /** Real time for the audio threads, simulated time for Android. */
    private fun live(ms: Long) {
        val end = System.nanoTime() + ms * 1_000_000
        while (System.nanoTime() < end) {
            Thread.sleep(20)
            ShadowLooper.idleMainLooper(20, TimeUnit.MILLISECONDS)
            ShadowLooper.getAllLoopers().filter { it != Looper.getMainLooper() }.forEach { shadowOf(it).idleFor(20, TimeUnit.MILLISECONDS) }
            deck.refresh()
        }
    }

    private fun shot(name: String, v: View = view) {
        val b = Bitmap.createBitmap(v.width, v.height, Bitmap.Config.ARGB_8888)
        repeat(3) { v.draw(Canvas(b)) }
        File(shots, "$name.png").outputStream().use { b.compress(Bitmap.CompressFormat.PNG, 100, it) }
    }

    private fun touch(x: Float, y: Float, x2: Float = x, y2: Float = y) {
        val u = view.width / 400f; val t = SystemClock.uptimeMillis()
        fun send(a: Int, px: Float, py: Float) = MotionEvent.obtain(t, t, a, px * u, py * u, 0).let { view.dispatchTouchEvent(it); it.recycle() }
        send(MotionEvent.ACTION_DOWN, x, y)
        if (x2 != x || y2 != y) for (i in 1..10) send(MotionEvent.ACTION_MOVE, x + (x2 - x) * i / 10, y + (y2 - y) * i / 10)
        send(MotionEvent.ACTION_UP, x2, y2)
    }

    @Test fun recordsOverdubsUndoesAndExports() {
        val app = RuntimeEnvironment.getApplication()
        shadowOf(app).grantPermissions(Manifest.permission.RECORD_AUDIO, Manifest.permission.POST_NOTIFICATIONS)
        val am = app.getSystemService(AudioManager::class.java)
        val speaker = AudioDeviceInfoBuilder.newBuilder().setType(AudioDeviceInfo.TYPE_BUILTIN_SPEAKER).build()
        val handle = ReflectionHelpers.callInstanceMethod<Any>(ReflectionHelpers.getField(speaker, "mPort"), "handle")
        val withId = Class.forName("android.media.AudioHandle").getDeclaredConstructor(Int::class.java).apply { isAccessible = true }.newInstance(2)
        if (handle == null) ReflectionHelpers.setField(Class.forName("android.media.AudioPort"), ReflectionHelpers.getField<Any>(speaker, "mPort"), "mHandle", withId)
        else ReflectionHelpers.setField(handle, "mId", 2)
        assertEquals(2, speaker.id)
        shadowOf(am).setOutputDevices(listOf(speaker))
        val c = Robolectric.buildActivity(DeckActivity::class.java).setup()
        deck = Deck.get(app)
        view = c.get().findViewById<android.view.ViewGroup>(android.R.id.content).getChildAt(0)
        val h = view.height / (view.width / 400f); val key = h - 44; val s = deck.state
        live(1500)
        assertEquals("Demo synth", s.sourceName); assertEquals("Phone speaker", s.outputName)
        assertTrue("synth is live", s.inputLive)
        assertTrue("monitoring while stopped", s.transport == Transport.STOP && generateSequence { live(60); s.outPeak[0] }.take(20).max() > 0.05f)
        shot("1_ready")

        touch(50f, key); live(4000)
        assertTrue(s.recording); shot("2_recording")
        touch(350f, key); live(500)
        assertEquals(Transport.STOP, s.transport); assertTrue("take 1 on tape", s.ends[0] > 3.5 * RATE); assertTrue(s.canUndo)
        touch(350f, key); live(200); assertEquals("second stop returns to zero", 0L, s.position)

        val armY = h * 0.225f.let { it } // cassette height
        val y = 50 + armY.coerceIn(112f, 206f) + 10 + 100 + 78
        touch(106f + 60, y + 20); assertEquals(1, s.mix.armed)
        touch(50f, key); live(2500); touch(350f, key); live(500)
        assertTrue("overdub on track 2", s.ends[1] > 2 * RATE && s.ends[0] > 3.5 * RATE)
        touch(300f + 60, y + 20); touch(50f, key); live(1500); touch(350f, key); live(400)
        assertEquals(3, s.mix.armed); val end4 = s.ends[3]; assertTrue(end4 > 0)
        touch(360f, y - 78 - 100 + 14); live(400); assertEquals("undo", 0L, s.ends[3])
        touch(360f, y - 78 - 100 + 14); live(400); assertEquals("redo", end4, s.ends[3])

        val fader = s.mix.fader[0]
        touch(45f, h - 260, 45f, h - 200); assertTrue("fader follows the finger", s.mix.fader[0] < fader)
        touch(170f, y + 60); assertTrue("mute", s.mix.mute[1]); touch(170f, y + 60)
        touch(50f, y - 50, 50f, y - 80); assertTrue("input knob", s.levels.inputDb > 1f); s.levels.inputDb = 0f; deck.levelsChanged()
        touch(200f, y - 78 - 40); live(200); assertTrue("tap on the overview moves the tape", s.position > 5 * RATE)
        touch(350f, key); live(100); touch(130f, key); live(1300); assertEquals(Transport.PLAY, s.transport); shot("3_playing"); touch(350f, key); live(300)

        for ((name, open) in listOf<Pair<String, () -> Unit>>("4_menu" to { deck.openMenu() }, "5_tapes" to { deck.openTapes() }, "6_outputs" to { deck.openOutputs() })) {
            open(); live(100); val d = ShadowDialog.getLatestDialog(); assertTrue(d.isShowing); shot(name, d.window!!.decorView); d.dismiss()
        }
        // the export writes a real WAV
        val wav = File(shots, "mix.wav"); android.os.ParcelFileDescriptor.open(wav, android.os.ParcelFileDescriptor.MODE_CREATE or android.os.ParcelFileDescriptor.MODE_READ_WRITE or android.os.ParcelFileDescriptor.MODE_TRUNCATE)
            .use { assertTrue(Native.exportWav(it.fd, -1)) }
        assertTrue(wav.length() > 3L * RATE * 6)

        // another tape and back
        val first = deck.tapeDir; val ends = s.ends.copyOf(); val f0 = s.mix.fader[0]
        deck.newTape(); live(400); assertEquals("Tape 2", s.tapeName); assertEquals(0L, s.longest); assertEquals(0.75f, s.mix.fader[0], 0f)
        deck.open(first); live(400); assertEquals("Tape 1", s.tapeName); assertArrayEquals(ends, s.ends); assertEquals(f0, s.mix.fader[0], 1e-6f)
        deck.shutdown(); live(200)
    }
}
