package hr.juso.tapefour

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BlurMaskFilter
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.os.SystemClock
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

/** The whole front panel, drawn in units of 1/400 of the screen width. */
@SuppressLint("ViewConstructor")
class DeckView(context: Context, private val s: DeckState, private val act: DeckActions, private val refresh: () -> Unit) : View(context) {

    private object C {
        val body = Color.parseColor("#C6CDC3"); val bodyDark = Color.parseColor("#B3BCB1"); val edge = Color.parseColor("#94A094")
        val ink = Color.parseColor("#24302C"); val soft = Color.parseColor("#55635D"); val cream = Color.parseColor("#F3ECDB")
        val glass = Color.parseColor("#1C2523"); val lit = Color.parseColor("#CDE8D3"); val dim = Color.parseColor("#6E8A7C")
        val rec = Color.parseColor("#D4472F"); val key = Color.parseColor("#E9E6DA"); val knob = Color.parseColor("#33413C")
        val track = intArrayOf(Color.parseColor("#D9A032"), Color.parseColor("#2F857F"), Color.parseColor("#8A5A83"), Color.parseColor("#4B78B0"))
    }

    // ------------------------------------------------------------ controls

    private abstract class Control(val name: String) {
        val r = RectF()
        open fun down(x: Float, y: Float) {}
        open fun move(x: Float, y: Float) {}
        open fun up(inside: Boolean) {}
        open fun reset() {}
    }

    private inner class Button(name: String, val onDown: Boolean = false, val action: () -> Unit) : Control(name) {
        var held = false
        override fun down(x: Float, y: Float) { held = true; if (onDown) { click(); action() } }
        override fun up(inside: Boolean) { if (held && inside && !onDown) { click(); action() }; held = false }
    }

    private inner class Slider(name: String, val vertical: Boolean, val default: Float, val get: () -> Float, val set: (Float) -> Unit, val text: (Float) -> String) : Control(name) {
        private var y0 = 0f; private var v0 = 0f; private var lastTap = 0L; private var moved = false
        var value: Float
            get() = get.invoke()
            set(v) { val n = v.coerceIn(0f, 1f); if (abs(n - default) < 0.0001f && get.invoke() != n) click(); set.invoke(n); readout = "$name   ${text(n)}"; readoutUntil = SystemClock.uptimeMillis() + 1200 }
        override fun down(x: Float, y: Float) {
            val now = SystemClock.uptimeMillis()
            if (now - lastTap < 280) { value = default; lastTap = 0; y0 = Float.NaN; return }
            lastTap = now; y0 = y; v0 = value; moved = false
            readout = "$name   ${text(v0)}"; readoutUntil = now + 1200
        }
        override fun move(x: Float, y: Float) {
            if (y0.isNaN()) return
            if (!moved) { if (abs(y - y0) < 4 * u) return; moved = true; lastTap = 0; y0 = y }
            var v = v0 + (y0 - y) / (if (vertical) travel else 170 * u)
            if (abs(v - default) < 0.018f) v = default              // a soft notch
            value = v
        }
        override fun reset() { value = default }
    }

    private inner class Lanes : Control("tape position") {
        var at = -1f
        override fun down(x: Float, y: Float) { at = x }
        override fun move(x: Float, y: Float) { at = x }
        override fun up(inside: Boolean) { if (at >= 0) { act.locate((((at - r.left) / r.width()).coerceIn(0f, 1f) * span() * RATE).toLong()); click() }; at = -1f }
    }

    private var u = 1f
    private var travel = 1f
    private var readout = ""
    private var readoutUntil = 0L
    private var message = ""
    private var messageUntil = 0L

    private val source = Button("source") { if (!s.permission) act.askPermission() }
    private val output = Button("output") { act.openOutputs() }
    private val menu = Button("menu") { act.openMenu() }
    private val cassette = Button("cassette") { act.openTapes() }
    private val undo = Button("undo") { if (s.canUndo && s.busy == null && s.transport == Transport.STOP) act.undo() }
    private val lanes = Lanes()
    private val keys = listOf(
        Button("record", true) { act.record() }, Button("play", true) { act.play() }, Button("rewind", true) { act.wind(-1) },
        Button("forward", true) { act.wind(1) }, Button("stop", true) { act.stop() })
    private val monitorButton = Button("monitor on or off", true) { s.levels.monitorOn = !s.levels.monitorOn; act.levelsChanged() }
    private val knobs = listOf(
        Slider("INPUT", false, 0.5f, { (s.levels.inputDb + 24) / 48 }, { s.levels.inputDb = it * 48 - 24; act.levelsChanged() }) { signed(it * 48 - 24) },
        Slider("MONITOR", false, 0.75f, { s.levels.monitor }, { s.levels.monitor = it; act.levelsChanged() }, ::faderText),
        Slider("TAPE", false, 0.35f, { s.mix.color }, { s.mix.color = it; act.mixChanged() }) { if (it == 0f) "clean" else "${(it * 100).roundToInt()} %" },
        Slider("WOBBLE", false, 0.15f, { s.mix.wobble }, { s.mix.wobble = it; act.mixChanged() }) { if (it == 0f) "off" else "${(it * 100).roundToInt()} %" },
        Slider("VOLUME", false, 0.7f, { s.levels.volume }, { s.levels.volume = it; act.levelsChanged() }) { "${(it * 100).roundToInt()} %" })
    private val arms = List(TRACKS) { t -> Button("arm track ${t + 1}", true) { act.arm(t) } }
    private val mutes = List(TRACKS) { t -> Button("mute track ${t + 1}", true) { s.mix.mute[t] = !s.mix.mute[t]; act.mixChanged() } }
    private val pans = List(TRACKS) { t -> Slider("TRACK ${t + 1} PAN", false, 0.5f, { s.mix.pan[t] / 2 + 0.5f }, { s.mix.pan[t] = it * 2 - 1; act.mixChanged() }, ::panText) }
    private val faders = List(TRACKS) { t -> Slider("TRACK ${t + 1}", true, 0.75f, { s.mix.fader[t] }, { s.mix.fader[t] = it; act.mixChanged() }, ::faderText) }
    private val controls: List<Control> = listOf(source, output, menu, undo, lanes, monitorButton) + keys + arms + mutes + knobs + pans + faders + cassette
    private val touching = HashMap<Int, Control>()

    private val case = RectF(); private val label = RectF(); private val window = RectF(); private val lcd = RectF(); private val panel = RectF()
    private val strips = List(TRACKS) { RectF() }
    private var reelX0 = 0f; private var reelX1 = 0f; private var reelY = 0f; private var packMin = 0f; private var packMax = 0f

    // ------------------------------------------------------------ paint

    private val fontLabel: Typeface = resources.getFont(R.font.label)
    private val fontBold: Typeface = resources.getFont(R.font.bold)
    private val fontHand: Typeface = resources.getFont(R.font.hand)
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val tp = Paint(Paint.ANTI_ALIAS_FLAG or Paint.SUBPIXEL_TEXT_FLAG)
    private val path = Path()
    private val tmp = RectF()
    private var still: Bitmap? = null
    private var stillKey = ""

    private var angle0 = 0f; private var angle1 = 0f; private var lastPos = 0L; private var lastFrame = 0L
    private val inBar = FloatArray(2); private val outBar = FloatArray(2); private val trackBar = FloatArray(TRACKS)
    private var clipUntil = 0L
    private val counterText = CharArray(7)

    init {
        contentDescription = "Four track tape recorder"
        isHapticFeedbackEnabled = true
    }

    fun message(text: String) { message = text; messageUntil = SystemClock.uptimeMillis() + 4200; invalidate() }

    private fun click() { performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP) }

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) = arrange()
    override fun setPadding(l: Int, t: Int, r: Int, b: Int) { super.setPadding(l, t, r, b); if (width > 0) arrange() }

    private fun arrange() {
        val w = (width - paddingLeft - paddingRight).toFloat()
        val h = (height - paddingTop - paddingBottom).toFloat()
        if (w <= 0 || h <= 0) return
        u = min(w / 400f, h / 620f)
        val x0 = paddingLeft + (w - 400 * u) / 2; val y0 = paddingTop.toFloat()
        fun RectF.at(x: Float, y: Float, rw: Float, rh: Float) = set(x0 + x * u, y0 + y * u, x0 + (x + rw) * u, y0 + (y + rh) * u)
        val hh = h / u
        val m = 12f; val iw = 400 - 2 * m

        source.r.at(m, 4f, 190f, 40f)
        output.r.at(210f, 4f, 134f, 40f)
        menu.r.at(346f, 4f, 46f, 40f)

        val ch = (hh * 0.225f).coerceIn(112f, 206f)
        val cw = min(iw, ch * 1.86f)
        case.at(200 - cw / 2, 50f, cw, ch); cassette.r.set(case)
        label.at(200 - cw / 2 + cw * 0.05f, 50 + ch * 0.065f, cw * 0.9f, ch * 0.66f)
        window.at(200 - cw * 0.30f, 50 + ch * 0.35f, cw * 0.60f, ch * 0.29f)
        reelY = window.centerY(); reelX0 = window.left + window.height() / 2; reelX1 = window.right - window.height() / 2
        packMin = window.height() * 0.44f; packMax = window.height() * 1.12f

        var y = 50 + ch + 10
        lcd.at(m, y, iw, 92f)
        lanes.r.at(m + 132, y + 34, iw - 144, 50f)
        undo.r.at(m + iw - 74, y - 2, 74f, 36f)
        y += 92 + 8

        val kw = iw / 5
        knobs.forEachIndexed { i, k -> k.r.at(m + i * kw, y, kw, 54f) }
        monitorButton.r.at(m + kw, y + 50, kw, 26f)
        y += 78

        val keyTop = hh - 76
        panel.at(m, y, iw, keyTop - 10 - y)
        val sw = iw / 4; val sh = keyTop - 10 - y
        for (t in 0 until TRACKS) {
            val x = m + t * sw
            strips[t].at(x, y, sw, sh)
            arms[t].r.at(x, y, sw, 38f)
            pans[t].r.at(x, y + 38, sw / 2, 44f)
            mutes[t].r.at(x + sw / 2, y + 38, sw / 2, 44f)
            faders[t].r.at(x, y + 84, sw, sh - 90)
        }
        travel = max(faders[0].r.height() - 40 * u, 40 * u)

        keys.forEachIndexed { i, k -> k.r.at(m + i * iw / 5, keyTop, iw / 5, 68f) }
        still = null
        invalidate()
    }

    private fun span(): Float { val a = max(s.longest, s.position) / RATE.toFloat() * 1.12f; return (max(60f, ((a / 30).toInt() + 1) * 30f)).coerceAtMost(TAPE_SECONDS.toFloat()) }

    private fun fill(color: Int, alpha: Int = 255) = p.apply { reset(); isAntiAlias = true; style = Paint.Style.FILL; this.color = color; if (alpha != 255) this.alpha = alpha }
    private fun line(color: Int, w: Float, alpha: Int = 255) = p.apply { reset(); isAntiAlias = true; style = Paint.Style.STROKE; strokeWidth = w * u; strokeCap = Paint.Cap.ROUND; this.color = color; if (alpha != 255) this.alpha = alpha }
    private fun text(c: Canvas, t: String, x: Float, y: Float, size: Float, color: Int, face: Typeface = fontLabel, align: Paint.Align = Paint.Align.LEFT, spacing: Float = 0.04f, maxW: Float = 0f) {
        tp.typeface = face; tp.color = color; tp.textAlign = align; tp.letterSpacing = spacing; tp.textSize = size * u
        if (maxW > 0) { val w = tp.measureText(t); if (w > maxW) tp.textSize *= maxW / w }
        c.drawText(t, x, y, tp)
    }

    // ------------------------------------------------------------ the parts that never move

    private fun drawStill(): Bitmap {
        val b = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        val c = Canvas(b)
        c.drawColor(C.body)

        // cassette
        val rr = 9 * u
        p.reset(); p.isAntiAlias = true; p.color = Color.BLACK; p.alpha = 70; p.maskFilter = BlurMaskFilter(7 * u, BlurMaskFilter.Blur.NORMAL)
        tmp.set(case); tmp.offset(0f, 4 * u); c.drawRoundRect(tmp, rr, rr, p)
        fill(C.ink).shader = LinearGradient(0f, case.top, 0f, case.bottom, Color.parseColor("#3A4844"), Color.parseColor("#26322E"), Shader.TileMode.CLAMP)
        c.drawRoundRect(case, rr, rr, p)
        tmp.set(case); tmp.inset(1.2f * u, 1.2f * u); c.drawRoundRect(tmp, rr, rr, line(Color.WHITE, 0.8f, 40))
        for (sx in floatArrayOf(case.left + 9 * u, case.right - 9 * u)) for (sy in floatArrayOf(case.top + 9 * u, case.bottom - 9 * u)) {
            c.drawCircle(sx, sy, 3.1f * u, fill(Color.parseColor("#141B19"))); c.drawLine(sx - 1.7f * u, sy - 1.2f * u, sx + 1.7f * u, sy + 1.2f * u, line(C.soft, 1f))
        }
        val lh = case.height()                                      // the raised part around the heads
        path.reset(); path.moveTo(case.centerX() - lh * 0.62f, case.bottom - 1.5f * u); path.lineTo(case.centerX() - lh * 0.55f, case.bottom - lh * 0.2f)
        path.lineTo(case.centerX() + lh * 0.55f, case.bottom - lh * 0.2f); path.lineTo(case.centerX() + lh * 0.62f, case.bottom - 1.5f * u); path.close()
        c.drawPath(path, fill(Color.WHITE, 14)); c.drawPath(path, line(Color.BLACK, 1f, 90))
        for (k in intArrayOf(-2, -1, 1, 2)) c.drawCircle(case.centerX() + k * lh * 0.2f, case.bottom - lh * (if (abs(k) == 2) 0.075f else 0.1f), lh * (if (abs(k) == 2) 0.026f else 0.034f), fill(C.body))

        fill(C.cream); c.drawRoundRect(label, 5 * u, 5 * u, p)
        c.save(); path.reset(); path.addRoundRect(label, 5 * u, 5 * u, Path.Direction.CW); c.clipPath(path)
        val bandTop = label.top + label.height() * 0.36f; val bh = label.height() * 0.135f
        for (t in 0 until TRACKS) c.drawRect(label.left, bandTop + t * bh, label.right, bandTop + (t + 1) * bh, fill(C.track[t]))
        c.restore()
        val ly = label.top + label.height() * 0.275f
        c.drawLine(label.left + 34 * u, ly + 2 * u, label.right - 12 * u, ly + 2 * u, line(C.ink, 0.7f, 70))
        tmp.set(label.left + 9 * u, ly - 14 * u, label.left + 26 * u, ly + 3 * u)
        c.drawRoundRect(tmp, 3 * u, 3 * u, line(C.ink, 1.3f)); text(c, "A", tmp.centerX(), tmp.bottom - 3.6f * u, 14f, C.ink, fontBold, Paint.Align.CENTER, 0f)
        text(c, s.tapeName, label.left + 38 * u, ly - 1 * u, min(27f, label.height() / u * 0.25f), C.ink, fontHand, spacing = 0.01f, maxW = label.width() - 60 * u)
        text(c, "C30", label.right - 10 * u, label.bottom - 4.5f * u, 10f, C.ink, fontBold, Paint.Align.RIGHT)
        text(c, "4 TRACK", label.left + 10 * u, label.bottom - 4.5f * u, 10f, C.ink, fontBold)
        tmp.set(window); tmp.inset(-7 * u, -7 * u)
        c.drawRoundRect(tmp, tmp.height() / 2, tmp.height() / 2, fill(C.cream))

        // display
        fill(C.glass); c.drawRoundRect(lcd, 8 * u, 8 * u, p)
        c.drawRoundRect(lcd, 8 * u, 8 * u, line(C.edge, 1.4f))

        // knobs
        val names = arrayOf("INPUT", "", "TAPE", "WOBBLE", "VOLUME")
        knobs.forEachIndexed { i, k -> knobBase(c, k.r.centerX(), k.r.centerY() + 1 * u, 21f); if (names[i].isNotEmpty()) text(c, names[i], k.r.centerX(), k.r.bottom + 14 * u, 13f, C.ink, align = Paint.Align.CENTER) }

        // channel strips
        fill(C.bodyDark); c.drawRoundRect(panel, 9 * u, 9 * u, p); c.drawRoundRect(panel, 9 * u, 9 * u, line(C.edge, 1f, 150))
        for (t in 0 until TRACKS) {
            val r = strips[t]
            if (t > 0) c.drawLine(r.left, r.top + 10 * u, r.left, r.bottom - 10 * u, line(C.edge, 1f, 170))
            text(c, "${t + 1}", r.left + 16 * u, arms[t].r.centerY() + 9 * u, 25f, C.track[t], fontBold, spacing = 0f)
            knobBase(c, pans[t].r.centerX() + 3 * u, pans[t].r.centerY() - 2 * u, 14f)
            text(c, "L", pans[t].r.centerX() - 13 * u, pans[t].r.bottom, 9f, C.soft, fontBold, Paint.Align.CENTER, 0f)
            text(c, "R", pans[t].r.centerX() + 19 * u, pans[t].r.bottom, 9f, C.soft, fontBold, Paint.Align.CENTER, 0f)
            val f = faders[t].r; val fx = faderX(t); val top = f.top + 20 * u
            for (mark in floatArrayOf(1f, 0.875f, 0.75f, 0.6f, 0.45f, 0.3f, 0.15f, 0f)) {
                val my = top + (1 - mark) * travel; val zero = mark == 0.75f
                c.drawLine(fx - (if (zero) 19 else 14) * u, my, fx + (if (zero) 19 else 14) * u, my, line(if (zero) C.ink else C.soft, if (zero) 1.6f else 0.9f, if (zero) 230 else 130))
            }
            tmp.set(fx - 2.6f * u, top - 5 * u, fx + 2.6f * u, top + travel + 5 * u); c.drawRoundRect(tmp, 3 * u, 3 * u, fill(C.glass))
            meterRect(t, tmp); tmp.inset(-1.5f * u, -1.5f * u); c.drawRoundRect(tmp, 3 * u, 3 * u, fill(C.glass))
        }

        // key bed
        tmp.set(keys.first().r.left - 3 * u, keys.first().r.top - 3 * u, keys.last().r.right + 3 * u, keys.last().r.bottom + 3 * u)
        c.drawRoundRect(tmp, 9 * u, 9 * u, fill(C.glass))
        return b
    }

    private fun faderX(t: Int) = strips[t].left + strips[t].width() * 0.42f
    private fun meterRect(t: Int, out: RectF) { val f = faders[t].r; val x = strips[t].left + strips[t].width() * 0.80f; out.set(x, f.top + 15 * u, x + 6 * u, f.top + 25 * u + travel) }

    private fun knobBase(c: Canvas, x: Float, y: Float, r: Float) {
        p.reset(); p.isAntiAlias = true; p.color = Color.BLACK; p.alpha = 80; p.maskFilter = BlurMaskFilter(3.5f * u, BlurMaskFilter.Blur.NORMAL); c.drawCircle(x, y + 2.5f * u, r * u, p)
        for (i in 0..10) { val a = Math.toRadians(135.0 + 27 * i); val r0 = (r + 3.2f) * u; val r1 = (r + 5.4f) * u
            c.drawLine(x + r0 * cos(a).toFloat(), y + r0 * sin(a).toFloat(), x + r1 * cos(a).toFloat(), y + r1 * sin(a).toFloat(), line(C.soft, 1f, 170)) }
        c.drawCircle(x, y, r * u, fill(C.knob))
        p.shader = RadialGradient(x - r * 0.3f * u, y - r * 0.45f * u, r * 1.25f * u, Color.parseColor("#60716A"), C.knob, Shader.TileMode.CLAMP)
        c.drawCircle(x, y, r * 0.8f * u, p)
    }

    private fun knobPointer(c: Canvas, x: Float, y: Float, r: Float, v: Float, color: Int = C.cream) {
        val a = Math.toRadians(135.0 + 270 * v); val r0 = r * 0.38f * u; val r1 = r * 0.86f * u
        c.drawLine(x + r0 * cos(a).toFloat(), y + r0 * sin(a).toFloat(), x + r1 * cos(a).toFloat(), y + r1 * sin(a).toFloat(), line(color, r * 0.15f))
    }

    // ------------------------------------------------------------ every frame

    override fun onDraw(c: Canvas) {
        refresh()
        if (width == 0) return
        val now = SystemClock.uptimeMillis()
        val dt = min((now - lastFrame) / 1000f, 0.1f); lastFrame = now
        if (still == null || stillKey != s.tapeName) { still = drawStill(); stillKey = s.tapeName }
        c.drawBitmap(still!!, 0f, 0f, null)
        ballistics(dt)

        drawHeader(c)
        drawReels(c)
        drawDisplay(c, now)
        drawKnobs(c)
        for (t in 0 until TRACKS) drawStrip(c, t, now)
        drawKeys(c, now)

        val lively = s.transport != Transport.STOP || touching.isNotEmpty() || s.busy != null || inBar[0] + inBar[1] + outBar[0] + outBar[1] > 0.01f || now < messageUntil || now < readoutUntil
        if (lively) postInvalidateOnAnimation() else postInvalidateDelayed(90)
    }

    private fun ballistics(dt: Float) {
        val fall = dt * 1.5f
        fun step(bar: FloatArray, i: Int, peak: Float) { val v = meter(peak); bar[i] = if (v > bar[i]) v else max(bar[i] - fall, v) }
        for (i in 0..1) { step(inBar, i, s.inPeak[i]); step(outBar, i, s.outPeak[i]) }
        for (t in 0 until TRACKS) step(trackBar, t, if (s.mix.armed == t && (s.recording || s.transport == Transport.STOP)) max(s.inPeak[0], s.inPeak[1]) else s.trackPeak[t])
        if (max(s.inPeak[0], s.inPeak[1]) >= 0.99f) clipUntil = SystemClock.uptimeMillis() + 900
    }

    private fun drawHeader(c: Canvas) {
        val r = source.r; val on = s.inputLive
        val lx = r.left + 8 * u; val cy = r.centerY()
        c.drawCircle(lx, cy, 6 * u, fill(C.soft, 90)); c.drawCircle(lx, cy, 4.4f * u, fill(if (on) Color.parseColor("#3FA36B") else if (s.sourceName != null) C.track[0] else C.edge))
        val name = when { !s.permission -> "ALLOW AUDIO INPUT"; s.sourceName != null -> s.sourceName!!.uppercase(); else -> "NO SYNTH" }
        text(c, name, lx + 12 * u, cy + (if (on) -1 else 5) * u, 15f, C.ink, fontBold, maxW = r.width() - 30 * u)
        if (on) for (i in 0..1) {                                  // input level
            val y = cy + (5.5f + i * 5) * u; val x = lx + 12 * u; val w = 128 * u
            c.drawLine(x, y, x + w, y, line(C.edge, 2.6f, 170))
            if (inBar[i] > 0.01f) c.drawLine(x, y, x + w * inBar[i], y, line(if (inBar[i] > 0.93f) C.rec else C.track[1], 2.6f))
        }
        val o = output.r
        tmp.set(o.left, cy - 14 * u, o.right, cy + 14 * u)
        c.drawRoundRect(tmp, 14 * u, 14 * u, if (output.held) fill(C.edge) else fill(C.bodyDark))
        val ix = o.left + 13 * u; path.reset(); path.moveTo(ix, cy - 3 * u); path.lineTo(ix + 4 * u, cy - 3 * u); path.lineTo(ix + 9 * u, cy - 7 * u); path.lineTo(ix + 9 * u, cy + 7 * u); path.lineTo(ix + 4 * u, cy + 3 * u); path.lineTo(ix, cy + 3 * u); path.close()
        c.drawPath(path, fill(if (s.outputProblem) C.rec else C.ink))
        text(c, (if (s.outputProblem) "FEEDBACK MUTED" else s.outputName.uppercase()), ix + 15 * u, cy + 5 * u, 14f, C.ink, maxW = o.right - ix - 25 * u)
        for (i in -1..1) c.drawCircle(menu.r.centerX() + 4 * u, cy + i * 6.5f * u, 2.1f * u, fill(C.ink))
    }

    private fun drawReels(c: Canvas) {
        val full = TAPE_SECONDS.toFloat() * RATE; val x = (s.position / full).coerceIn(0f, 1f)
        fun pack(k: Float) = sqrt(packMin * packMin + (packMax * packMax - packMin * packMin) * k)
        val r0 = pack(1 - x); val r1 = pack(x)
        val moved = (s.position - lastPos).toFloat() / RATE; lastPos = s.position
        if (abs(moved) < 20) { val v = moved * window.height() * 1.15f; angle0 = (angle0 - v / r0) % (2 * PI.toFloat()); angle1 = (angle1 - v / r1) % (2 * PI.toFloat()) }
        c.save(); path.reset(); path.addRoundRect(window, window.height() / 2, window.height() / 2, Path.Direction.CW); c.clipPath(path)
        c.drawRect(window, fill(Color.parseColor("#7E8A84")))
        for ((cx, rad) in arrayOf(reelX0 to r0, reelX1 to r1)) {
            c.drawCircle(cx, reelY, rad, fill(Color.parseColor("#3B2C27")))
            var k = packMin + 3 * u; while (k < rad) { c.drawCircle(cx, reelY, k, line(Color.WHITE, 0.6f, 16)); k += 4.5f * u }
        }
        c.drawRect(window, p.apply { reset(); shader = LinearGradient(0f, window.top, 0f, window.bottom, intArrayOf(0x40FFFFFF, 0x08FFFFFF, 0x30000000), null, Shader.TileMode.CLAMP) })
        c.restore()
        c.drawRoundRect(window, window.height() / 2, window.height() / 2, line(C.ink, 1.6f))
        hub(c, reelX0, angle0); hub(c, reelX1, angle1)
    }

    private fun hub(c: Canvas, x: Float, a: Float) {
        val r = window.height() * 0.40f
        c.drawCircle(x, reelY, r, fill(C.cream)); c.drawCircle(x, reelY, r * 0.66f, fill(C.glass))
        for (i in 0 until 6) { val b = a + i * PI.toFloat() / 3; c.drawLine(x + r * 0.68f * cos(b), reelY + r * 0.68f * sin(b), x + r * 0.42f * cos(b), reelY + r * 0.42f * sin(b), line(C.cream, r / u * 0.17f).apply { strokeCap = Paint.Cap.BUTT }) }
        c.drawCircle(x, reelY, r * 0.16f, fill(C.edge))
    }

    private fun drawDisplay(c: Canvas, now: Long) {
        val l = lcd
        val hot = s.recording
        val blink = now % 900 < 550
        // status line
        val st = when {
            now < readoutUntil -> readout
            s.busy != null -> s.busy!!.uppercase() + if (s.busyProgress >= 0) "   ${(s.busyProgress * 100).roundToInt()} %" else ""
            now < messageUntil -> message
            hot -> "RECORDING TRACK ${s.recordingTrack + 1}"
            now < clipUntil -> "INPUT TOO LOUD, TURN INPUT DOWN"
            !s.permission -> "TAP HERE TO ALLOW AUDIO INPUT"
            s.sourceName == null -> "CONNECT THE FM-1 WITH A USB CABLE"
            !s.inputLive -> "WAITING FOR ${s.sourceName!!.uppercase()}"
            s.transport == Transport.PLAY -> "PLAY"
            s.transport == Transport.REWIND -> "REWIND"
            s.transport == Transport.FORWARD -> "FAST FORWARD"
            else -> "READY   REC GOES TO TRACK ${s.mix.armed + 1}"
        }
        val showUndo = s.canUndo && s.transport == Transport.STOP && s.busy == null
        if (hot && blink) c.drawCircle(l.left + 16 * u, l.top + 17 * u, 4.6f * u, fill(C.rec))
        text(c, st, l.left + (if (hot) 27 else 12) * u, l.top + 22.5f * u, 15.5f, if (hot) Color.parseColor("#FF9A83") else C.lit, maxW = l.width() - (if (showUndo) 92 else 36) * u)
        if (showUndo) {
            tmp.set(undo.r.left + 12 * u, l.top + 6 * u, l.right - 8 * u, l.top + 28 * u)
            c.drawRoundRect(tmp, 5 * u, 5 * u, if (undo.held) fill(C.lit) else line(C.dim, 1.2f)); text(c, "UNDO", tmp.centerX(), tmp.bottom - 6 * u, 13.5f, if (undo.held) C.glass else C.lit, align = Paint.Align.CENTER)
        }
        // counter
        val tenths = s.position * 10 / RATE; val sec = tenths / 10
        counterText[0] = '0' + ((sec / 600) % 10).toInt(); counterText[1] = '0' + ((sec / 60) % 10).toInt(); counterText[2] = ':'
        counterText[3] = '0' + ((sec % 60) / 10).toInt(); counterText[4] = '0' + (sec % 10).toInt(); counterText[5] = '.'; counterText[6] = '0' + (tenths % 10).toInt()
        tp.typeface = fontLabel; tp.textSize = 42 * u; tp.letterSpacing = 0f; tp.textAlign = Paint.Align.CENTER; tp.color = if (hot) Color.parseColor("#FF9A83") else C.lit
        var x = l.left + 11 * u
        for (i in counterText.indices) { val w = (if (i == 2 || i == 5) 8.5f else 18.2f) * u; c.drawText(counterText, i, 1, x + w / 2, l.top + 73 * u, tp); x += w }

        // the four tracks
        val r = lanes.r; val span = span(); val lh = r.height() / TRACKS; val bins = (span * BINS_PER_SECOND).toInt(); val cols = (r.width() / (2.4f * u)).toInt()
        for (t in 0 until TRACKS) {
            val y = r.top + (t + 0.5f) * lh
            c.drawLine(r.left, y, r.right, y, line(if (t == s.mix.armed) C.lit else C.dim, 0.8f, if (t == s.mix.armed) 150 else 90))
            val o = s.overview[t]; val col = lighten(C.track[t])
            line(col, 1.6f, if (s.mix.mute[t]) 80 else 255)
            for (k in 0 until cols) {
                val b0 = k * bins / cols; val b1 = max((k + 1) * bins / cols, b0 + 1); var m = 0f
                for (b in b0 until min(b1, o.size)) m = max(m, o[b])
                if (m > 0.0005f) { val h = max(meter(m).pow(1.6f) * lh * 0.42f, 0.4f * u); val px = r.left + (k + 0.5f) * r.width() / cols; c.drawLine(px, y - h, px, y + h, p) }
            }
        }
        val ph = r.left + (if (lanes.at >= 0) (lanes.at - r.left).coerceIn(0f, r.width()) else (s.position / RATE.toFloat() / span * r.width()).coerceIn(0f, r.width()))
        c.drawLine(ph, r.top - 2 * u, ph, r.bottom + 2 * u, line(if (hot) C.rec else C.cream, 1.6f))
    }

    private fun drawKnobs(c: Canvas) {
        knobs.forEachIndexed { i, k -> knobPointer(c, k.r.centerX(), k.r.centerY() + 1 * u, 21f, k.value, if (i == 1 && !s.levels.monitorOn) C.edge else C.cream) }
        val b = monitorButton.r; val on = s.levels.monitorOn
        tmp.set(b.left + 1 * u, b.top + 3 * u, b.right - 1 * u, b.top + 22 * u)
        c.drawRoundRect(tmp, 9.5f * u, 9.5f * u, if (on) fill(C.track[1]) else line(C.soft, 1.2f))
        text(c, if (on) "MONITOR" else "MON OFF", tmp.centerX(), tmp.bottom - 5 * u, 13f, if (on) Color.WHITE else C.ink, align = Paint.Align.CENTER)
    }

    private fun drawStrip(c: Canvas, t: Int, now: Long) {
        // record select
        val a = arms[t].r; val armed = s.mix.armed == t; val ax = a.right - 25 * u
        c.drawCircle(ax, a.centerY() + 1 * u, 11.5f * u, fill(C.key)); c.drawCircle(ax, a.centerY() + 1 * u, 11.5f * u, line(C.edge, 1f))
        val hot = armed && (!s.recording || now % 900 < 550)
        c.drawCircle(ax, a.centerY() + 1 * u, 6.4f * u, if (hot) fill(C.rec) else line(C.rec, 1.4f, 150))
        // pan and mute
        knobPointer(c, pans[t].r.centerX() + 3 * u, pans[t].r.centerY() - 2 * u, 14f, pans[t].value)
        val m = mutes[t].r; val muted = s.mix.mute[t]
        tmp.set(m.left + 3 * u, m.centerY() - 14 * u, m.right - 9 * u, m.centerY() + 10 * u)
        c.drawRoundRect(tmp, 5 * u, 5 * u, fill(if (muted) C.ink else C.key)); if (!muted) c.drawRoundRect(tmp, 5 * u, 5 * u, line(C.edge, 1f))
        text(c, "MUTE", tmp.centerX(), tmp.centerY() + 4.6f * u, 13f, if (muted) C.cream else C.ink, align = Paint.Align.CENTER, spacing = 0.02f)
        // meter
        meterRect(t, tmp); val mt = tmp.top; val mb = tmp.bottom; val lvl = trackBar[t]
        if (lvl > 0.01f) {
            tmp.top = mb - (mb - mt) * lvl; c.drawRoundRect(tmp, 2 * u, 2 * u, fill(lighten(C.track[t])))
            if (lvl > 0.93f) { tmp.set(tmp.left, mt, tmp.right, mt + (mb - mt) * 0.07f); c.drawRoundRect(tmp, 2 * u, 2 * u, fill(C.rec)) }
        }
        // fader cap
        val f = faders[t]; val fx = faderX(t); val y = f.r.top + 20 * u + (1 - f.value) * travel
        tmp.set(fx - 16 * u, y - 11 * u, fx + 16 * u, y + 11 * u); val sh = RectF(tmp); sh.offset(0f, 2.5f * u)
        c.drawRoundRect(sh, 4 * u, 4 * u, fill(Color.BLACK, 60))
        c.drawRoundRect(tmp, 4 * u, 4 * u, fill(C.key)); c.drawRoundRect(tmp, 4 * u, 4 * u, line(C.edge, 1f))
        c.drawRect(tmp.left + 1 * u, y - 2 * u, tmp.right - 1 * u, y + 2 * u, fill(C.track[t], if (muted) 110 else 255))
    }

    private fun drawKeys(c: Canvas, now: Long) {
        keys.forEachIndexed { i, k ->
            val down = k.held || when (i) { 0 -> s.recording; 1 -> s.transport == Transport.PLAY; 2 -> s.transport == Transport.REWIND; 3 -> s.transport == Transport.FORWARD; else -> false }
            val d = if (down) 5 * u else 0f
            tmp.set(k.r.left + 1.5f * u, k.r.top + d, k.r.right - 1.5f * u, k.r.bottom - 1 * u)
            c.drawRoundRect(tmp, 6 * u, 6 * u, fill(if (i == 0) Color.parseColor("#9E3322") else Color.parseColor("#B9B8AB")))
            tmp.bottom -= if (down) 2 * u else 7 * u
            c.drawRoundRect(tmp, 6 * u, 6 * u, fill(if (i == 0) (if (s.recording) Color.parseColor("#F0583D") else C.rec) else if (down) Color.parseColor("#D8D6C8") else C.key))
            val x = tmp.centerX(); val y = tmp.centerY() - 1 * u; val g = 9.5f * u
            fill(if (i == 0) Color.WHITE else C.ink); path.reset()
            fun tri(cx: Float, dir: Int) { path.moveTo(cx - dir * g * 0.62f, y - g * 0.92f); path.lineTo(cx + dir * g * 0.85f, y); path.lineTo(cx - dir * g * 0.62f, y + g * 0.92f); path.close() }
            when (i) {
                0 -> c.drawCircle(x, y, g * 0.88f, p)
                1 -> { tri(x, 1); c.drawPath(path, p) }
                2 -> { tri(x - g * 0.72f, -1); tri(x + g * 0.72f, -1); c.drawPath(path, p) }
                3 -> { tri(x - g * 0.72f, 1); tri(x + g * 0.72f, 1); c.drawPath(path, p) }
                4 -> c.drawRoundRect(x - g * 0.82f, y - g * 0.82f, x + g * 0.82f, y + g * 0.82f, 1.5f * u, 1.5f * u, p)
            }
        }
    }

    // ------------------------------------------------------------ touch

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val i = e.actionIndex; val id = e.getPointerId(i)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val x = e.getX(i); val y = e.getY(i)
                val hit = if (!s.permission && lcd.contains(x, y)) source else controls.firstOrNull { it.r.contains(x, y) && !(it === undo && !s.canUndo) }
                if (hit != null && hit !in touching.values) { touching[id] = hit; hit.down(x, y) }
            }
            MotionEvent.ACTION_MOVE -> for (k in 0 until e.pointerCount) touching[e.getPointerId(k)]?.move(e.getX(k), e.getY(k))
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> touching.remove(id)?.let { it.up(it.r.contains(e.getX(i), e.getY(i)) || it === source) }
            MotionEvent.ACTION_CANCEL -> { touching.values.forEach { if (it is Lanes) it.at = -1f; it.up(false) }; touching.clear() }
        }
        invalidate()
        return true
    }

    companion object {
        /** -54 .. 0 dBFS on 0 .. 1 */
        fun meter(peak: Float) = if (peak <= 0.002f) 0f else ((20 * log10(peak) + 54) / 54).coerceIn(0f, 1f)
        fun signed(db: Float): String { val v = (db * 10).roundToInt() / 10f; return (if (v > 0) "+" else "") + "%.1f dB".format(java.util.Locale.US, v) }
        /** Same law as faderDb() in the engine. */
        fun faderText(v: Float) = if (v <= 0.001f) "off" else signed(if (v >= 0.75f) (v - 0.75f) * 24 else -60 * (1 - v / 0.75f).pow(1.4f))
        fun panText(v: Float): String { val p = ((v * 2 - 1) * 100).roundToInt(); return if (p == 0) "centre" else if (p < 0) "left ${-p}" else "right $p" }
        private fun lighten(c: Int) = Color.rgb((Color.red(c) * 0.78f + 56).toInt(), (Color.green(c) * 0.78f + 56).toInt(), (Color.blue(c) * 0.78f + 56).toInt())
    }
}
