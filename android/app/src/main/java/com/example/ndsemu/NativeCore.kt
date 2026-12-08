package com.example.ndsemu

/** C++ 코어로 가는 창구. 함수 본체는 jni_bridge.cpp 에 있습니다. */
object NativeCore {
    init { System.loadLibrary("ndsemu") }

    const val WIDTH = 256
    const val HEIGHT = 192

    // 버튼 비트 — core/src/nds.h 의 enum Key 와 반드시 같아야 함
    const val KEY_A = 1 shl 0; const val KEY_B = 1 shl 1
    const val KEY_SELECT = 1 shl 2; const val KEY_START = 1 shl 3
    const val KEY_RIGHT = 1 shl 4; const val KEY_LEFT = 1 shl 5
    const val KEY_UP = 1 shl 6; const val KEY_DOWN = 1 shl 7
    const val KEY_R = 1 shl 8; const val KEY_L = 1 shl 9
    const val KEY_X = 1 shl 10; const val KEY_Y = 1 shl 11

    /** 성공하면 null, 실패하면 오류 메시지 */
    external fun loadRom(data: ByteArray): String?
    /** 파일 디스크립터로 불러오기(큰 ROM용, 필요한 부분만 읽음). 성공하면 null */
    external fun loadRomFd(fd: Int): String?
    external fun runFrame()
    /** C++ 오류로 꺼질 때 정보를 이 파일에 기록 */
    external fun installCrashHandler(path: String)
    external fun copyScreens(top: IntArray, bottom: IntArray)
    external fun setKeys(mask: Int)
    external fun setTouch(down: Boolean, x: Int, y: Int)
    external fun status(): String

    const val SAMPLE_RATE = 32768
    /** 소리 꺼내기: 스테레오(L R L R…), 채운 프레임 수 반환 */
    external fun readAudio(out: ShortArray): Int

    /** 세이브 파일 이름용 (게임코드_제목) */
    external fun gameId(): String
    /** loadRom 다음에 호출: 저장해 둔 세이브 넣기 */
    external fun loadSave(data: ByteArray)
    /** 세이브가 바뀌었으면 내용, 아니면 null */
    external fun takeSaveIfDirty(): ByteArray?
}
