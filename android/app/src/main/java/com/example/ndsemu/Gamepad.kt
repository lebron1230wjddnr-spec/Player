package com.example.ndsemu

import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent

/**
 * 게임패드(닌텐도 프로콘, 엑스박스/플스 패드 등) → DS 버튼
 *
 * 안드로이드는 버튼을 '이름'이 아니라 '위치'로 알려 줌:
 *   BUTTON_A = 아래쪽, BUTTON_B = 오른쪽, BUTTON_X = 왼쪽, BUTTON_Y = 위쪽
 * DS도 닌텐도 배치(오른쪽=A, 아래=B, 위=X, 왼쪽=Y)라서, 위치 그대로 맞추면
 * 프로콘에 적힌 글자와 DS 버튼이 똑같이 맞음.
 * [추측] 일부 기기/안드로이드 버전은 프로콘의 A/B를 반대로 보고함 → 메뉴의 "A/B 바꾸기"로 해결
 *
 * 연결: 블루투스(설정 → 블루투스 → 프로콘 위쪽 동기화 버튼 길게) 또는 USB-C 선.
 *       안드로이드가 표준 게임패드로 인식하면 앱에서 따로 할 일 없음.
 */
object Gamepad {
    var swapAB = false

    fun isPad(source: Int) =
        (source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
        (source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK ||
        (source and InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD

    /** 키 코드 → DS 버튼 비트 (해당 없으면 0) */
    fun keyBit(code: Int): Int = when (code) {
        KeyEvent.KEYCODE_BUTTON_B -> if (swapAB) NativeCore.KEY_B else NativeCore.KEY_A   // 오른쪽
        KeyEvent.KEYCODE_BUTTON_A -> if (swapAB) NativeCore.KEY_A else NativeCore.KEY_B   // 아래쪽
        KeyEvent.KEYCODE_BUTTON_Y -> NativeCore.KEY_X                                     // 위쪽
        KeyEvent.KEYCODE_BUTTON_X -> NativeCore.KEY_Y                                     // 왼쪽
        KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_L2 -> NativeCore.KEY_L
        KeyEvent.KEYCODE_BUTTON_R1, KeyEvent.KEYCODE_BUTTON_R2 -> NativeCore.KEY_R
        KeyEvent.KEYCODE_BUTTON_START -> NativeCore.KEY_START                             // + 버튼
        KeyEvent.KEYCODE_BUTTON_SELECT -> NativeCore.KEY_SELECT                           // - 버튼
        KeyEvent.KEYCODE_DPAD_UP -> NativeCore.KEY_UP
        KeyEvent.KEYCODE_DPAD_DOWN -> NativeCore.KEY_DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> NativeCore.KEY_LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> NativeCore.KEY_RIGHT
        else -> 0
    }

    private const val DIRS = NativeCore.KEY_UP or NativeCore.KEY_DOWN or NativeCore.KEY_LEFT or NativeCore.KEY_RIGHT

    /** 십자키(HAT)와 왼쪽 스틱 → 방향 버튼 비트. 스틱은 절반 이상 기울였을 때만 */
    fun axisBits(e: MotionEvent): Int {
        var bits = 0
        val hx = e.getAxisValue(MotionEvent.AXIS_HAT_X)
        val hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y)
        val sx = e.getAxisValue(MotionEvent.AXIS_X)
        val sy = e.getAxisValue(MotionEvent.AXIS_Y)
        if (hx < -0.5f || sx < -0.5f) bits = bits or NativeCore.KEY_LEFT
        if (hx > 0.5f || sx > 0.5f) bits = bits or NativeCore.KEY_RIGHT
        if (hy < -0.5f || sy < -0.5f) bits = bits or NativeCore.KEY_UP
        if (hy > 0.5f || sy > 0.5f) bits = bits or NativeCore.KEY_DOWN
        // 아날로그 트리거(ZL/ZR)를 L/R로
        if (e.getAxisValue(MotionEvent.AXIS_LTRIGGER) > 0.5f || e.getAxisValue(MotionEvent.AXIS_BRAKE) > 0.5f) bits = bits or NativeCore.KEY_L
        if (e.getAxisValue(MotionEvent.AXIS_RTRIGGER) > 0.5f || e.getAxisValue(MotionEvent.AXIS_GAS) > 0.5f) bits = bits or NativeCore.KEY_R
        return bits
    }

    const val AXIS_MASK = DIRS or NativeCore.KEY_L or NativeCore.KEY_R
}
