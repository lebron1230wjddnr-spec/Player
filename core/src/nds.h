// nds.h — 에뮬레이터 전체를 묶는 본체. 안드로이드(JNI)는 이 클래스만 사용합니다.
#pragma once
#include <memory>
#include <string>
#include <vector>
#include "arm.h"
#include "gpu.h"
#include "memory.h"
#include "rom.h"

namespace nds {

// 버튼 비트 (안드로이드 쪽과 약속한 번호)
enum Key : uint32_t {
    KeyA = 1 << 0, KeyB = 1 << 1, KeySelect = 1 << 2, KeyStart = 1 << 3,
    KeyRight = 1 << 4, KeyLeft = 1 << 5, KeyUp = 1 << 6, KeyDown = 1 << 7,
    KeyR = 1 << 8, KeyL = 1 << 9, KeyX = 1 << 10, KeyY = 1 << 11,
};

class Nds {
public:
    Nds();
    bool loadRom(std::vector<uint8_t> data, std::string& err);  // 사용자가 고른 파일
    void runFrame();                                            // 1/60초 분량 실행
    void setKeys(uint32_t pressedMask);
    void setTouch(bool down, int x, int y);

    const RomInfo& info() const { return rom; }
    bool loaded() const { return isLoaded; }
    std::string status() const;                                 // 멈춘 이유 등
    const uint32_t* topScreen() const { return gpu.top; }
    const uint32_t* bottomScreen() const { return gpu.bottom; }

    Memory mem;
    CpuBus bus9{mem, true}, bus7{mem, false};
    Arm arm9{bus9, mem, true}, arm7{bus7, mem, false};
    Gpu gpu{mem};

private:
    RomInfo rom;
    std::vector<uint8_t> romData;
    bool isLoaded = false;
    int touchX = 0, touchY = 0;
    bool touchDown = false;
    void directBoot();
    void runCpus(int arm7Cycles);                 // 두 CPU를 잘게 번갈아 실행
    void scanlineEvent(CpuIo& io, int line, bool hblank);
    void runDma(bool arm9, int ch);               // DMA 1회 실행 (복사)
    void triggerDma(bool arm9, unsigned mode);    // 해당 시작 조건의 DMA 모두 실행
    void wireCallbacks();
};

} // namespace nds
