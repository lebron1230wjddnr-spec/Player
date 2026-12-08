#include "nds.h"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nds {

// 타이밍 [근사치]: 한 프레임 = 263줄(보이는 192줄 + VBlank 71줄)
// 한 줄 ≈ 2130 사이클(33MHz 기준). ARM9은 클럭이 2배라 2배 실행.
// 지금은 '명령 1개 = 1사이클'로 단순화. 나중에 명령별 사이클 계산으로 교체.
constexpr int kLines = 263, kVisibleLines = 192, kArm7PerLine = 2130;
constexpr int kHDrawCycles = 1606;   // 한 줄 중 그림 그리는 구간 [근사치], 나머지는 HBlank

Nds::Nds() { wireCallbacks(); }

void Nds::wireCallbacks() {
    mem.startDma = [this](bool arm9, int ch) { runDma(arm9, ch); };
    mem.cardStarted = [this] { runCardDma(); };
    mem.card.rom = romPtr;
    mem.card.romSize = romSize;
    mem.sound.bus = &bus7;
    mem.gpu3d.vram = &mem.vram;
}

Nds::~Nds() { unmapRom(); }

void Nds::unmapRom() {
    if (mapped) munmap(mapped, mappedSize);
    mapped = nullptr; mappedSize = 0;
}

bool Nds::loadRom(std::vector<uint8_t> data, std::string& err) {
    RomInfo info;
    if (!parseRomHeader(data.data(), data.size(), info, err)) return false;
    isLoaded = false;
    unmapRom();
    romData = std::move(data);
    romPtr = romData.data(); romSize = romData.size();
    rom = info;
    return finishLoad(err);
}

bool Nds::loadRomFile(int fd, std::string& err) {
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size < 0x200) { err = "파일 크기를 읽을 수 없거나 너무 작습니다"; return false; }
    size_t size = size_t(st.st_size);
    void* p = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) { err = "파일을 메모리에 연결하지 못했습니다(mmap)"; return false; }
    RomInfo info;
    if (!parseRomHeader(static_cast<const uint8_t*>(p), size, info, err)) { munmap(p, size); return false; }
    isLoaded = false;
    unmapRom();
    romData.clear(); romData.shrink_to_fit();
    mapped = p; mappedSize = size;
    romPtr = static_cast<const uint8_t*>(p); romSize = size;
    rom = info;
    return finishLoad(err);
}

bool Nds::loadRomPath(const std::string& path, std::string& err) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) { err = "파일을 열 수 없습니다: " + path; return false; }
    bool ok = loadRomFile(fd, err);
    close(fd);                // mmap은 파일을 닫아도 유지됨
    return ok;
}

bool Nds::finishLoad(std::string&) {
    mem = Memory();          // 모든 메모리 초기화
    wireCallbacks();         // 세이브는 비워짐 → 앱이 loadRom 다음에 loadSave로 넣어 줌
    directBoot();
    isLoaded = true;
    return true;
}

// '직접 부팅(Direct Boot)': 원래는 BIOS+펌웨어가 하는 일을 에뮬레이터가 대신 함
// → 닌텐도 BIOS/펌웨어 파일 없이도 시작 가능 (단, 일부 게임은 BIOS 함수가 필요해 나중에 HLE로 흉내)
void Nds::directBoot() {
    for (uint32_t i = 0; i < rom.arm9.size; ++i) bus9.write8(rom.arm9.ramAddress + i, romPtr[rom.arm9.romOffset + i]);
    for (uint32_t i = 0; i < rom.arm7.size; ++i) bus7.write8(rom.arm7.ramAddress + i, romPtr[rom.arm7.romOffset + i]);
    for (uint32_t i = 0; i < 0x170; ++i) bus9.write8(0x027FFE00 + i, romPtr[i]); // 헤더 사본 (게임이 참조)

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
    mem.wramCnt = 3;         // 펌웨어가 공유 WRAM을 ARM7에 모두 줌 [GBATEK]
    // 펌웨어가 부팅 때 RAM에 남겨 두는 사용자 설정 사본 (게임이 언어·이름·터치 보정값을 여기서 읽음)
    for (uint32_t i = 0; i < 0x70; ++i) bus9.write8(0x027FFC80 + i, mem.spi.userSettings()[i]);
}

// 두 CPU를 아주 짧게(약 1µs) 번갈아 실행 → 서로 주고받는 신호(IPC)가 너무 늦게 전달되지 않음
void Nds::runCpus(int arm7Cycles) {
    constexpr int kSlice = 32;
    while (arm7Cycles > 0) {
        int n = arm7Cycles < kSlice ? arm7Cycles : kSlice;
        // ARM9 클럭은 ARM7의 2배지만, 실제로는 메모리 대기 때문에 명령 1개에 평균 2클럭 이상 걸림
        // → 같은 시간에 실행하는 명령 수는 ARM7과 비슷 [근사치: 공개 에뮬레이터 측정 기준, 게임별 차이 있음]
        // 명령 1개 = 1클럭으로 치면 실제 DS보다 2배 많이 실행해 휴대폰에서 매우 느려짐
        arm9.run(n);
        arm7.run(n);
        mem.tickTimers(n);
        mem.sound.advance(n);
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

// DMA 복사 실행. [단순화] 걸리는 시간 없이 한 번에 끝남 (실제로는 CPU가 그동안 멈춤)
void Nds::runDma(bool arm9, int ch) {
    Dma& d = (arm9 ? mem.io9 : mem.io7).dma[ch];
    Bus& bus = arm9 ? static_cast<Bus&>(bus9) : static_cast<Bus&>(bus7);
    uint32_t cnt = d.cnt;
    bool word = cnt & (1u << 26);                                  // 32비트 단위?
    uint32_t count = cnt & (arm9 ? 0x1FFFFF : (ch == 3 ? 0xFFFF : 0x3FFF));
    if (count == 0) count = arm9 ? 0x200000 : (ch == 3 ? 0x10000 : 0x4000);
    unsigned dstCtl = (cnt >> 21) & 3, srcCtl = (cnt >> 23) & 3;  // 0=증가 1=감소 2=고정 3=증가+재시작
    int unit = word ? 4 : 2;
    int dstStep = dstCtl == 1 ? -unit : dstCtl == 2 ? 0 : unit;
    int srcStep = srcCtl == 1 ? -unit : srcCtl == 2 ? 0 : unit;
    for (uint32_t i = 0; i < count; ++i) {
        if (word) bus.write32(d.curDst, bus.read32(d.curSrc));
        else bus.write16(d.curDst, bus.read16(d.curSrc));
        d.curSrc += uint32_t(srcStep);
        d.curDst += uint32_t(dstStep);
    }
    unsigned mode = arm9 ? (cnt >> 27) & 7 : (cnt >> 28) & 3;
    if ((cnt & (1u << 25)) && mode != 0) {                         // 반복 DMA: 켜진 채로 다음 신호 대기
        if (dstCtl == 3) d.curDst = d.dst;
    } else d.cnt &= ~0x80000000u;                                  // 1회용: 끝나면 꺼짐
    if (cnt & (1u << 30)) (arm9 ? mem.io9 : mem.io7).request(IrqDma0 << ch);
}

// 카드 전송이 시작되면, '카드 DMA'로 설정된 채널이 데이터를 전부 가져감
// (ARM9은 DMA 모드 5, ARM7은 모드 2) → 게임은 DMA가 끝나기만 기다리면 됨
void Nds::runCardDma() {
    for (int cpu = 0; cpu < 2 && mem.card.transferActive(); ++cpu) {
        bool arm9 = cpu == 0;
        CpuIo& io = arm9 ? mem.io9 : mem.io7;
        for (int ch = 0; ch < 4; ++ch) {
            uint32_t cnt = io.dma[ch].cnt;
            unsigned m = arm9 ? (cnt >> 27) & 7 : (cnt >> 28) & 3;
            if (!(cnt & 0x80000000u) || m != (arm9 ? 5u : 2u)) continue;
            while (mem.card.transferActive() && (io.dma[ch].cnt & 0x80000000u)) runDma(arm9, ch);
            return;
        }
    }
}

void Nds::triggerDma(bool arm9, unsigned mode) {
    CpuIo& io = arm9 ? mem.io9 : mem.io7;
    for (int ch = 0; ch < 4; ++ch) {
        uint32_t cnt = io.dma[ch].cnt;
        unsigned m = arm9 ? (cnt >> 27) & 7 : (cnt >> 28) & 3;
        if ((cnt & 0x80000000u) && m == mode) runDma(arm9, ch);
    }
}

void Nds::runFrame() {
    if (!isLoaded) return;
    for (int line = 0; line < kLines; ++line) {
        // ① 줄 시작: 줄 번호 갱신, VBlank/VCount 신호
        mem.vcount = uint16_t(line);
        scanlineEvent(mem.io9, line, false);
        if (mem.gpu3d.fifoIrqWanted()) mem.io9.request(IrqGxFifo);
        scanlineEvent(mem.io7, line, false);
        if (line == kVisibleLines) {
            mem.gpu3d.disp3dCnt = mem.gpuReg16(0, 0x60);
            mem.gpu3d.vblank();                         // 3D: 교체 요청이 있었으면 장면을 그림 → 다음 프레임에 표시
            triggerDma(true, 1);                        // VBlank 시작 DMA (ARM9, ARM7 모두 모드 1)
            triggerDma(false, 1);
        }
        // ② 화면 그리는 구간 실행
        runCpus(kHDrawCycles);
        // ③ 줄 끝의 짧은 휴식(HBlank) 신호 → 나머지 실행
        if (line < kVisibleLines) {
            gpu.renderLine(line);                       // 이 줄을 그림 (HBlank 직전 = 레지스터가 확정된 시점)
            triggerDma(true, 2);                        // HBlank DMA (ARM9 전용, 다음 줄 효과 준비용)
        }
        scanlineEvent(mem.io9, line, true);
        scanlineEvent(mem.io7, line, true);
        runCpus(kArm7PerLine - kHDrawCycles);
        // TODO: 화면 시작 DMA(모드 3), 메인 메모리 표시 DMA(모드 4), 게임카드 DMA(모드 5)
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
    mem.spi.penDown = down;                       // 좌표는 ARM7이 SPI로 터치 칩에 물어볼 때 전달됨
    mem.spi.touchX = x; mem.spi.touchY = y;
}

std::string Nds::status() const {
    if (!isLoaded) return "ROM 없음";
    if (arm9.halted) return "ARM9 정지: " + arm9.haltReason;
    if (arm7.halted) return "ARM7 정지: " + arm7.haltReason;
    return "실행 중";
}

} // namespace nds
