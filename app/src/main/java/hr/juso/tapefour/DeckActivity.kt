package hr.juso.tapefour

import android.Manifest
import android.app.Activity
import android.content.ClipData
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.view.KeyEvent
import android.view.WindowInsets
import android.view.WindowManager

class DeckActivity : Activity(), Deck.Screen {
    private lateinit var deck: Deck
    private lateinit var view: DeckView
    private var keptOn = false

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        deck = Deck.get(this)
        view = DeckView(this, deck.state, deck) {
            deck.refresh()
            val rolling = deck.state.transport != Transport.STOP
            if (rolling != keptOn) { keptOn = rolling; if (rolling) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) }
        }
        view.setOnApplyWindowInsetsListener { v, i ->
            if (Build.VERSION.SDK_INT >= 30) { val s = i.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout()); v.setPadding(s.left, s.top, s.right, s.bottom) }
            i
        }
        setContentView(view)
        if (b == null) askPermission()
    }

    override fun onStart() { super.onStart(); deck.screen = this; deck.shown(); view.invalidate() }
    override fun onStop() { deck.hidden(); deck.screen = null; super.onStop() }

    override fun message(text: String) = view.message(text)

    // ------------------------------------------------------------ permission

    private var asked = false

    override fun askPermission() {
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) return
        if (asked && !shouldShowRequestPermissionRationale(Manifest.permission.RECORD_AUDIO)) {        // Android no longer shows its own question
            Sheet(this, "Audio input is off").note("Android treats a USB synth like a microphone. Allow the microphone for Tape Four in Settings, then come back.")
                .row("Open settings") { startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", packageName, null))) }.show()
            return
        }
        val wanted = mutableListOf(Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= 33) wanted += Manifest.permission.POST_NOTIFICATIONS
        requestPermissions(wanted.toTypedArray(), 1)
    }

    override fun onRequestPermissionsResult(code: Int, p: Array<out String>, r: IntArray) { asked = true; deck.shown() }

    // ------------------------------------------------------------ volume keys

    // With the FM-1 plugged in, Android points the volume keys at the synth instead of the speaker, so they turn the VOLUME knob here.
    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        val dir = when (e.keyCode) { KeyEvent.KEYCODE_VOLUME_UP -> 1; KeyEvent.KEYCODE_VOLUME_DOWN -> -1; else -> 0 }
        if (dir == 0 || deck.state.sourceName == null) return super.dispatchKeyEvent(e)
        if (e.action == KeyEvent.ACTION_DOWN) {
            val l = deck.state.levels
            l.volume = (l.volume + dir * 0.05f).coerceIn(0f, 1f)
            deck.levelsChanged()
            message("VOLUME   ${Math.round(l.volume * 100)} %")
        }
        return true
    }

    // ------------------------------------------------------------ sheets

    private fun busy(): Boolean {
        if (deck.state.busy == null && deck.state.transport == Transport.STOP) return false
        message(if (deck.state.busy != null) "One moment" else "Stop the tape first")
        return true
    }

    private fun clock(s: Long) = "%d:%02d".format(s / 60, s % 60)

    override fun openTapes() {
        if (busy()) return
        val sheet = Sheet(this, "Tapes").row("New tape") { deck.newTape() }
        for (t in deck.library.list()) {
            val current = t.dir == deck.tapeDir
            sheet.row(if (current) deck.state.tapeName else t.name, (if (current) "In the deck, " else "") + if (t.seconds == 0L) "empty" else clock(t.seconds)) { if (current) currentTape() else otherTape(t) }
        }
        sheet.show()
    }

    private fun currentTape() = Sheet(this, deck.state.tapeName).row("Rename") { rename() }.show()
    private fun rename() = Sheet(this, "Rename tape").input(deck.state.tapeName) { deck.rename(it) }.show()

    private fun otherTape(t: TapeInfo) = Sheet(this, t.name).row("Put in the deck") { deck.open(t.dir) }
        .row("Delete", danger = true) {
            Sheet(this, "Delete ${t.name}?").note("All four tracks on this tape are removed for good.").row("Delete", danger = true) { deck.delete(t.dir) }.row("Keep") {}.show()
        }.show()

    override fun openOutputs() {
        val sheet = Sheet(this, "Listen on").row("Automatic" + if (deck.automaticOutput()) "  ✓" else "", "Headphones when connected, otherwise the phone speaker") { deck.chooseOutput(0) }
        for (o in deck.outputs()) sheet.row(o.label, if (o.type in intArrayOf(8, 26, 27)) "Bluetooth arrives late, better for listening than for playing" else "") { deck.chooseOutput(o.type) }
        sheet.show()
    }

    override fun openMenu() {
        val s = deck.state
        val armed = s.mix.armed
        Sheet(this, "Tape Four")
            .row("Export mix", "24-bit WAV with faders and tape sound") { if (!busy()) if (s.longest == 0L) message("The tape is empty") else deck.export(listOf(-1)) }
            .row("Export tracks", "One clean WAV per track") { if (!busy()) (0 until TRACKS).filter { s.ends[it] > 0 }.let { if (it.isEmpty()) message("The tape is empty") else deck.export(it) } }
            .row("Overdub timing", "If new tracks land early or late") { timing() }
            .row("Erase track ${armed + 1}", "The track selected for recording", danger = true) {
                if (!busy()) Sheet(this, "Erase track ${armed + 1}?").note("This cannot be undone.").row("Erase", danger = true) { deck.erase(armed) }.row("Keep") {}.show()
            }
            .show()
    }

    private fun timing() {
        val l = deck.state.levels
        Sheet(this, "Overdub timing")
            .note("The phone measures its own delay (now ${Math.round(deck.state.latencyMs)} ms) and moves each new track back by that much. If overdubs still sound late, go up. If they sound early, go down. It applies to the next take.")
            .slider(-100, 100, Math.round(l.syncMs), { "%+d ms".format(it) }) { l.syncMs = it.toFloat(); deck.levelsChanged() }
            .row("Done") {}.show()
    }

    override fun exported(uris: List<Uri>) {
        Sheet(this, "Exported").note(if (uris.size == 1) "Saved in Music / Tape Four on this phone." else "${uris.size} files saved in Music / Tape Four on this phone.")
            .row("Share") {
                val i = if (uris.size == 1) Intent(Intent.ACTION_SEND).putExtra(Intent.EXTRA_STREAM, uris[0]) else Intent(Intent.ACTION_SEND_MULTIPLE).putParcelableArrayListExtra(Intent.EXTRA_STREAM, ArrayList(uris))
                i.type = "audio/x-wav"; i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                i.clipData = ClipData.newRawUri("", uris[0]).apply { uris.drop(1).forEach { addItem(ClipData.Item(it)) } }
                startActivity(Intent.createChooser(i, null))
            }.row("Done") {}.show()
    }
}
