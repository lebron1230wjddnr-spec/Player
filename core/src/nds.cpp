#include "nds.h"

namespace nds {

// 타이밍 [근사치]: 한 프레임 = 263줄(보이는 192줄 + VBlank 71줄)
// 한 줄 ≈ 2130 사이클(33MHz 기준). ARM9은 클럭이 2배라 2배 실행.
// 지금은 '명령 1개 = 1사이클'로 단순화. 나중에 명령별 사이클 계산으로 교체.
constexpr int kLines = 263, kVisibleLines = 192, kArm7PerLine = 2130, kArm9PerLine = kArm7PerLine * 2;

Nds::Nds() {}

bool Nds::loadRom(std::vector<uint8_t> data, std::string& err) {
    RomInfo info;
    if (!parseRomHeader(data, info, err)) return false;
    mem = Memory();          // 모든 메모리 초기화
    rom = info;
    romData = std::move(data);
    directBoot();
    isLoaded = true;
    return true;
}

// '직접 부팅(Direct Boot)': 원래는 BIOS+펌웨어가 하는 일을 에뮬레이터가 대신 함
// → 닌텐도 BIOS/펌웨어 파일 없이도 시작 가능 (단, 일부 게임은 BIOS 함수가 필요해 나중에 HLE로 흉내)
void Nds::directBoot() {
    for (uint32_t i = 0; i < rom.arm9.size; ++i) bus9.write8(rom.arm9.ramAddress + i, romData[rom.arm9.romOffset + i]);
    for (uint32_t i = 0; i < rom.arm7.size; ++i) bus7.write8(rom.arm7.ramAddress + i, romData[rom.arm7.romOffset + i]);
    for (uint32_t i = 0; i < 0x170; ++i) bus9.write8(0x027FFE00 + i, romData[i]); // 헤더 사본 (게임이 참조)

    arm9.reset(rom.arm9.entry);
    arm7.reset(rom.arm7.entry);
    // 스택 위치 [GBATEK 문서 기준 값, 확인 필요]
    arm9.r[13] = 0x03002F7C;
    arm7.r[13] = 0x0380FD80;
    // TODO: 펌웨어 사용자 설정(언어, 이름, 터치 보정값)을 0x027FFC80에 기록
}

void Nds::runFrame() {
    if (!isLoaded) return;
    for (int line = 0; line < kLines; ++line) {
        mem.vcount = uint16_t(line);
        bool vblank = line >= kVisibleLines && line < kLines - 1;
        mem.dispstat = uint16_t((mem.dispstat & ~1u) | (vblank ? 1u : 0u));
        if (line == kVisibleLines) gpu.renderFrame();   // 보이는 줄이 끝나면 화면 완성
        // TODO: VBlank/HBlank 인터럽트(IRQ), 타이머, DMA를 여기서 발생
        arm9.run(kArm9PerLine);
        arm7.run(kArm7PerLine);
    }
}

void Nds::setKeys(uint32_t m) {
    mem.keyinput = uint16_t(~m & 0x3FF);                      // A~L 10개 (눌림=0)
    uint16_t ext = mem.extkeyin | 0x03;
    if (m & KeyX) ext &= ~1u;
    if (m & KeyY) ext &= ~2u;
    mem.extkeyin = ext;
}

void Nds::setTouch(bool down, int x, int y) {
    touchDown = down; touchX = x; touchY = y;
    mem.extkeyin = uint16_t(down ? (mem.extkeyin & ~0x40u) : (mem.extkeyin | 0x40u)); // bit6: 펜 눌림(0)
    // TODO: 실제 좌표는 ARM7이 SPI로 터치 칩(TSC2046)에 물어봄 → SPI 장치 구현 필요
}

std::string Nds::status() const {
    if (!isLoaded) return "ROM 없음";
    if (arm9.halted) return "ARM9 정지: " + arm9.haltReason;
    if (arm7.halted) return "ARM7 정지: " + arm7.haltReason;
    return "실행 중";
}

} // namespace nds
