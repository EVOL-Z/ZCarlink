package com.zcarlink.bridge

import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.widget.LinearLayout
import android.widget.Switch
import android.widget.TextView

/**
 * CarLife+ 风格车载驾驶舱配色与 UI 构建器
 * 支持深邃夜色 / 清朗日间两套完整主题，纯原生绘制零外部资源开销。
 */
object CarUiHelper {

    data class Palette(
        val bgMain: Int,
        val bgDock: Int,
        val bgCard: Int,
        val bgCardAlt: Int,
        val borderCard: Int,
        val textPrimary: Int,
        val textSecondary: Int,
        val accentBlue: Int,
        val accentCyan: Int,
        val accentGreen: Int,
        val accentAmber: Int,
        val accentRed: Int
    )

    fun palette(isDark: Boolean): Palette = if (isDark) {
        Palette(
            bgMain = Color.parseColor("#0A0F1C"),
            bgDock = Color.parseColor("#0F172A"),
            bgCard = Color.parseColor("#141D2F"),
            bgCardAlt = Color.parseColor("#1E293B"),
            borderCard = Color.parseColor("#24324A"),
            textPrimary = Color.parseColor("#F8FAFC"),
            textSecondary = Color.parseColor("#94A3B8"),
            accentBlue = Color.parseColor("#2563EB"),
            accentCyan = Color.parseColor("#38BDF8"),
            accentGreen = Color.parseColor("#10B981"),
            accentAmber = Color.parseColor("#F59E0B"),
            accentRed = Color.parseColor("#EF4444")
        )
    } else {
        Palette(
            bgMain = Color.parseColor("#F1F5F9"),
            bgDock = Color.parseColor("#FFFFFF"),
            bgCard = Color.parseColor("#FFFFFF"),
            bgCardAlt = Color.parseColor("#E2E8F0"),
            borderCard = Color.parseColor("#CBD5E1"),
            textPrimary = Color.parseColor("#0F172A"),
            textSecondary = Color.parseColor("#475569"),
            accentBlue = Color.parseColor("#2563EB"),
            accentCyan = Color.parseColor("#0284C7"),
            accentGreen = Color.parseColor("#059669"),
            accentAmber = Color.parseColor("#D97706"),
            accentRed = Color.parseColor("#DC2626")
        )
    }

    fun dp(ctx: Context, value: Int): Int =
        TypedValue.applyDimension(
            TypedValue.COMPLEX_UNIT_DIP,
            value.toFloat(),
            ctx.resources.displayMetrics
        ).toInt()

    fun roundRect(
        ctx: Context,
        fillColor: Int,
        radiusDp: Int = 16,
        strokeColor: Int = Color.TRANSPARENT,
        strokeWidthDp: Int = 0
    ): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(ctx, radiusDp).toFloat()
        setColor(fillColor)
        if (strokeWidthDp > 0) {
            setStroke(dp(ctx, strokeWidthDp), strokeColor)
        }
    }

    fun gradientCard(
        ctx: Context,
        startColor: Int,
        endColor: Int,
        radiusDp: Int = 18
    ): GradientDrawable = GradientDrawable(
        GradientDrawable.Orientation.TL_BR,
        intArrayOf(startColor, endColor)
    ).apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(ctx, radiusDp).toFloat()
    }

    fun makeCard(ctx: Context, p: Palette, padDp: Int = 16): LinearLayout =
        LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            val pad = dp(ctx, padDp)
            setPadding(pad, pad, pad, pad)
            background = roundRect(ctx, p.bgCard, 16, p.borderCard, 1)
        }

    fun makePillButton(
        ctx: Context,
        text: String,
        bgColor: Int,
        textColor: Int = Color.WHITE,
        radiusDp: Int = 12,
        onClick: () -> Unit
    ): TextView = TextView(ctx).apply {
        this.text = text
        this.textSize = 14f
        setTextColor(textColor)
        gravity = Gravity.CENTER
        setPadding(dp(ctx, 16), dp(ctx, 12), dp(ctx, 16), dp(ctx, 12))
        background = roundRect(ctx, bgColor, radiusDp)
        isClickable = true
        isFocusable = true
        setOnClickListener { onClick() }
    }

    fun makeSectionHeader(ctx: Context, p: Palette, title: String): TextView =
        TextView(ctx).apply {
            text = title
            textSize = 13f
            setTextColor(p.accentCyan)
            setPadding(dp(ctx, 4), dp(ctx, 14), dp(ctx, 4), dp(ctx, 6))
        }

    fun makeSwitchRow(
        ctx: Context,
        p: Palette,
        title: String,
        subtitle: String,
        checked: Boolean,
        onToggle: (Boolean) -> Unit
    ): LinearLayout {
        val row = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(ctx, 14), dp(ctx, 12), dp(ctx, 14), dp(ctx, 12))
            background = roundRect(ctx, p.bgCard, 14, p.borderCard, 1)
        }
        val textCol = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }
        textCol.addView(TextView(ctx).apply {
            text = title
            textSize = 15f
            setTextColor(p.textPrimary)
        })
        textCol.addView(TextView(ctx).apply {
            text = subtitle
            textSize = 12f
            setTextColor(p.textSecondary)
            setPadding(0, dp(ctx, 2), dp(ctx, 8), 0)
        })
        val sw = Switch(ctx).apply {
            isChecked = checked
            setOnCheckedChangeListener { _, isChecked -> onToggle(isChecked) }
        }
        row.addView(textCol)
        row.addView(sw)
        row.setOnClickListener { sw.toggle() }
        return row
    }

    fun makeChoiceRow(
        ctx: Context,
        p: Palette,
        title: String,
        subtitle: String,
        valueText: String,
        onClick: () -> Unit
    ): LinearLayout {
        val row = LinearLayout(ctx).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(ctx, 14), dp(ctx, 12), dp(ctx, 14), dp(ctx, 12))
            background = roundRect(ctx, p.bgCard, 14, p.borderCard, 1)
            setOnClickListener { onClick() }
        }
        val textCol = LinearLayout(ctx).apply {
            orientation = LinearLayout.VERTICAL
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }
        textCol.addView(TextView(ctx).apply {
            text = title
            textSize = 15f
            setTextColor(p.textPrimary)
        })
        textCol.addView(TextView(ctx).apply {
            text = subtitle
            textSize = 12f
            setTextColor(p.textSecondary)
            setPadding(0, dp(ctx, 2), dp(ctx, 8), 0)
        })
        val badge = TextView(ctx).apply {
            text = "$valueText  ›"
            textSize = 13f
            setTextColor(p.accentCyan)
            setPadding(dp(ctx, 10), dp(ctx, 6), dp(ctx, 10), dp(ctx, 6))
            background = roundRect(ctx, p.bgCardAlt, 10)
        }
        row.addView(textCol)
        row.addView(badge)
        return row
    }

    fun spacer(ctx: Context, heightDp: Int = 10): View = View(ctx).apply {
        layoutParams = LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            dp(ctx, heightDp)
        )
    }
}
