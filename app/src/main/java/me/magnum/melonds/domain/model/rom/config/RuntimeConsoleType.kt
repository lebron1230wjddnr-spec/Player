package me.magnum.melonds.domain.model.rom.config

import me.magnum.melonds.domain.model.ConsoleType

enum class RuntimeConsoleType(val targetConsoleType: ConsoleType?) : RuntimeEnum<RuntimeConsoleType, ConsoleType> {
    DEFAULT(null),
    DS(ConsoleType.DS),
    DSi(ConsoleType.DS);   // 개인 수정판: DSi 기능 제거 → 예전에 DSi로 설정한 게임도 DS로 실행

    override fun getDefault() = DEFAULT
    override fun getValue() = targetConsoleType!!
}