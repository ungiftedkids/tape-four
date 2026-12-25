package hr.juso.tapefour

import android.Manifest
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.AudioAttributes
import android.media.AudioDeviceCallback
import android.media.AudioDeviceInfo
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.net.Uri
import android.os.Environment
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.provider.MediaStore
import android.util.Log
import java.io.File
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/**
 * Runs the machine: finds the synth, keeps both audio streams open, changes cassettes, exports.
 * One per process, so sound continues while the screen is off. Public calls come from the main thread;
 * anything that can block happens on the control thread.
 */
class Deck private constructor(private val context: Context) : DeckActions {
    companion object {
        private const val TAG = "TapeFour"
        @Volatile private var instance: Deck? = null
        fun get(c: Context): Deck = instance ?: synchronized(this) { instance ?: Deck(c.applicationContext).also { instance = it } }
        private val WIRED = setOf(AudioDeviceInfo.TYPE_WIRED_HEADPHONES, AudioDeviceInfo.TYPE_WIRED_HEADSET, AudioDeviceInfo.TYPE_LINE_ANALOG)
        private val USB = setOf(AudioDeviceInfo.TYPE_USB_DEVICE, AudioDeviceInfo.TYPE_USB_HEADSET, AudioDeviceInfo.TYPE_USB_ACCESSORY)
        private val WIRELESS = setOf(AudioDeviceInfo.TYPE_BLUETOOTH_A2DP, 26 /* BLE headset */, 27 /* BLE speaker */)
    }

    /** What the activity adds: dialogs, permission, messages. */
    interface Screen {
        fun message(text: String)
        fun openTapes()
        fun openOutputs()
        fun openMenu()
        fun askPermission()
        fun exported(uris: List<Uri>)
    }

    class Output(val id: Int, val type: Int, val label: String)

    val state = DeckState()
    val library = Library(context)
    var screen: Screen? = null
    lateinit var tapeDir: File private set

    private val main = Handler(Looper.getMainLooper())
    private val control = HandlerThread("deck-control").apply { start() }
    private val ctl = Handler(control.looper)
    private val audio = context.getSystemService(AudioManager::class.java)
    private val exporting = AtomicBoolean()
    private val longs = LongArray(6)
    private val floats = FloatArray(9)
    private var shownVersion = -1L
    private var visible = false
    private var running = false
    private var idleSince = 0L
    @Volatile private var ready = false

    // control thread
    private var active = false
    private var inputId = 0
    private var outputId = 0
    private var retryAt = 0L
    private var failures = 0
    @Volatile private var wantedType = 0            // the user's choice of output, 0 = automatic

    private val focus = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
        .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
        .setOnAudioFocusChangeListener({ if (it == AudioManager.AUDIOFOCUS_LOSS || it == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) Native.stop() }, main)
        .build()

    private val devices = object : AudioDeviceCallback() {
        override fun onAudioDevicesAdded(a: Array<out AudioDeviceInfo>?) = rescanSoon()
        override fun onAudioDevicesRemoved(a: Array<out AudioDeviceInfo>?) = rescanSoon()
    }

    init {
        Native.init()
        library.loadLevels(state.levels)
        levelsChanged()
        ctl.post { audio.registerAudioDeviceCallback(devices, ctl) }
        val dir = library.last()
        load(dir)
    }

    // ------------------------------------------------------------ life

    fun shown() {
        visible = true
        state.permission = context.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        start()
    }

    fun hidden() {
        visible = false
        save()
    }

    private fun start() {
        if (!running) {
            running = true
            ctl.post { audio.requestAudioFocus(focus) }
            main.post(watch)
        }
        // Restarting the service while visible also upgrades it once the permission has been granted.
        runCatching { context.startForegroundService(Intent(context, DeckService::class.java)) }.onFailure { Log.w(TAG, "service: $it") }
        ctl.post { active = true; failures = 0; retryAt = 0; ctl.removeCallbacks(keep); keep.run() }
    }

    /** Stops all sound and lets go of the devices. */
    fun shutdown() {
        if (!running) return
        running = false
        main.removeCallbacks(watch)
        save()
        ctl.post { active = false; ctl.removeCallbacks(keep); Native.closeInput(); Native.closeOutput(); inputId = 0; outputId = 0; audio.abandonAudioFocusRequest(focus) }
        context.stopService(Intent(context, DeckService::class.java))
    }

    // Nobody looking, nothing plugged in, nothing playing: go to sleep instead of draining the battery.
    private val watch = object : Runnable {
        override fun run() {
            if (!visible) refresh()
            val idle = !visible && state.transport == Transport.STOP && !state.inputLive && !exporting.get()
            val now = SystemClock.elapsedRealtime()
            if (!idle) idleSince = now
            if (now - idleSince > 20_000) shutdown() else main.postDelayed(this, 1000)
        }
    }

    // ------------------------------------------------------------ devices (control thread)

    private fun rescanSoon() {
        ctl.removeCallbacks(keep)
        ctl.postDelayed({ failures = 0; retryAt = 0; ctl.removeCallbacks(keep); if (active) keep.run() }, 350)     // a USB device shows up as several devices, one by one
    }

    private val keep = object : Runnable {
        override fun run() {
            if (!active) return
            runCatching { connect(); Native.tick() }.onFailure { Log.e(TAG, "connect", it) }
            ctl.postDelayed(this, 250)
        }
    }

    private fun usbInput(): AudioDeviceInfo? {
        val all = audio.getDevices(AudioManager.GET_DEVICES_INPUTS).filter { it.type in USB }
        return all.firstOrNull { it.productName.contains("FM", true) || it.productName.contains("VAVE", true) } ?: all.firstOrNull()
    }

    private fun sameBox(a: AudioDeviceInfo, b: AudioDeviceInfo): Boolean {
        if (a.type !in USB || b.type !in USB) return false
        val ca = a.address.substringBefore(';'); val cb = b.address.substringBefore(';')      // "card=1;device=0;"
        return if (ca.isNotEmpty() && cb.isNotEmpty()) ca == cb else a.productName.toString() == b.productName.toString()
    }

    /**
     * Where sound may go. Never back into the synth: the FM-1 mixes whatever the phone plays into the signal it sends,
     * so monitoring would feed back and old tracks would be recorded into new ones.
     */
    private fun usable(source: AudioDeviceInfo?) = audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS).filter { d ->
        (d.type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER || d.type in WIRED || d.type in WIRELESS || d.type in USB) && (source == null || !sameBox(d, source))
    }

    private fun label(d: AudioDeviceInfo) = when (d.type) {
        AudioDeviceInfo.TYPE_BUILTIN_SPEAKER -> "Phone speaker"
        in WIRED -> "Headphones"
        else -> d.productName.toString().ifBlank { "Headphones" }
    }

    private fun rank(d: AudioDeviceInfo) = when {
        d.type == wantedType -> 0
        d.type in WIRED -> 1
        d.type in USB -> 2
        d.type in WIRELESS -> 3
        else -> 4
    }

    fun outputs(): List<Output> = usable(usbInput()).distinctBy { it.type to label(it) }.map { Output(it.id, it.type, label(it)) }
    fun automaticOutput() = wantedType == 0
    fun chooseOutput(type: Int) { wantedType = type; rescanSoon() }

    private fun connect() {
        if (SystemClock.elapsedRealtime() < retryAt) return
        val granted = context.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
        val source = usbInput()
        val target = usable(source).minByOrNull { rank(it) }
        val lost = Native.lost()
        val demo = BuildConfig.DEBUG && source == null              // debug builds bring their own synth
        val sourceName = if (demo) "Demo synth" else source?.let { it.productName.toString().ifBlank { "USB audio" } }
        val outName = target?.let(::label) ?: "No output"
        main.post { state.sourceName = sourceName; state.outputName = outName }
        var failed = false

        val wantOut = target?.id ?: 0
        if (lost and 2 != 0 || outputId != wantOut || outputId == 0) {
            outputId = 0
            if (wantOut != 0 && Native.openOutput(wantOut)) {
                outputId = wantOut
                val actual = Native.outputDevice()
                val wrong = source != null && actual > 0 && actual != wantOut &&
                    audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS).any { it.id == actual && sameBox(it, source) }
                Native.setOutputIsSource(wrong)
                main.post { state.outputProblem = wrong }
            } else failed = true
        }

        val wantIn = if (!granted) 0 else if (demo) -1 else source?.id ?: 0
        if (lost and 1 != 0 || inputId != wantIn) {
            if (inputId != 0 || lost and 1 != 0) Native.closeInput()
            inputId = 0
            if (wantIn != 0) {
                val rates = source?.sampleRates ?: IntArray(0)
                val rate = if (rates.isEmpty() || 44100 in rates) 44100 else rates.filter { it <= 48000 }.maxOrNull() ?: rates.min()
                if (Native.openInput(wantIn, rate)) inputId = wantIn else failed = true
            }
        }
        failures = if (failed) failures + 1 else 0
        if (failed) retryAt = SystemClock.elapsedRealtime() + minOf(500L shl minOf(failures, 4), 5000L)
    }

    // ------------------------------------------------------------ cassettes

    private fun load(dir: File) {
        tapeDir = dir
        state.tapeName = library.load(dir, state.mix)
        library.remember(dir)
        shownVersion = -1
        mixChanged()
        Native.setArmed(state.mix.armed)
        ready = false
        ctl.post {
            val ok = Native.openTape(dir.path)
            ready = true
            if (!ok) main.post { screen?.message("Could not open the tape. Is the phone out of space?") }
        }
    }

    fun open(dir: File) { if (dir != tapeDir) { save(); load(dir) } }
    fun newTape() { save(); load(library.create()) }
    fun rename(name: String) { state.tapeName = name.trim().take(24).ifBlank { state.tapeName }; save() }
    fun delete(dir: File) { if (dir != tapeDir) library.delete(dir) }

    fun save() {
        library.save(tapeDir, state.tapeName, state.mix)
        library.saveLevels(state.levels)
    }

    // ------------------------------------------------------------ screen

    /** Copies the engine's state for the next frame. */
    fun refresh() {
        val s = state
        val f = Native.poll(longs, floats)
        s.position = longs[0]
        for (t in 0 until TRACKS) { s.ends[t] = longs[1 + t]; s.trackPeak[t] = floats[4 + t] }
        s.inPeak[0] = floats[0]; s.inPeak[1] = floats[1]; s.outPeak[0] = floats[2]; s.outPeak[1] = floats[3]
        s.latencyMs = floats[8]
        s.transport = Transport.entries[f and 3]
        s.recording = f and 4 != 0
        s.recordingTrack = f shr 3 and 3
        s.inputLive = f and 32 != 0
        s.canUndo = f and 64 != 0
        if (f and 128 != 0) { Native.stop(); screen?.message("Recording stopped: the phone is out of space") }
        if (f and 256 != 0) screen?.message("The phone's storage was too slow, part of this take is missing")
        if (longs[5] != shownVersion) { shownVersion = longs[5]; for (t in 0 until TRACKS) Native.overview(t, s.overview[t]) }
        if (exporting.get() && s.busyProgress >= 0) s.busyProgress = Native.exportProgress()
    }

    override fun play() = Native.play()
    override fun stop() { if (state.transport == Transport.STOP) Native.locate(0) else Native.stop() }
    override fun wind(dir: Int) = Native.wind(dir)
    override fun locate(pos: Long) = Native.locate(pos)
    override fun arm(track: Int) { if (!state.recording) { state.mix.armed = track; Native.setArmed(track) } }
    override fun openTapes() { screen?.openTapes() }
    override fun openOutputs() { screen?.openOutputs() }
    override fun openMenu() { screen?.openMenu() }
    override fun askPermission() { screen?.askPermission() }

    override fun record() {
        when {
            state.recording -> Native.record()
            !state.permission -> askPermission()
            state.sourceName == null -> screen?.message("Plug the FM-1 into the phone first")
            !state.inputLive -> screen?.message("The FM-1 is plugged in but silent. Unplug it and plug it in again")
            !ready || state.busy != null -> Unit
            tapeDir.usableSpace < 50L shl 20 -> screen?.message("Not enough free space on the phone")
            else -> Native.record()
        }
    }

    override fun undo() = background("One moment") { if (!Native.undo()) main.post { screen?.message("Stop the tape first") } }
    fun erase(track: Int) = background("Erasing") { if (!Native.erase(track)) main.post { screen?.message("Stop the tape first") } }

    private fun background(what: String, work: () -> Unit) {
        if (state.busy != null) return
        state.busy = what
        state.busyProgress = -1f
        ctl.post { runCatching(work).onFailure { Log.e(TAG, what, it) }; main.post { state.busy = null } }
    }

    override fun mixChanged() {
        val m = state.mix
        for (t in 0 until TRACKS) Native.setTrack(t, m.fader[t], m.pan[t], m.mute[t])
        Native.setTape(m.color, m.wobble)
    }

    override fun levelsChanged() {
        val l = state.levels
        Native.setLevels(l.inputDb, l.monitor, l.monitorOn, l.volume)
        Native.setSyncTrim(l.syncMs)
    }

    // ------------------------------------------------------------ export

    /** tracks: -1 = the finished mix, otherwise single raw tracks. */
    fun export(tracks: List<Int>) {
        if (state.busy != null || !exporting.compareAndSet(false, true)) return
        Native.stop()
        state.busy = "Exporting"
        state.busyProgress = 0f
        val name = state.tapeName.replace(Regex("[^\\p{L}\\p{N} _.-]"), "").trim().ifBlank { "Tape" }
        thread(name = "deck-export") {
            SystemClock.sleep(400)                              // lets a take that was just stopped reach the disk
            val done = ArrayList<Uri>()
            val ok = tracks.all { t -> runCatching { exportOne(if (t < 0) name else "$name - track ${t + 1}", t) }.onFailure { Log.e(TAG, "export", it) }.getOrNull()?.also(done::add) != null }
            main.post {
                exporting.set(false)
                state.busy = null
                if (ok) screen?.exported(done) else screen?.message("Export failed. Is there enough free space?")
            }
        }
    }

    private fun exportOne(name: String, track: Int): Uri? {
        val r = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Audio.Media.DISPLAY_NAME, "$name.wav")
            put(MediaStore.Audio.Media.MIME_TYPE, "audio/x-wav")
            put(MediaStore.Audio.Media.RELATIVE_PATH, Environment.DIRECTORY_MUSIC + "/Tape Four")
            put(MediaStore.Audio.Media.IS_PENDING, 1)
        }
        val uri = r.insert(MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY), values) ?: return null
        val ok = runCatching { r.openFileDescriptor(uri, "w")!!.use { Native.exportWav(it.fd, track) } }.getOrDefault(false)
        if (!ok) { r.delete(uri, null, null); return null }
        r.update(uri, ContentValues().apply { put(MediaStore.Audio.Media.IS_PENDING, 0) }, null, null)
        return uri
    }
}
