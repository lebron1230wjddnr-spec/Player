// card.h — 게임카드(DS 카드) 흉내
// 게임은 시작한 뒤에도 그래픽·음악·맵 데이터를 카드에서 필요할 때마다 읽습니다.
// 또 카드 안의 작은 저장칩(EEPROM 또는 FLASH)에 세이브를 기록합니다.
//
//   ROM 읽기 : CPU가 명령 8바이트(0x040001A8)를 쓰고 ROMCTRL(0x040001A4) 시작 비트를 켬
//              → 카드가 데이터를 준비 → CPU나 DMA가 0x04100010에서 4바이트씩 꺼냄
//   세이브   : AUXSPICNT/AUXSPIDATA(0x040001A0/A2)로 1바이트씩 주고받는 SPI 통신
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace nds {

class Card {
public:
    // ── ROM ──
    // ROM 읽기 함수: 파일에서 필요한 부분만 그때그때 읽음 (512MB를 메모리에 올리지 않음)
    std::function<void(size_t offset, uint8_t* dst, size_t n)> readRom;
    size_t romSize = 0;
    uint32_t romCtrl = 0;
    uint8_t command[8] = {};
    bool transferActive() const { return romCtrl & 0x80000000u; }
    size_t readPosition() const { return readPos; }  // 지금까지 꺼낸 바이트 수 (진행 확인용)
    void writeRomCtrl(uint32_t v, uint32_t mask);   // 시작 비트가 켜지면 전송 준비
    uint32_t readData();                            // 0x04100010: 다음 4바이트 (끝나면 transferDone=true)
    bool takeTransferDone() { bool d = transferDone; transferDone = false; return d; }

    // ── 세이브(백업 메모리) ──
    enum class SaveType { Unknown, Eeprom512, Eeprom8K, Eeprom64K, Eeprom128K, Flash256K, Flash512K, Flash1M };
    uint16_t spiCnt = 0;
    uint8_t spiData = 0xFF;
    void writeSpiCnt(uint16_t v, uint16_t mask) { spiCnt = uint16_t((spiCnt & ~mask) | (v & mask)); }
    void writeSpiData(uint8_t v);                   // 1바이트 보내고 1바이트 받음
    std::vector<uint8_t> save;                      // 세이브 내용 (파일로 저장/불러오기)
    SaveType saveType = SaveType::Unknown;
    bool saveDirty = false;                         // 바뀐 내용이 있음 → 앱이 파일로 저장
    void loadSave(const std::vector<uint8_t>& data);
    static uint32_t chipId(size_t romSize);

private:
    std::vector<uint8_t> buffer;                    // 이번 전송 데이터
    size_t readPos = 0;
    bool transferDone = false;

    // SPI 명령 진행 상태
    bool inCommand = false;
    uint8_t spiCmd = 0;
    uint32_t spiPos = 0, spiAddr = 0;
    bool writeEnable = false;
    std::vector<uint8_t> detectBytes;               // 종류를 모를 때 명령 전체를 모아 둠
    int addrBytes() const;
    void setType(SaveType t);
    uint8_t spiByte(uint8_t in);
    void spiEnd();
};

} // namespace nds
