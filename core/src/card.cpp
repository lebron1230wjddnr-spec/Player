#include "card.h"
#include <algorithm>

namespace nds {

uint32_t Card::chipId(size_t romSize) {
    // 카드 칩 ID: 제조사(0xC2) + 용량 표시 [추측: 일반적인 마스크롬 값]
    uint32_t mb = uint32_t(std::max<size_t>(romSize >> 20, 1));
    return 0xC2u | ((mb - 1) << 8);
}

// ─────────────── ROM 읽기 ───────────────
void Card::writeRomCtrl(uint32_t v, uint32_t mask) {
    bool start = !transferActive() && (v & mask & 0x80000000u);
    romCtrl = (romCtrl & ~mask) | (v & mask & ~0x00800000u);      // bit23(데이터 준비)은 읽기 전용
    if (!start) return;

    // 전송 크기: bit24-26 → 0=없음, 1~6=0x100<<n 바이트, 7=4바이트
    unsigned bs = (romCtrl >> 24) & 7;
    size_t len = bs == 0 ? 0 : bs == 7 ? 4 : size_t(0x100) << bs;
    buffer.assign(len, 0xFF);
    readPos = 0;

    // 명령은 첫 바이트가 종류, 그 다음이 주소(큰 자리부터) [직접부팅 후에는 KEY2 모드 명령만 옴]
    uint32_t addr = (uint32_t(command[1]) << 24) | (command[2] << 16) | (command[3] << 8) | command[4];
    switch (command[0]) {
    case 0xB7:                                     // 데이터 읽기
    case 0x00:                                     // 헤더 읽기 (암호화 전 모드)
        if (readRom && romSize) {
            if (command[0] == 0x00) addr = 0;
            else if (addr < 0x8000) addr = 0x8000 + (addr & 0x1FF);   // 보안 영역은 직접 못 읽음 (실제 동작)
            // B7은 4KB 경계에서 같은 블록의 처음으로 감음 → 최대 몇 조각으로 나눠 읽음
            size_t i = 0;
            while (i < len) {
                size_t p = command[0] == 0xB7 ? (addr & ~0xFFFu) + ((addr + i) & 0xFFF) : (addr + i) % romSize;
                size_t n = len - i;
                if (command[0] == 0xB7) n = std::min(n, size_t(0x1000 - ((addr + i) & 0xFFF)));
                if (p < romSize) readRom(p, &buffer[i], std::min(n, romSize - p));   // 파일 끝 넘어서는 0xFF 그대로
                i += n;
            }
        }
        break;
    case 0xB8: case 0x90: {                        // 칩 ID
        uint32_t id = chipId(romSize);
        for (size_t i = 0; i < len; ++i) buffer[i] = uint8_t(id >> ((i & 3) * 8));
        break;
    }
    default: break;                                // 그 밖의 명령: 0xFF
    }

    if (len == 0) { romCtrl &= ~0x80000000u; transferDone = true; return; }
    romCtrl |= 0x00800000u;                        // 데이터 준비됨
}

uint32_t Card::readData() {
    if (!transferActive() || readPos >= buffer.size()) return 0xFFFFFFFFu;
    uint32_t v = buffer[readPos] | (buffer[readPos + 1] << 8) | (buffer[readPos + 2] << 16) | (uint32_t(buffer[readPos + 3]) << 24);
    readPos += 4;
    if (readPos >= buffer.size()) {                // 다 읽음 → 전송 끝
        romCtrl &= ~0x80800000u;
        transferDone = true;
    }
    return v;
}

// ─────────────── 세이브 메모리 (SPI) ───────────────
int Card::addrBytes() const {
    switch (saveType) {
    case SaveType::Eeprom512: return 1;
    case SaveType::Eeprom8K: case SaveType::Eeprom64K: return 2;
    default: return 3;
    }
}

void Card::setType(SaveType t) {
    static const size_t sizes[] = {0, 512, 8 << 10, 64 << 10, 128 << 10, 256 << 10, 512 << 10, 1 << 20};
    saveType = t;
    save.resize(sizes[int(t)], 0xFF);
}

void Card::loadSave(const std::vector<uint8_t>& data) {
    // 파일 크기로 종류 추정 [추측: 128KB 이하는 EEPROM, 그 이상은 FLASH]
    switch (data.size()) {
    case 512: setType(SaveType::Eeprom512); break;
    case 8 << 10: setType(SaveType::Eeprom8K); break;
    case 64 << 10: setType(SaveType::Eeprom64K); break;
    case 128 << 10: setType(SaveType::Eeprom128K); break;
    case 256 << 10: setType(SaveType::Flash256K); break;
    case 512 << 10: setType(SaveType::Flash512K); break;
    case 1 << 20: setType(SaveType::Flash1M); break;
    default: return;                               // 알 수 없는 크기 → 무시하고 자동 판별
    }
    std::copy(data.begin(), data.end(), save.begin());
    saveDirty = false;
}

void Card::writeSpiData(uint8_t v) {
    if (!(spiCnt & 0x2000) || !(spiCnt & 0x8000)) return;   // SPI(세이브) 모드가 아님
    spiData = spiByte(v);
    if (!(spiCnt & 0x40)) spiEnd();                // '칩 선택 유지' 비트가 꺼져 있으면 이 바이트로 명령 끝
}

uint8_t Card::spiByte(uint8_t in) {
    if (!inCommand) {                              // 명령의 첫 바이트
        inCommand = true;
        spiCmd = in; spiPos = 0; spiAddr = 0;
        detectBytes.assign(1, in);
        if (in == 0x06) writeEnable = true;        // 쓰기 허용
        if (in == 0x04) writeEnable = false;       // 쓰기 금지
        return 0xFF;
    }
    if (saveType == SaveType::Unknown) {           // 종류를 모름 → 모아 두었다가 명령이 끝나면 판별
        detectBytes.push_back(in);
        if (spiCmd == 0x05) return 0x00;           // 상태: 준비됨
        if (spiCmd == 0x9F) setType(SaveType::Flash512K);   // ID 읽기는 FLASH만 지원 → FLASH로 확정 [추측]
        else return 0xFF;
    }
    uint8_t out = 0xFF;
    int ab = addrBytes();
    switch (spiCmd) {
    case 0x05: out = writeEnable ? 0x02 : 0x00; break;            // 상태 레지스터
    case 0x9F: out = spiPos == 0 ? 0x20 : spiPos == 1 ? 0x40 : 0x12; break;  // FLASH ID [추측]
    case 0x03: case 0x0B:                                          // 읽기 (0x0B: 512B EEPROM 위쪽 절반, 또는 FLASH 빠른 읽기)
        if (int(spiPos) < ab) { spiAddr = (spiAddr << 8) | in; break; }
        if (spiCmd == 0x0B && saveType >= SaveType::Flash256K && int(spiPos) == ab) break; // FLASH 빠른 읽기: 빈 바이트 1개
        {
            uint32_t a = spiAddr + ((spiCmd == 0x0B && saveType == SaveType::Eeprom512) ? 0x100 : 0);
            out = save.empty() ? 0xFF : save[a % save.size()];
            ++spiAddr;
        }
        break;
    case 0x02: case 0x0A:                                          // 쓰기 (0x0A: 512B 위쪽 / FLASH 페이지 쓰기)
        if (int(spiPos) < ab) { spiAddr = (spiAddr << 8) | in; break; }
        if (!save.empty()) {
            uint32_t a = spiAddr + ((spiCmd == 0x0A && saveType == SaveType::Eeprom512) ? 0x100 : 0);
            save[a % save.size()] = in;
            saveDirty = true;
            ++spiAddr;
        }
        break;
    case 0xD8: case 0xDB:                                          // FLASH 지우기 (섹터 64KB / 페이지 256B)
        if (int(spiPos) < ab) spiAddr = (spiAddr << 8) | in;
        if (int(spiPos) == ab - 1 && !save.empty()) {
            uint32_t size = spiCmd == 0xD8 ? 0x10000 : 0x100;
            uint32_t start = spiAddr & ~(size - 1);
            for (uint32_t i = 0; i < size; ++i) save[(start + i) % save.size()] = 0xFF;
            saveDirty = true;
        }
        break;
    default: break;
    }
    ++spiPos;
    return out;
}

void Card::spiEnd() {
    inCommand = false;
    if (spiCmd == 0x02 || spiCmd == 0x0A) writeEnable = false;   // 쓰기 후 자동으로 쓰기 금지
    if (saveType != SaveType::Unknown || detectBytes.size() < 6) return;
    // 자동 판별: 읽기/쓰기 명령의 전체 길이 = 1(명령) + 주소 + 데이터.
    // 게임은 데이터를 보통 4의 배수로 주고받으므로, (길이-1)을 4로 나눈 나머지가 주소 바이트 수 [추측: 휴리스틱]
    uint8_t cmd = detectBytes[0];
    if (cmd != 0x02 && cmd != 0x03 && cmd != 0x0A && cmd != 0x0B) return;
    int ab = int((detectBytes.size() - 1) % 4);
    if (ab == 1) setType(SaveType::Eeprom512);
    else if (ab == 2) setType(SaveType::Eeprom64K);
    else if (ab == 3) setType(SaveType::Flash512K);
    else return;
    if (cmd == 0x02 || cmd == 0x0A) {              // 판별에 쓰인 쓰기 명령은 지금 다시 적용 (데이터 잃지 않게)
        std::vector<uint8_t> replay = detectBytes;
        inCommand = false;
        bool we = writeEnable;
        for (uint8_t b : replay) spiByte(b);
        writeEnable = we;
        inCommand = false;
    }
}

} // namespace nds
