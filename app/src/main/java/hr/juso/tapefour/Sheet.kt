package hr.juso.tapefour

import android.app.Activity
import android.app.Dialog
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.content.res.ColorStateList
import android.text.InputType
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView

/** A plain list that slides up from the bottom. */
class Sheet(private val a: Activity, title: String) {
    private val d = Dialog(a, R.style.Sheet)
    private val dp = a.resources.displayMetrics.density
    private val list = LinearLayout(a).apply { orientation = LinearLayout.VERTICAL; setPadding(0, px(18), 0, px(14)) }
    private val ink = Color.parseColor("#24302C")
    private val bold = a.resources.getFont(R.font.bold)

    init { list.addView(TextView(a).apply { text = title; typeface = bold; textSize = 24f; setTextColor(ink); setPadding(px(22), 0, px(22), px(8)) }) }

    private fun px(v: Int) = (v * dp).toInt()

    fun note(text: String) = apply { list.addView(TextView(a).apply { this.text = text; textSize = 14.5f; setLineSpacing(0f, 1.15f); setTextColor(Color.parseColor("#55635D")); setPadding(px(22), px(2), px(22), px(10)) }) }

    fun row(title: String, detail: String = "", danger: Boolean = false, close: Boolean = true, action: () -> Unit) = apply {
        list.addView(LinearLayout(a).apply {
            orientation = LinearLayout.VERTICAL
            minimumHeight = px(54); gravity = Gravity.CENTER_VERTICAL
            setPadding(px(22), px(8), px(22), px(8))
            background = RippleDrawable(ColorStateList.valueOf(0x2224302C), null, GradientDrawable().apply { setColor(Color.WHITE) })
            addView(TextView(a).apply { text = title; textSize = 17f; setTextColor(if (danger) Color.parseColor("#B93A25") else ink) })
            if (detail.isNotEmpty()) addView(TextView(a).apply { text = detail; textSize = 13.5f; setTextColor(Color.parseColor("#55635D")) })
            setOnClickListener { if (close) d.dismiss(); action() }
        })
    }

    fun slider(min: Int, max: Int, value: Int, describe: (Int) -> String, changed: (Int) -> Unit) = apply {
        val t = TextView(a).apply { text = describe(value); textSize = 17f; setTextColor(ink); setPadding(px(22), px(6), px(22), px(2)) }
        list.addView(t)
        list.addView(SeekBar(a).apply {
            this.max = max - min; progress = value - min; setPadding(px(30), px(14), px(30), px(18))
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(b: SeekBar, p: Int, u: Boolean) { t.text = describe(p + min); changed(p + min) }
                override fun onStartTrackingTouch(b: SeekBar) {}
                override fun onStopTrackingTouch(b: SeekBar) {}
            })
        })
    }

    fun input(value: String, done: (String) -> Unit) = apply {
        val e = EditText(a).apply { setText(value); setSelectAllOnFocus(true); isSingleLine = true; inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES; textSize = 19f; setTextColor(ink) }
        list.addView(LinearLayout(a).apply { setPadding(px(18), px(4), px(18), px(4)); addView(e, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT)) })
        e.setOnEditorActionListener { _, _, _ -> d.dismiss(); done(e.text.toString()); true }
        row("Save") { done(e.text.toString()) }
        e.requestFocus()
        d.window?.setSoftInputMode(android.view.WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE or android.view.WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
    }

    fun show() {
        d.setContentView(ScrollView(a).apply {
            isVerticalScrollBarEnabled = false
            background = GradientDrawable().apply { setColor(Color.parseColor("#F3ECDB")); val r = 18 * dp; cornerRadii = floatArrayOf(r, r, r, r, 0f, 0f, 0f, 0f) }
            clipToOutline = true
            addView(list, android.widget.FrameLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))
        })
        d.window?.run { setGravity(Gravity.BOTTOM); setLayout(MATCH_PARENT, WRAP_CONTENT); decorView.setPadding(0, 0, 0, 0) }
        d.show()
    }

}
