#include "rom.h"
#include <cstring>

namespace nds {

static uint32_t rd32(const uint8_t* b, size_t o) { uint32_t v; std::memcpy(&v, &b[o], 4); return v; }

static std::string cleanText(const uint8_t* b, size_t o, size_t n) {
    std::string s;
    for (size_t i = 0; i < n && b[o + i]; ++i) s += (b[o + i] >= 0x20 && b[o + i] < 0x7F) ? char(b[o + i]) : '?';
    return s;
}

static bool inMainRam(uint32_t a, uint32_t size) { return a >= 0x02000000 && uint64_t(a) + size <= 0x02400000; }

bool parseRomHeader(const uint8_t* rom, size_t romSize, RomInfo& out, std::string& err) {
    return parseRomHeaderSized(rom, romSize, romSize, out, err);
}

bool parseRomHeaderSized(const uint8_t* rom, size_t headerLen, size_t romSize, RomInfo& out, std::string& err) {
    if (headerLen < 0x200 || romSize < 0x200) { err = "파일이 너무 작습니다 (DS 헤더 512바이트보다 작음)"; return false; }
    out.title = cleanText(rom, 0x000, 12);
    out.gameCode = cleanText(rom, 0x00C, 4);
    auto load = [&](size_t o, CpuImage& c) {
        c.romOffset = rd32(rom, o); c.entry = rd32(rom, o + 4);
        c.ramAddress = rd32(rom, o + 8); c.size = rd32(rom, o + 12);
    };
    load(0x20, out.arm9);
    load(0x30, out.arm7);

    for (auto* c : {&out.arm9, &out.arm7}) {
        const char* who = (c == &out.arm9) ? "ARM9" : "ARM7";
        if (c->size == 0 || uint64_t(c->romOffset) + c->size > romSize) {
            err = std::string(who) + " 코드 위치가 파일 범위를 벗어납니다 (손상된 파일이거나 DS ROM이 아님)";
            return false;
        }
    }
    if (!inMainRam(out.arm9.ramAddress, out.arm9.size)) { err = "ARM9 적재 주소가 메인 RAM 밖입니다"; return false; }
    bool arm7Ok = inMainRam(out.arm7.ramAddress, out.arm7.size) ||
                  (out.arm7.ramAddress >= 0x037F8000 && uint64_t(out.arm7.ramAddress) + out.arm7.size <= 0x03810000);
    if (!arm7Ok) { err = "ARM7 적재 주소가 허용 범위 밖입니다"; return false; }
    // TODO: ARM9 보안 영역(Secure Area, 0x4000~0x7FFF) 암호화 처리 — 상용 덤프는 대부분 이미 복호화됨 [추측]
    return true;
}

} // namespace nds
