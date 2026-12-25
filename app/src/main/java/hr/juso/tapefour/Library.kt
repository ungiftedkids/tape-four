package hr.juso.tapefour

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

class TapeInfo(val dir: File, val name: String, val seconds: Long)

/** The shelf of cassettes: one folder each, with the audio written by the engine and a small mix.json next to it. */
class Library(context: Context) {
    private val root = File(context.filesDir, "tapes").apply { mkdirs() }
    private val prefs = context.getSharedPreferences("deck", Context.MODE_PRIVATE)

    fun list(): List<TapeInfo> = root.listFiles { f -> f.isDirectory }.orEmpty().sortedByDescending { it.name }.map { TapeInfo(it, nameOf(it), seconds(it)) }

    fun last(): File = prefs.getString("last", null)?.let { File(root, it) }?.takeIf { it.isDirectory } ?: list().firstOrNull()?.dir ?: create()

    fun remember(dir: File) = prefs.edit().putString("last", dir.name).apply()

    fun create(): File {
        val taken = list().map { it.name }.toSet()
        val name = generateSequence(1) { it + 1 }.map { "Tape $it" }.first { it !in taken }
        val dir = File(root, "t%013d".format(System.currentTimeMillis())).apply { mkdirs() }
        save(dir, name, Mix())
        return dir
    }

    fun delete(dir: File) { dir.deleteRecursively() }

    fun load(dir: File, mix: Mix): String {
        val j = read(dir)
        val fresh = Mix()
        for (t in 0 until TRACKS) {
            val o = j.optJSONArray("tracks")?.optJSONObject(t)
            mix.fader[t] = o.num("fader", fresh.fader[t]).coerceIn(0f, 1f)
            mix.pan[t] = o.num("pan", 0f).coerceIn(-1f, 1f)
            mix.mute[t] = o?.optBoolean("mute") ?: false
        }
        mix.color = j.num("color", fresh.color).coerceIn(0f, 1f)
        mix.wobble = j.num("wobble", fresh.wobble).coerceIn(0f, 1f)
        mix.armed = j.optInt("armed", 0).coerceIn(0, TRACKS - 1)
        return nameOf(dir)
    }

    fun save(dir: File, name: String, mix: Mix) {
        val tracks = JSONArray()
        for (t in 0 until TRACKS) tracks.put(JSONObject().put("fader", mix.fader[t].toDouble()).put("pan", mix.pan[t].toDouble()).put("mute", mix.mute[t]))
        val j = JSONObject().put("name", name).put("tracks", tracks).put("color", mix.color.toDouble()).put("wobble", mix.wobble.toDouble()).put("armed", mix.armed)
        val tmp = File(dir, "mix.tmp")
        runCatching { tmp.writeText(j.toString()); tmp.renameTo(File(dir, "mix.json")) }
    }

    fun loadLevels(l: Levels) {
        l.inputDb = prefs.getFloat("inputDb", l.inputDb)
        l.monitor = prefs.getFloat("monitor", l.monitor)
        l.monitorOn = prefs.getBoolean("monitorOn", l.monitorOn)
        l.volume = prefs.getFloat("volume", l.volume)
        l.syncMs = prefs.getFloat("syncMs", l.syncMs)
    }

    fun saveLevels(l: Levels) = prefs.edit().putFloat("inputDb", l.inputDb).putFloat("monitor", l.monitor).putBoolean("monitorOn", l.monitorOn)
        .putFloat("volume", l.volume).putFloat("syncMs", l.syncMs).apply()

    private fun read(dir: File) = runCatching { JSONObject(File(dir, "mix.json").readText()) }.getOrElse { JSONObject() }
    private fun nameOf(dir: File) = read(dir).optString("name").ifBlank { "Tape" }
    private fun seconds(dir: File) = runCatching { File(dir, "ends.txt").readText().trim().split(' ').maxOf { it.toLong() } / RATE }.getOrDefault(0L)
    private fun JSONObject?.num(key: String, default: Float) = this?.optDouble(key, default.toDouble())?.toFloat()?.takeIf { it.isFinite() } ?: default
}
