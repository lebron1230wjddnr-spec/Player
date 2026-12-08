package com.example.ndsemu

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.view.MotionEvent
import android.view.View
import kotlin.math.min

/**
 * DS의 두 화면을 그리는 뷰.
 * - 세로(폰): 위/아래로 쌓기
 * - 가로(태블릿): 좌/우로 나란히  → 화면 비율에 맞춰 자동 선택
 * 아래 화면을 손가락으로 누르면 DS 좌표(0~255, 0~191)로 바꿔 터치로 전달.
 */
class DualScreenView(context: Context) : View(context) {
    private val top = Bitmap.createBitmap(NativeCore.WIDTH, NativeCore.HEIGHT, Bitmap.Config.ARGB_8888)
    private val bottom = Bitmap.createBitmap(NativeCore.WIDTH, NativeCore.HEIGHT, Bitmap.Config.ARGB_8888)
    private val topRect = Rect()
    private val bottomRect = Rect()
    private val paint = Paint().apply { isFilterBitmap = false } // 도트 그대로 (흐리게 X)

    /** 에뮬 스레드에서 호출: 새 프레임 픽셀을 비트맵에 넣고 다시 그리기 요청 */
    fun submitFrame(topPx: IntArray, bottomPx: IntArray) {
        synchronized(this) {
            top.setPixels(topPx, 0, NativeCore.WIDTH, 0, 0, NativeCore.WIDTH, NativeCore.HEIGHT)
            bottom.setPixels(bottomPx, 0, NativeCore.WIDTH, 0, 0, NativeCore.WIDTH, NativeCore.HEIGHT)
        }
        postInvalidateOnAnimation()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        // 두 배치 중 화면이 더 크게 나오는 쪽을 고름 (폰 세로→위아래, 태블릿 가로→좌우)
        val sideScale = min(w / 512f, h / 192f)
        val stackScale = min(w / 256f, h / 384f)
        if (sideScale > stackScale) {
            val s = sideScale
            val sw = (256 * s).toInt(); val sh = (192 * s).toInt()
            val x0 = (w - sw * 2) / 2; val y0 = (h - sh) / 2
            topRect.set(x0, y0, x0 + sw, y0 + sh)
            bottomRect.set(x0 + sw, y0, x0 + sw * 2, y0 + sh)
        } else {
            val s = stackScale
            val sw = (256 * s).toInt(); val sh = (192 * s).toInt()
            val x0 = (w - sw) / 2; val y0 = (h - sh * 2) / 2
            topRect.set(x0, y0, x0 + sw, y0 + sh)
            bottomRect.set(x0, y0 + sh, x0 + sw, y0 + sh * 2)
        }
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(0xFF000000.toInt())
        synchronized(this) {
            canvas.drawBitmap(top, null, topRect, paint)
            canvas.drawBitmap(bottom, null, bottomRect, paint)
        }
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        val inside = bottomRect.contains(e.x.toInt(), e.y.toInt())
        val x = ((e.x - bottomRect.left) * 256 / bottomRect.width()).toInt().coerceIn(0, 255)
        val y = ((e.y - bottomRect.top) * 192 / bottomRect.height()).toInt().coerceIn(0, 191)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> NativeCore.setTouch(inside, x, y)
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> NativeCore.setTouch(false, 0, 0)
        }
        return true
    }
}
