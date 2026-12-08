// spi.h — ARM7에 연결된 작은 장치들 (SPI 버스, 1바이트씩 주고받음)
//   장치 0: 전원 관리 칩   (배터리, 화면 밝기, 스피커)
//   장치 1: 펌웨어 FLASH   (사용자 이름, 언어, 터치 보정값 등) → 닌텐도 펌웨어 대신 직접 만든 최소 설정
//   장치 2: 터치스크린 칩  (펜 위치를 숫자로 알려줌)
// 그리고 실시간 시계(RTC): 별도 3선 직렬 통신 (0x04000138)
#pragma once
#include <cstdint>
#include <ctime>
#include <vector>

namespace nds {

class Spi {
public:
    Spi();
    uint16_t cnt = 0;            // SPICNT: bit8-9 장치, bit10-11 전송 크기, bit11 칩 선택 유지, bit15 켜기
    uint8_t data = 0;
    void writeCnt(uint16_t v, uint16_t mask) { cnt = uint16_t((cnt & ~mask) | (v & mask)); }
    void writeData(uint8_t v);

    // 터치 상태 (안드로이드 → Nds::setTouch → 여기)
    bool penDown = false;
    int touchX = 0, touchY = 0;
    // 터치 칩 값 ↔ 화면 좌표 변환 규칙: 값 = 좌표 × 16 (펌웨어 보정값과 일치시킴)
    static constexpr int kAdcPerPixel = 16;

    std::vector<uint8_t> firmware; // 256KB 가상 펌웨어
    static constexpr uint32_t kUserSettings = 0x3FE00;
    const uint8_t* userSettings() const { return &firmware[kUserSettings]; }  // 0x70바이트

private:
    int device = -1;             // 지금 통신 중인 장치
    uint32_t pos = 0;
    // 펌웨어
    uint8_t fwCmd = 0; uint32_t fwAddr = 0;
    // 터치
    uint16_t touchValue = 0;
    // 전원 관리
    uint8_t pmIndex = 0; bool pmRead = false;
    uint8_t pmRegs[8] = {0x0D, 0x00, 0x01, 0x00, 0x03, 0, 0, 0};
    uint8_t transfer(uint8_t in);
};

class Rtc {
public:
    uint16_t reg = 0;            // 0x04000138: bit0 데이터, bit1 클럭, bit2 선택, bit4-6 방향(1=CPU가 출력)
    void write(uint16_t v);
    std::time_t (*now)() = [] { return std::time(nullptr); };   // 테스트에서 시간을 바꿀 수 있게

private:
    int bitCount = 0;
    uint8_t cur = 0;             // 모으는 중/내보내는 중인 바이트
    bool haveCommand = false;
    uint8_t command = 0;
    std::vector<uint8_t> out;    // 읽기 명령에서 내보낼 바이트들
    size_t outPos = 0;
    uint8_t status1 = 0x02;      // bit1: 24시간제 [추측: 펌웨어 기본값]
    uint8_t status2 = 0x00;
    void startCommand(uint8_t cmd);
};

uint16_t crc16(uint16_t crc, const uint8_t* data, size_t len);

} // namespace nds
