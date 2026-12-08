#include "nds.h"

namespace nds {

// 타이밍 [근사치]: 한 프레임 = 263줄(보이는 192줄 + VBlank 71줄)
// 한 줄 ≈ 2130 사이클(33MHz 기준). ARM9은 클럭이 2배라 2배 실행.
// 지금은 '명령 1개 = 1사이클'로 단순화. 나중에 명령별 사이클 계산으로 교체.
constexpr int kLines = 263, kVisibleLines = 192, kArm7PerLine = 2130;
constexpr int kHDrawCycles = 1606;   // 한 줄 중 그림 그리는 구간 [근사치], 나머지는 HBlank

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

    // BIOS/펌웨어가 게임 시작 전에 해 두는 설정을 똑같이 맞춤 [GBATEK·공개 에뮬레이터 자료 기준, 확인 필요]
    // ARM9 고속 메모리: DTCM 0x03000000(16KB), ITCM 0x00000000(32KB)
    arm9.cp15WriteDtcm(0x0300000A);
    arm9.cp15WriteItcm(0x00000020);
    arm9.cp15WriteControl(0x00012078 | (1u << 16) | (1u << 18));
    // 모드별 스택 (인터럽트용/BIOS 호출용/평상시)
    arm9.setModeSp(Arm::ModeIrq, 0x03003F80);
    arm9.setModeSp(Arm::ModeSvc, 0x03003FC0);
    arm9.setModeSp(Arm::ModeSys, 0x03002F7C);
    arm7.setModeSp(Arm::ModeIrq, 0x0380FF80);
    arm7.setModeSp(Arm::ModeSvc, 0x0380FFC0);
    arm7.setModeSp(Arm::ModeSys, 0x0380FD80);
    // TODO: 펌웨어 사용자 설정(언어, 이름, 터치 보정값)을 0x027FFC80에 기록
}

// 두 CPU를 아주 짧게(약 1µs) 번갈아 실행 → 서로 주고받는 신호(IPC)가 너무 늦게 전달되지 않음
void Nds::runCpus(int arm7Cycles) {
    constexpr int kSlice = 32;
    while (arm7Cycles > 0) {
        int n = arm7Cycles < kSlice ? arm7Cycles : kSlice;
        arm9.run(n * 2);                      // ARM9은 클럭이 2배
        arm7.run(n);
        mem.tickTimers(n);
        if (mem.io7.haltRequest) { mem.io7.haltRequest = false; arm7.sleeping = true; }
        arm7Cycles -= n;
    }
}

// 화면 타이밍 신호를 한 CPU에 전달 (각 CPU가 자기 DISPSTAT 설정으로 인터럽트를 받을지 결정)
void Nds::scanlineEvent(CpuIo& io, int line, bool hblank) {
    uint16_t ds = io.dispstat;
    if (hblank) {
        ds |= 2;
        if (ds & (1u << 4)) io.request(IrqHBlank);
    } else {
        ds &= ~2u;
        if (line == kVisibleLines) { ds |= 1; if (ds & (1u << 3)) io.request(IrqVBlank); }
        if (line == kLines - 1) ds &= ~1u;
        int target = (ds >> 8) | ((ds & 0x80) << 1);        // VCount 비교값 (9비트)
        if (line == target) { ds |= 4; if (ds & (1u << 5)) io.request(IrqVCount); }
        else ds &= ~4u;
    }
    io.dispstat = ds;
}

void Nds::runFrame() {
    if (!isLoaded) return;
    for (int line = 0; line < kLines; ++line) {
        // ① 줄 시작: 줄 번호 갱신, VBlank/VCount 신호
        mem.vcount = uint16_t(line);
        scanlineEvent(mem.io9, line, false);
        scanlineEvent(mem.io7, line, false);
        if (line == kVisibleLines) gpu.renderFrame();   // 보이는 줄이 끝나면 화면 완성
        // ② 화면 그리는 구간 실행
        runCpus(kHDrawCycles);
        // ③ 줄 끝의 짧은 휴식(HBlank) 신호 → 나머지 실행
        scanlineEvent(mem.io9, line, true);
        scanlineEvent(mem.io7, line, true);
        runCpus(kArm7PerLine - kHDrawCycles);
        // TODO: DMA(HBlank/VBlank 시작 시 자동 복사)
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
