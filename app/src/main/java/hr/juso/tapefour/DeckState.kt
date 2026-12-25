package hr.juso.tapefour

const val TRACKS = 4
const val RATE = 48000
const val TAPE_SECONDS = 15 * 60
const val BINS_PER_SECOND = 4

enum class Transport { STOP, PLAY, REWIND, FORWARD }

/** What the cassette remembers about its mix. */
class Mix {
    val fader = FloatArray(TRACKS) { 0.75f }
    val pan = FloatArray(TRACKS)
    val mute = BooleanArray(TRACKS)
    var color = 0.35f
    var wobble = 0.15f
    var armed = 0
}

/** What belongs to the deck itself, whichever cassette is in it. */
class Levels {
    var inputDb = 0f
    var monitor = 0.75f
    var monitorOn = true
    var volume = 0.7f
    var syncMs = 0f
}

/** Everything the screen shows. Main thread only. */
class DeckState {
    val mix = Mix()
    val levels = Levels()

    var tapeName = ""
    var permission = false
    var sourceName: String? = null      // the synth, once it is plugged in
    var outputName = ""
    var outputProblem = false           // sound could not be routed away from the synth
    var busy: String? = null            // export, undo ...
    var busyProgress = -1f

    var position = 0L
    var transport = Transport.STOP
    var recording = false
    var recordingTrack = 0
    var inputLive = false
    var canUndo = false
    var latencyMs = 0f
    val ends = LongArray(TRACKS)
    val inPeak = FloatArray(2)
    val outPeak = FloatArray(2)
    val trackPeak = FloatArray(TRACKS)
    val overview = Array(TRACKS) { FloatArray(TAPE_SECONDS * BINS_PER_SECOND) }

    val longest get() = ends.max()
}

/** What the screen can ask for. */
interface DeckActions {
    fun play()
    fun stop()
    fun record()
    fun wind(dir: Int)
    fun locate(pos: Long)
    fun undo()
    fun arm(track: Int)
    fun mixChanged()
    fun levelsChanged()
    fun openTapes()
    fun openOutputs()
    fun openMenu()
    fun askPermission()
}
