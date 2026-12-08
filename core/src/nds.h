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
    ~Nds();
    bool loadRom(std::vector<uint8_t> data, std::string& err);  // 메모리에 있는 ROM (테스트용)
    // 파일을 통째로 읽지 않고, 게임이 필요할 때 필요한 부분만 읽음(pread) → 512MB 게임도 메모리를 거의 안 씀
    // fd는 복제해서 보관하므로 호출한 쪽은 바로 닫아도 됨
    bool loadRomFile(int fd, std::string& err);
    bool loadRomPath(const std::string& path, std::string& err);
    void runFrame();                                            // 1/60초 분량 실행
    void setKeys(uint32_t pressedMask);
    void setTouch(bool down, int x, int y);

    const RomInfo& info() const { return rom; }
    // 세이브 파일: 앱이 시작할 때 loadSave, 주기적으로 saveDirty 확인 후 saveData를 파일로 저장
    void loadSave(const std::vector<uint8_t>& data) { mem.card.loadSave(data); }
    const std::vector<uint8_t>& saveData() const { return mem.card.save; }
    bool saveDirty() const { return mem.card.saveDirty; }
    void clearSaveDirty() { mem.card.saveDirty = false; }
    bool loaded() const { return isLoaded; }
    std::string status() const;                                 // 멈춘 이유 등
    // 소리: 스테레오 16비트(L R L R…), 32768Hz. 꺼낸 프레임 수를 돌려줌
    size_t readAudio(int16_t* out, size_t maxFrames) { return mem.sound.read(out, maxFrames); }
    const uint32_t* topScreen() const { return gpu.top; }
    const uint32_t* bottomScreen() const { return gpu.bottom; }

    Memory mem;
    CpuBus bus9{mem, true}, bus7{mem, false};
    Arm arm9{bus9, mem, true}, arm7{bus7, mem, false};
    Gpu gpu{mem};

private:
    RomInfo rom;
    std::vector<uint8_t> romData;     // 메모리에 있는 ROM (테스트용)
    int romFd = -1;                   // 파일 ROM (복제한 파일 번호)
    size_t romSize = 0;
    void readRom(size_t off, uint8_t* dst, size_t n);
    void closeRom();
    bool finishLoad(std::string& err);
    bool isLoaded = false;
    int touchX = 0, touchY = 0;
    bool touchDown = false;
    void directBoot();
    void runCpus(int arm7Cycles);                 // 두 CPU를 잘게 번갈아 실행
    void scanlineEvent(CpuIo& io, int line, bool hblank);
    void runDma(bool arm9, int ch);               // DMA 1회 실행 (복사)
    void triggerDma(bool arm9, unsigned mode);    // 해당 시작 조건의 DMA 모두 실행
    void wireCallbacks();
    void runCardDma();                            // 카드 데이터를 DMA로 가져가기
};

} // namespace nds
