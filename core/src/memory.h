// memory.h — DS 메모리맵(Memory Map)과 I/O 레지스터
// ARM9과 ARM7은 같은 메인 RAM을 공유하지만, 보이는 주소 공간과 I/O 장치가 조금 다릅니다.
#pragma once
#include <cstdint>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <functional>
#include <vector>
#include "card.h"
#include "gpu3d.h"
#include "sound.h"
#include "spi.h"
#include "vram.h"

namespace nds {

// 인터럽트(IRQ) 종류 — IE/IF 레지스터의 비트 번호
enum Irq : uint32_t {
    IrqVBlank = 1u << 0, IrqHBlank = 1u << 1, IrqVCount = 1u << 2,
    IrqTimer0 = 1u << 3,                                   // 타이머 n → 1u << (3+n)
    IrqDma0 = 1u << 8,                                     // DMA n → 1u << (8+n)
    IrqIpcSync = 1u << 16, IrqIpcSendEmpty = 1u << 17, IrqIpcRecvNotEmpty = 1u << 18,
    IrqCardDone = 1u << 19,                                // 게임카드 전송 끝
    IrqGxFifo = 1u << 21,                                  // 3D 명령 FIFO
};

struct Timer {
    uint16_t reload = 0, control = 0;   // control: bit0-1 분주, bit2 연쇄(count-up), bit6 IRQ, bit7 켜짐
    uint32_t counter = 0, sub = 0;      // sub: 분주용 남은 사이클
};

// DMA: CPU 대신 메모리를 자동으로 복사하는 장치. 채널 4개
struct Dma {
    uint32_t src = 0, dst = 0, cnt = 0;       // 게임이 쓴 레지스터 값 (cnt 하위=개수, 상위=설정)
    uint32_t curSrc = 0, curDst = 0;          // 진행 중인 위치 (반복 DMA는 여기서 이어감)
};

// CPU마다 따로 가지는 I/O 상태 (ARM9용 1개, ARM7용 1개)
struct CpuIo {
    uint32_t ime = 0, ie = 0, irqFlags = 0;   // 마스터 스위치 / 허용 목록 / 발생 목록(IF)
    uint16_t dispstat = 0;
    Timer timers[4];
    Dma dma[4];
    uint16_t ipcSync = 0;                     // bit8-11: 내가 보내는 값, bit14: 상대 신호로 IRQ 받기
    uint16_t fifoCnt = 0;                     // bit2/bit10: IRQ 허용, bit14: 오류, bit15: FIFO 사용
    std::deque<uint32_t> sendFifo;            // 내가 보낸 것 (상대가 꺼내 읽음), 최대 16개
    uint32_t lastRecv = 0;
    bool haltRequest = false;                 // ARM7 HALTCNT 쓰기 → 인터럽트까지 잠자기

    void request(uint32_t bits) { irqFlags |= bits; }
    bool pending() const { return (ie & irqFlags) != 0; }
};

// 실제 저장 공간과 I/O 레지스터 값을 들고 있는 곳
struct Memory {
    std::vector<uint8_t> mainRam   = std::vector<uint8_t>(4 * 1024 * 1024); // 0x02000000, 4MB
    std::vector<uint8_t> sharedWram= std::vector<uint8_t>(32 * 1024);       // 0x03000000, 32KB
    std::vector<uint8_t> arm7Wram  = std::vector<uint8_t>(64 * 1024);       // 0x03800000, 64KB (ARM7 전용)
    std::vector<uint8_t> palette   = std::vector<uint8_t>(2 * 1024);        // 0x05000000, 엔진A 1KB + 엔진B 1KB
    std::vector<uint8_t> oam       = std::vector<uint8_t>(2 * 1024);        // 0x07000000
    std::vector<uint8_t> itcm      = std::vector<uint8_t>(32 * 1024);       // ARM9 내부 명령용 고속 메모리
    std::vector<uint8_t> dtcm      = std::vector<uint8_t>(16 * 1024);       // ARM9 내부 데이터용 고속 메모리

    // ARM9 CP15가 정하는 TCM 위치 (CP15 쓰기 → 여기 반영 → 버스가 주소 판단에 사용)
    bool itcmOn = false, dtcmOn = false;
    uint32_t itcmSize = 0, dtcmBase = 0, dtcmSize = 0;

    Vram vram;
    uint8_t wramCnt = 3;          // 공유 WRAM 32KB 나누기: 0=모두 ARM9, 1/2=반씩, 3=모두 ARM7

    CpuIo io9, io7;
    // DMA를 '지금 바로' 실행해야 할 때 부르는 함수 (실제 복사는 버스를 가진 Nds가 수행)
    std::function<void(bool arm9, int ch)> startDma;
    // 게임카드 전송이 시작됐을 때 (카드 DMA가 데이터를 가져가도록)
    std::function<void()> cardStarted;

    Card card;
    Spi spi;                      // ARM7: 터치·펌웨어·전원 관리
    Rtc rtc;                      // ARM7: 실시간 시계
    Sound sound;                  // ARM7: 16채널 사운드
    Gpu3d gpu3d;                  // ARM9: 3D 엔진
    void finishCardIfDone();      // 카드 전송이 끝났으면 IRQ

    // 화면·입력 공용 레지스터
    uint32_t dispcntA = 0, dispcntB = 0;
    // 2D 엔진 레지스터 원본 (엔진A: 0x04000000~, 엔진B: 0x04001000~ 의 0x08~0x6F 구간)
    // BG 설정, 스크롤, 확대/회전 값, 창, 블렌딩, 마스터 밝기
    uint8_t gpuRegs[2][0x70] = {};
    bool affineDirty[2][2] = {};  // BG2/BG3 기준점이 새로 쓰였음 → 그래픽 엔진이 다시 읽어야 함
    uint16_t gpuReg16(int engine, uint32_t off) const { return uint16_t(gpuRegs[engine][off] | (gpuRegs[engine][off + 1] << 8)); }
    uint16_t vcount = 0;
    uint16_t keyinput = 0x03FF;   // 0=눌림, 1=안눌림 (Active Low)
    uint16_t extkeyin = 0x007F;   // ARM7 전용: X, Y, 펜 눌림, 힌지
    uint16_t powcnt1  = 0x820F;   // [추측] 펌웨어가 부팅 후 남겨두는 값. bit15=1 → 엔진A가 위 화면

    // ARM9 하드웨어 나눗셈기/제곱근 (CPU로 나누면 느려서 게임이 자주 씀)
    uint16_t divCnt = 0, sqrtCnt = 0;
    int64_t divNumer = 0, divDenom = 0, divResult = 0, divRemain = 0;
    uint64_t sqrtParam = 0;
    uint32_t sqrtResult = 0;

    std::unordered_map<uint32_t, uint32_t> otherIo; // 아직 구현 안 된 레지스터는 값만 저장

    // I/O는 4바이트 단위로 처리. 8/16비트 접근은 mask로 해당 바이트만 바꿈
    uint32_t ioRead32(uint32_t a, bool arm9);
    void     ioWrite32(uint32_t a, uint32_t v, uint32_t mask, bool arm9);

    void tickTimers(int cycles);    // 33MHz 기준 사이클만큼 타이머 진행 (두 CPU 모두)

private:
    void updateDivider();
    void updateSqrt();
    uint32_t fifoCntValue(bool arm9);
    void writeTimer(CpuIo& io, int n, uint32_t v, uint32_t mask);
    void writeDmaCnt(bool arm9, int ch, uint32_t v, uint32_t mask);
};

template <typename T> inline T loadLE(const std::vector<uint8_t>& m, uint32_t off) {
    T v; std::memcpy(&v, &m[off], sizeof(T)); return v;   // DS와 안드로이드 모두 리틀엔디언
}
template <typename T> inline void storeLE(std::vector<uint8_t>& m, uint32_t off, T v) {
    std::memcpy(&m[off], &v, sizeof(T));
}

// CPU가 메모리를 읽고 쓰는 통로
class Bus {
public:
    virtual ~Bus() = default;
    virtual uint8_t  read8(uint32_t a) = 0;
    virtual uint16_t read16(uint32_t a) = 0;
    virtual uint32_t read32(uint32_t a) = 0;
    virtual void write8(uint32_t a, uint8_t v) = 0;
    virtual void write16(uint32_t a, uint16_t v) = 0;
    virtual void write32(uint32_t a, uint32_t v) = 0;
};

class CpuBus : public Bus {
public:
    CpuBus(Memory& m, bool arm9) : mem(m), isArm9(arm9) {}
    uint8_t  read8(uint32_t a) override  { return read<uint8_t>(a); }
    uint16_t read16(uint32_t a) override { return read<uint16_t>(a & ~1u); }
    uint32_t read32(uint32_t a) override { return read<uint32_t>(a & ~3u); }
    void write8(uint32_t a, uint8_t v) override   { write<uint8_t>(a, v); }
    void write16(uint32_t a, uint16_t v) override { write<uint16_t>(a & ~1u, v); }
    void write32(uint32_t a, uint32_t v) override { write<uint32_t>(a & ~3u, v); }

private:
    Memory& mem;
    bool isArm9;

    // 주소를 보고 실제 저장 위치를 찾음. 없으면 nullptr (=I/O 또는 미구현)
    uint8_t* ptr(uint32_t a);

    template <typename T> T read(uint32_t a) {
        if (uint8_t* p = ptr(a)) { T v; std::memcpy(&v, p, sizeof(T)); return v; }
        if ((a >> 24) == 0x04) {
            uint32_t word = mem.ioRead32(a & ~3u, isArm9);
            return T(word >> ((a & 3) * 8));
        }
        return 0; // 미구현/빈 영역. 실제 기기는 '열린 버스' 값을 돌려줌 [단순화]
    }
    template <typename T> void write(uint32_t a, T v) {
        if (uint8_t* p = ptr(a)) {
            if (sizeof(T) == 1 && (a >> 24) == 0x06) return;      // VRAM은 8비트 쓰기 무시 (실제 기기 동작)
            std::memcpy(p, &v, sizeof(T)); return;
        }
        if ((a >> 24) == 0x04) {
            unsigned sh = (a & 3) * 8;
            uint32_t mask = (sizeof(T) == 4 ? 0xFFFFFFFFu : sizeof(T) == 2 ? 0xFFFFu : 0xFFu) << sh;
            mem.ioWrite32(a & ~3u, uint32_t(v) << sh, mask, isArm9);
        }
    }
};

} // namespace nds
