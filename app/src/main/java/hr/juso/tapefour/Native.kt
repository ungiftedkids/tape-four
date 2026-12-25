package hr.juso.tapefour

/** The C++ engine. Stream and tape calls belong to the control thread, transport calls to the main thread. */
object Native {
    init { System.loadLibrary("tapefour") }

    external fun init()
    external fun openTape(dir: String): Boolean
    external fun openOutput(device: Int): Boolean
    external fun openInput(device: Int, rate: Int): Boolean
    external fun closeOutput()
    external fun closeInput()
    external fun outputDevice(): Int
    external fun lost(): Int
    external fun tick()

    external fun play()
    external fun stop()
    external fun record()
    external fun wind(dir: Int)
    external fun locate(pos: Long)
    external fun undo(): Boolean
    external fun erase(track: Int): Boolean
    external fun exportWav(fd: Int, track: Int): Boolean
    external fun exportProgress(): Float
    external fun exportCancel()

    external fun setTrack(track: Int, fader: Float, pan: Float, mute: Boolean)
    external fun setTape(color: Float, wobble: Float)
    external fun setLevels(inputDb: Float, monitor: Float, monitorOn: Boolean, volume: Float)
    external fun setArmed(track: Int)
    external fun setSyncTrim(ms: Float)
    external fun setOutputIsSource(v: Boolean)

    external fun poll(longs: LongArray, floats: FloatArray): Int
    external fun overview(track: Int, out: FloatArray)
}
