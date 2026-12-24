package com.aurora3ds.diagnostic

import android.app.Activity
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.widget.Button
import android.widget.FrameLayout
import android.widget.GridLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

class MainActivity : Activity() {
    private lateinit var diagnosticStatus: TextView
    private lateinit var controllerStatus: TextView
    private var nativeAvailable = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val page = ScrollView(this).apply {
            setFillViewport(true)
            clipToPadding = false
            setBackgroundColor(color(R.color.background))
        }
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), dp(24), dp(20), dp(24))
        }
        page.addView(
            content,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        )
        setContentView(page)
        applySystemInsets(page)

        buildHeader(content)
        addSpace(content, 24)
        buildScreens(content)
        addSpace(content, 20)
        buildDiagnostic(content)
        addSpace(content, 20)
        buildController(content)

        try {
            System.loadLibrary("aurora_android")
            diagnosticStatus.text = nativeResetDiagnostic()
            nativeAvailable = true
        } catch (error: UnsatisfiedLinkError) {
            diagnosticStatus.text = "Bridge nativa indisponível: " + error.message
        }
    }

    private fun buildHeader(parent: LinearLayout) {
        val eyebrow = text("AURORA3DS  /  PROTÓTIPO", 12, color(R.color.accent), true)
        eyebrow.letterSpacing = 0.08f
        parent.addView(eyebrow)
        parent.addView(
            text("Diagnóstico", 30, color(R.color.text_primary), true),
            marginParams(top = 4)
        )
        parent.addView(
            text(
                "Base experimental do núcleo. Sem suporte a jogos.",
                15,
                color(R.color.text_secondary)
            ),
            marginParams(top = 4)
        )
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus && nativeAvailable) nativeClearHid()
    }

    private fun buildScreens(parent: LinearLayout) {
        val card = card()
        parent.addView(card, matchWidth())
        card.addView(sectionTitle("PAINÉIS DE VÍDEO"))
        card.addView(
            text(
                "Áreas de prévia vazias; proporções mantidas para o diagnóstico.",
                14,
                color(R.color.text_secondary)
            ),
            marginParams(top = 6)
        )
        addScreen(card, "Tela superior", 400, 240, 1f)
        addSpace(card, 16)
        addScreen(card, "Tela inferior", 320, 240, 0.8f, touchEnabled = true)
    }

    private fun addScreen(
        parent: LinearLayout,
        label: String,
        width: Int,
        height: Int,
        widthFraction: Float,
        touchEnabled: Boolean = false
    ) {
        parent.addView(
            text(label, 15, color(R.color.text_primary), true),
            marginParams(top = 16)
        )
        parent.addView(
            text("$width × $height", 12, color(R.color.text_secondary)),
            marginParams(top = 2)
        )

        val frame = FrameLayout(this)
        val preview = ScreenPlaceholder(this, label, width, height, widthFraction).apply {
            contentDescription = "$label, proporção $width por $height. Sem imagem renderizada."
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_YES
        }
        frame.addView(
            preview,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER_HORIZONTAL
            )
        )
        parent.addView(frame, marginParams(top = 8))
        if (touchEnabled) {
            val touchStatus = text("Toque na tela inferior para conferir a leitura.",
                12, color(R.color.text_secondary))
            parent.addView(touchStatus, marginParams(top = 6))
            var pointerId = MotionEvent.INVALID_POINTER_ID
            preview.setOnTouchListener { view, event ->
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        pointerId = event.getPointerId(0)
                        view.parent.requestDisallowInterceptTouchEvent(true)
                    }
                    MotionEvent.ACTION_MOVE,
                    MotionEvent.ACTION_UP,
                    MotionEvent.ACTION_CANCEL,
                    MotionEvent.ACTION_POINTER_UP -> Unit
                    else -> return@setOnTouchListener true
                }
                val released = event.actionMasked == MotionEvent.ACTION_CANCEL ||
                    event.actionMasked == MotionEvent.ACTION_UP ||
                    (event.actionMasked == MotionEvent.ACTION_POINTER_UP &&
                        event.getPointerId(event.actionIndex) == pointerId)
                val index = event.findPointerIndex(pointerId)
                if (released) {
                    pointerId = MotionEvent.INVALID_POINTER_ID
                    view.parent.requestDisallowInterceptTouchEvent(false)
                }
                if (released || index >= 0) {
                    val x = if (released) 0 else
                        (event.getX(index) * width / view.width).toInt().coerceIn(0, width - 1)
                    val y = if (released) 0 else
                        (event.getY(index) * height / view.height).toInt().coerceIn(0, height - 1)
                    val result = if (nativeAvailable) nativeSetTouch(x, y, !released) else -1
                    touchStatus.text = when (result) {
                        -1 -> "Diagnóstico de toque indisponível."
                        -2 -> "O programa detectou que o toque terminou."
                        else -> "Toque lido pelo programa: ${result and 0xFFFF}, ${result ushr 16}."
                    }
                }
                true
            }
        }
    }

    private fun buildDiagnostic(parent: LinearLayout) {
        val card = card()
        parent.addView(card, matchWidth())
        card.addView(sectionTitle("DIAGNÓSTICO EMBUTIDO"))

        diagnosticStatus = text("Pronto para executar.", 15, color(R.color.text_primary)).apply {
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        card.addView(diagnosticStatus, marginParams(top = 10))

        val actions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        actions.addView(
            button("Executar diagnóstico", true).apply {
                setOnClickListener { runDiagnostic() }
            },
            weightedButtonParams(end = 8)
        )
        actions.addView(
            button("Reiniciar", false).apply {
                setOnClickListener { resetDiagnostic() }
            },
            weightedButtonParams()
        )
        card.addView(actions, marginParams(top = 16))
        card.addView(
            button("Executar ELF de teste", false).apply {
                setOnClickListener { runElfDiagnostic() }
            },
            marginParams(top = 8)
        )
        card.addView(
            button("Executar programa em C (threads)", false).apply {
                setOnClickListener { runCProgram { nativeRunThreadsDemo() } }
            },
            marginParams(top = 8)
        )
        card.addView(
            button("Executar .3dsx (libctru)", false).apply {
                setOnClickListener { runCProgram { nativeRunCtruDemo() } }
            },
            marginParams(top = 8)
        )
    }

    private fun buildController(parent: LinearLayout) {
        val card = card()
        parent.addView(card, matchWidth())
        card.addView(sectionTitle("CONTROLES TÁTEIS"))
        card.addView(
            text(
                "O diagnóstico mostra os botões lidos pelo programa emulado.",
                14,
                color(R.color.text_secondary)
            ),
            marginParams(top = 6)
        )

        val dpad = GridLayout(this).apply {
            rowCount = 3
            columnCount = 3
            useDefaultMargins = false
            alignmentMode = GridLayout.ALIGN_BOUNDS
        }
        addDirection(dpad, "↑", "Cima", 6, 0, 1)
        addDirection(dpad, "←", "Esquerda", 5, 1, 0)
        addDirection(dpad, "→", "Direita", 4, 1, 2)
        addDirection(dpad, "↓", "Baixo", 7, 2, 1)
        card.addView(dpad, centeredParams(top = 14))

        val buttonRows = listOf(
            listOf("A" to 0, "B" to 1, "X" to 10, "Y" to 11),
            listOf("L" to 9, "R" to 8, "Select" to 2, "Start" to 3)
        )
        for (buttons in buttonRows) {
            val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            for ((label, bit) in buttons) {
                val control = controllerButton(label, "Botão $label", bit).apply {
                    minWidth = 0
                    minimumWidth = 0
                    setPadding(dp(2), paddingTop, dp(2), paddingBottom)
                }
                row.addView(control, LinearLayout.LayoutParams(0, dp(48), 1f).apply {
                    setMargins(dp(2), 0, dp(2), 0)
                })
            }
            card.addView(row, marginParams(top = 8))
        }

        controllerStatus = text(
            "Pressione um botão para conferir a leitura.",
            13,
            color(R.color.text_secondary)
        ).apply {
            gravity = Gravity.CENTER
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        }
        card.addView(controllerStatus, marginParams(top = 12))
    }

    private fun addDirection(
        grid: GridLayout, glyph: String, name: String, buttonIndex: Int, row: Int, column: Int
    ) {
        val params = GridLayout.LayoutParams(
            GridLayout.spec(row),
            GridLayout.spec(column)
        ).apply {
            width = dp(48)
            height = dp(48)
            setMargins(dp(3), dp(3), dp(3), dp(3))
        }
        grid.addView(controllerButton(glyph, name, buttonIndex), params)
    }

    private fun controllerButton(label: String, name: String, buttonIndex: Int): Button {
        return button(label, false).apply {
            contentDescription = name
            setOnClickListener {
                showGuestButtons(buttonIndex, true)
                showGuestButtons(buttonIndex, false)
            }
            setOnTouchListener { _, event ->
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> showGuestButtons(buttonIndex, true)
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL ->
                        showGuestButtons(buttonIndex, false)
                    else -> return@setOnTouchListener false
                }
                true
            }
        }
    }

    private fun showGuestButtons(buttonIndex: Int, pressed: Boolean) {
        val buttons = if (nativeAvailable) nativeSetButton(buttonIndex, pressed) else -1
        controllerStatus.text = if (buttons < 0) {
            "Diagnóstico de entrada indisponível."
        } else {
            "Botões lidos pelo programa: 0x" + buttons.toString(16).uppercase()
        }
    }

    private fun runDiagnostic() {
        if (!nativeAvailable) {
            diagnosticStatus.text = "Diagnóstico nativo indisponível neste build."
            return
        }
        diagnosticStatus.text = "Executando diagnóstico…"
        diagnosticStatus.text = try {
            nativeRunDiagnostic()
        } catch (error: UnsatisfiedLinkError) {
            "Falha ao chamar o diagnóstico nativo: " + error.message
        }
    }

    private fun resetDiagnostic() {
        if (!nativeAvailable) {
            diagnosticStatus.text = "Diagnóstico nativo indisponível neste build."
            return
        }
        diagnosticStatus.text = try {
            nativeResetDiagnostic()
        } catch (error: UnsatisfiedLinkError) {
            "Falha ao reiniciar o diagnóstico nativo: " + error.message
        }
    }

    private fun runElfDiagnostic() {
        if (!nativeAvailable) {
            diagnosticStatus.text = "Diagnóstico nativo indisponível neste build."
            return
        }
        diagnosticStatus.text = "Executando ELF de teste…"
        diagnosticStatus.text = try {
            nativeRunElfDiagnostic()
        } catch (error: UnsatisfiedLinkError) {
            "Falha ao chamar o diagnóstico ELF nativo: " + error.message
        }
    }

    private fun runCProgram(run: () -> String) {
        if (!nativeAvailable) {
            diagnosticStatus.text = "Diagnóstico nativo indisponível neste build."
            return
        }
        diagnosticStatus.text = try {
            run()
        } catch (error: UnsatisfiedLinkError) {
            "Falha ao chamar o programa em C: " + error.message
        }
    }

    private fun applySystemInsets(root: View) {
        if (Build.VERSION.SDK_INT < 35) return

        root.setOnApplyWindowInsetsListener { view, insets ->
            val systemBars = insets.getInsets(
                WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout()
            )
            view.setPadding(
                systemBars.left,
                systemBars.top,
                systemBars.right,
                systemBars.bottom
            )
            insets
        }
        root.requestApplyInsets()
    }

    private fun card(): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(16), dp(16), dp(16))
            background = android.graphics.drawable.GradientDrawable().apply {
                shape = android.graphics.drawable.GradientDrawable.RECTANGLE
                cornerRadius = dp(18).toFloat()
                setColor(color(R.color.surface))
                setStroke(dp(1), color(R.color.surface_border))
            }
        }

    private fun sectionTitle(label: String): TextView =
        text(label, 12, color(R.color.accent), true).apply {
            letterSpacing = 0.07f
        }

    private fun text(value: String, sizeSp: Int, textColor: Int, bold: Boolean = false): TextView =
        TextView(this).apply {
            text = value
            textSize = sizeSp.toFloat()
            setTextColor(textColor)
            if (bold) typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
            setLineSpacing(dp(3).toFloat(), 1f)
        }

    private fun button(label: String, primary: Boolean): Button =
        Button(this).apply {
            text = label
            isAllCaps = false
            minHeight = dp(48)
            minimumHeight = dp(48)
            setPadding(dp(10), 0, dp(10), 0)
            setTextColor(color(if (primary) R.color.text_on_accent else R.color.text_primary))
            backgroundTintList = ColorStateList.valueOf(
                color(if (primary) R.color.accent else R.color.surface_border)
            )
        }

    private fun addSpace(parent: LinearLayout, height: Int) {
        parent.addView(View(this), LinearLayout.LayoutParams(1, dp(height)))
    }

    private fun matchWidth(): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT
        )

    private fun marginParams(top: Int = 0): LinearLayout.LayoutParams =
        matchWidth().apply { topMargin = dp(top) }

    private fun weightedButtonParams(end: Int = 0): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(
            0,
            ViewGroup.LayoutParams.WRAP_CONTENT,
            1f
        ).apply { marginEnd = dp(end) }

    private fun centeredParams(top: Int): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT,
            ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply {
            gravity = Gravity.CENTER_HORIZONTAL
            topMargin = dp(top)
        }

    private fun color(resource: Int): Int = getColor(resource)
    private fun dp(value: Int): Int = (value * resources.displayMetrics.density + 0.5f).toInt()

    private external fun nativeResetDiagnostic(): String
    private external fun nativeRunDiagnostic(): String
    private external fun nativeRunElfDiagnostic(): String
    private external fun nativeRunThreadsDemo(): String
    private external fun nativeRunCtruDemo(): String
    private external fun nativeClearHid()
    private external fun nativeSetTouch(x: Int, y: Int, touching: Boolean): Int
    private external fun nativeSetButton(buttonIndex: Int, pressed: Boolean): Int
}

private class ScreenPlaceholder(
    context: Context,
    private val label: String,
    private val referenceWidth: Int,
    private val referenceHeight: Int,
    private val widthFraction: Float
) : View(context) {
    private val backgroundPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = context.getColor(R.color.display_background)
        style = Paint.Style.FILL
    }
    private val borderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = context.getColor(R.color.surface_border)
        style = Paint.Style.STROKE
        strokeWidth = 1.5f
    }
    private val gridPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.argb(24, 134, 231, 210)
        strokeWidth = 1f
    }
    private val titlePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = context.getColor(R.color.text_primary)
        textAlign = Paint.Align.CENTER
        typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
        textSize = 16f
    }
    private val detailPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = context.getColor(R.color.text_secondary)
        textAlign = Paint.Align.CENTER
        textSize = 11f
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val widthMode = MeasureSpec.getMode(widthMeasureSpec)
        val heightMode = MeasureSpec.getMode(heightMeasureSpec)
        val widthLimit = if (widthMode == MeasureSpec.UNSPECIFIED) {
            resources.displayMetrics.widthPixels
        } else {
            MeasureSpec.getSize(widthMeasureSpec)
        }
        val heightLimit = if (heightMode == MeasureSpec.UNSPECIFIED) {
            Int.MAX_VALUE
        } else {
            MeasureSpec.getSize(heightMeasureSpec)
        }

        var measuredWidth = (widthLimit * widthFraction).toInt()
        var measuredHeight = measuredWidth * referenceHeight / referenceWidth
        if (measuredHeight > heightLimit) {
            measuredHeight = heightLimit
            measuredWidth = measuredHeight * referenceWidth / referenceHeight
        }
        setMeasuredDimension(measuredWidth, measuredHeight)
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val scaleX = width.toFloat() / referenceWidth
        val scaleY = height.toFloat() / referenceHeight
        canvas.save()
        canvas.scale(scaleX, scaleY)

        val bounds = RectF(1f, 1f, referenceWidth - 1f, referenceHeight - 1f)
        val radius = 12f
        canvas.drawRoundRect(bounds, radius, radius, backgroundPaint)
        val clip = Path().apply {
            addRoundRect(bounds, radius, radius, Path.Direction.CW)
        }
        canvas.save()
        canvas.clipPath(clip)
        for (column in 1 until 10) {
            val x = referenceWidth * column / 10f
            canvas.drawLine(x, 0f, x, referenceHeight.toFloat(), gridPaint)
        }
        for (row in 1 until 6) {
            val y = referenceHeight * row / 6f
            canvas.drawLine(0f, y, referenceWidth.toFloat(), y, gridPaint)
        }
        canvas.restore()
        canvas.drawRoundRect(bounds, radius, radius, borderPaint)
        canvas.drawText(
            label.uppercase(),
            referenceWidth / 2f,
            referenceHeight / 2f - 4f,
            titlePaint
        )
        canvas.drawText(
            "sem framebuffer ativo",
            referenceWidth / 2f,
            referenceHeight / 2f + 20f,
            detailPaint
        )
        canvas.restore()
    }
}
