#include "spi.h"
#include <cstring>

namespace nds {

uint16_t crc16(uint16_t crc, const uint8_t* data, size_t len) {   // BIOS GetCRC16과 같은 계산
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 1) ? uint16_t((crc >> 1) ^ 0xA001) : uint16_t(crc >> 1);
    }
    return crc;
}

// ─────────────── 가상 펌웨어 만들기 ───────────────
// 닌텐도 펌웨어 코드는 넣지 않고, 게임이 읽는 '사용자 설정'만 공개 문서(GBATEK) 구조대로 채움
Spi::Spi() : firmware(256 * 1024, 0xFF) {
    uint8_t* h = firmware.data();
    std::memset(h, 0, 0x200);
    h[0x1D] = 0xFF;                                         // 기기 종류: DS
    uint16_t userOff = kUserSettings / 8;                   // 사용자 설정 위치
    h[0x20] = uint8_t(userOff); h[0x21] = uint8_t(userOff >> 8);

    for (int copy = 0; copy < 2; ++copy) {                  // 같은 설정 2벌 (고장 대비, 실제 구조)
        uint8_t* u = &firmware[kUserSettings + copy * 0x100];
        std::memset(u, 0, 0x100);
        u[0x00] = 5;                                        // 버전
        u[0x02] = 0;                                        // 좋아하는 색
        u[0x03] = 1; u[0x04] = 1;                           // 생일 1월 1일
        const char* name = "Player";
        for (int i = 0; name[i]; ++i) u[0x06 + i * 2] = uint8_t(name[i]);   // 이름 (UTF-16)
        u[0x1A] = uint8_t(std::strlen(name));
        // 터치 보정: 화면 (16,16) ↔ 값 (256,256), 화면 (240,176) ↔ 값 (3840,2816)  (값 = 좌표 × 16)
        auto put16 = [&](int o, uint16_t v) { u[o] = uint8_t(v); u[o + 1] = uint8_t(v >> 8); };
        put16(0x58, 16 * kAdcPerPixel); put16(0x5A, 16 * kAdcPerPixel); u[0x5C] = 16; u[0x5D] = 16;
        put16(0x5E, 240 * kAdcPerPixel); put16(0x60, 176 * kAdcPerPixel); u[0x62] = 240; u[0x63] = 176;
        put16(0x64, 0x0001 | (1 << 3) | (1 << 4));          // 언어 1=영어 [추측: 한국어판 DS가 아니면 한국어 값은 게임이 무시], 밝기
        u[0x70] = uint8_t(copy);                            // 갱신 횟수 (더 큰 쪽이 최신)
        put16(0x72, crc16(0xFFFF, u, 0x70));
    }
}

// ─────────────── SPI 전송 ───────────────
void Spi::writeData(uint8_t v) {
    if (!(cnt & 0x8000)) return;
    int dev = (cnt >> 8) & 3;
    if (device != dev) { device = dev; pos = 0; }
    data = transfer(v);
    if (!(cnt & 0x0800)) { device = -1; pos = 0; }          // 칩 선택 유지가 꺼짐 → 이번 바이트로 통신 끝
}

uint8_t Spi::transfer(uint8_t in) {
    uint8_t out = 0;
    switch (device) {
    case 0:                                                 // 전원 관리: [명령(bit7=읽기, 레지스터 번호)] [데이터]
        if (pos == 0) { pmIndex = in & 7; pmRead = in & 0x80; }
        else if (pmRead) out = pmRegs[pmIndex];
        else pmRegs[pmIndex] = in;                          // TODO: 전원 끄기 비트(레지스터0 bit6) 처리
        break;
    case 1:                                                 // 펌웨어 FLASH: 읽기(0x03)와 상태(0x05)만
        if (pos == 0) { fwCmd = in; fwAddr = 0; }
        else if (fwCmd == 0x03) {
            if (pos <= 3) fwAddr = (fwAddr << 8) | in;
            else out = firmware[fwAddr++ % firmware.size()];
        } else if (fwCmd == 0x05) out = 0x00;               // 준비됨
        break;
    case 2:                                                 // 터치 칩: [제어 바이트] → [값 상위] [값 하위]
        if (in & 0x80) {                                    // 새 측정 시작 (bit4-6 = 무엇을 잴지)
            int channel = (in >> 4) & 7;
            int v = 0;
            if (channel == 1) v = penDown ? touchY * kAdcPerPixel : 0xFFF;    // Y 좌표
            else if (channel == 5) v = penDown ? touchX * kAdcPerPixel : 0;   // X 좌표
            else if (channel == 3) v = penDown ? 0x200 : 0;                  // 누르는 힘 Z1 [추측]
            else if (channel == 4) v = penDown ? 0xE00 : 0xFFF;              // Z2 [추측]
            else if (channel == 6) v = 0x800;                                // 마이크: 무음 (가운데 값)
            else v = 0x800;                                                   // 온도/배터리 등
            touchValue = uint16_t(v << 3);                  // 12비트 값이 16비트 안에 3칸 밀려 나옴
            out = 0;
        } else {                                            // 값 내보내기 (상위 바이트 → 하위 바이트)
            out = uint8_t(touchValue >> 8);
            touchValue = uint16_t(touchValue << 8);
        }
        break;
    default: break;
    }
    ++pos;
    return out;
}

// ─────────────── 실시간 시계 (RTC) ───────────────
static uint8_t bcd(int v) { return uint8_t(((v / 10) << 4) | (v % 10)); }

void Rtc::startCommand(uint8_t cmd) {
    command = cmd;
    out.clear(); outPos = 0;
    bool read = cmd & 0x80;
    int which = (cmd >> 4) & 7;
    if (!read) return;
    std::time_t t = now();
    std::tm lt{};
#if defined(_WIN32)
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    uint8_t hour = bcd(lt.tm_hour);
    if (lt.tm_hour >= 12) hour |= 0x40;                     // 오후 표시
    switch (which) {
    case 0: out = {status1}; break;
    case 1: out = {status2}; break;
    case 2: out = {bcd(lt.tm_year % 100), bcd(lt.tm_mon + 1), bcd(lt.tm_mday), bcd(lt.tm_wday),
                   hour, bcd(lt.tm_min), bcd(lt.tm_sec)}; break;              // 날짜+시간
    case 3: out = {hour, bcd(lt.tm_min), bcd(lt.tm_sec)}; break;             // 시간만
    default: out = {0, 0, 0}; break;                        // 알람·보정 등 [단순화]
    }
}

void Rtc::write(uint16_t v) {
    bool oldCs = reg & 4, oldSck = reg & 2;
    // 데이터 핀 방향이 '입력'이면 bit0은 RTC가 내보낸 값을 유지
    uint16_t keep = (v & 0x10) ? 0 : (reg & 1);
    reg = uint16_t((v & ~1u) | ((v & 0x10) ? (v & 1) : keep));
    bool cs = reg & 4, sck = reg & 2;
    if (!cs) { bitCount = 0; cur = 0; haveCommand = false; return; }          // 선택 해제 = 초기화
    if (!oldCs) { bitCount = 0; cur = 0; haveCommand = false; }
    if (oldSck || !sck) return;                                               // 클럭이 0→1로 바뀔 때만 1비트 진행

    if (!haveCommand || (reg & 0x10 && !(command & 0x80))) {
        // CPU → RTC 방향: 1비트 받기
        cur |= uint8_t((reg & 1) << bitCount);
        if (++bitCount < 8) return;
        bitCount = 0;
        uint8_t b = cur; cur = 0;
        if (!haveCommand) {
            // 명령 바이트: 0110 + 명령번호 + 읽기비트. 보내는 순서가 반대일 수도 있어 둘 다 허용 [추측]
            if ((b & 0x0F) != 0x06) {
                uint8_t r = 0; for (int i = 0; i < 8; ++i) if (b & (1 << i)) r |= uint8_t(0x80 >> i);
                b = r;
            }
            haveCommand = true;
            startCommand(b);
        } else {                                                              // 쓰기 데이터
            int which = (command >> 4) & 7;
            if (which == 0) status1 = uint8_t((status1 & 0x80) | (b & 0x0E));
            else if (which == 1) status2 = b;
            // TODO: 시간 설정 쓰기 (지금은 기기 시간을 그대로 사용)
        }
        return;
    }
    // RTC → CPU 방향: 1비트 내보내기 (작은 자리부터)
    uint8_t byte = outPos < out.size() ? out[outPos] : 0;
    reg = uint16_t((reg & ~1u) | ((byte >> bitCount) & 1));
    if (++bitCount == 8) { bitCount = 0; ++outPos; }
}

} // namespace nds
