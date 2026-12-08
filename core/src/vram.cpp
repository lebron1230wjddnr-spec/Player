#include "vram.h"

namespace nds {

constexpr uint32_t Vram::kBankSize[];

Vram::Vram() {
    for (int b = 0; b < kBanks; ++b) bank[b].assign(kBankSize[b], 0);
}

// 뱅크 b의 앞쪽 bytes 만큼을 표의 firstPage 위치부터 연결
void Vram::mapPages(uint8_t** table, int tablePages, uint32_t firstPage, int b, uint32_t bytes) {
    for (uint32_t i = 0; i * kPage < bytes; ++i) {
        uint32_t page = firstPage + i;
        if (int(page) < tablePages) table[page] = bank[b].data() + i * kPage;   // [단순화] 겹치면 나중 것이 이김
    }
}

void Vram::remap() {
    for (int i = 0; i < 41; ++i) lcdc[i] = nullptr;
    for (int i = 0; i < 32; ++i) abg[i] = tex[i] = nullptr;
    for (int i = 0; i < 16; ++i) aobj[i] = arm7[i] = nullptr;
    for (int i = 0; i < 8; ++i) bbg[i] = bobj[i] = nullptr;
    for (int i = 0; i < 6; ++i) texPal[i] = nullptr;
    for (int i = 0; i < 4; ++i) abgExtPal[i] = bbgExtPal[i] = nullptr;
    aobjExtPal = bobjExtPal = nullptr;

    // LCDC(직접 쓰기 창구)에서 각 뱅크의 시작 위치 (16KB 단위)
    static const uint32_t lcdcPage[kBanks] = {0, 8, 16, 24, 32, 36, 37, 38, 40};

    for (int b = 0; b < kBanks; ++b) {
        if (!(cnt[b] & 0x80)) continue;                   // 꺼진 뱅크
        unsigned mst = cnt[b] & 7, ofs = (cnt[b] >> 3) & 3;
        uint32_t size = kBankSize[b];
        uint8_t* base = bank[b].data();
        switch (b) {
        case 0: case 1:                                   // A, B (128KB)
            switch (mst & 3) {
            case 0: mapPages(lcdc, 41, lcdcPage[b], b, size); break;
            case 1: mapPages(abg, 32, ofs * 8, b, size); break;
            case 2: mapPages(aobj, 16, (ofs & 1) * 8, b, size); break;
            case 3: mapPages(tex, 32, ofs * 8, b, size); break;
            }
            break;
        case 2: case 3:                                   // C, D (128KB)
            switch (mst) {
            case 0: mapPages(lcdc, 41, lcdcPage[b], b, size); break;
            case 1: mapPages(abg, 32, ofs * 8, b, size); break;
            case 2: mapPages(arm7, 16, (ofs & 1) * 8, b, size); break;
            case 3: mapPages(tex, 32, ofs * 8, b, size); break;
            case 4: if (b == 2) mapPages(bbg, 8, 0, b, size); else mapPages(bobj, 8, 0, b, size); break;
            }
            break;
        case 4:                                           // E (64KB)
            switch (mst) {
            case 0: mapPages(lcdc, 41, lcdcPage[b], b, size); break;
            case 1: mapPages(abg, 32, 0, b, size); break;
            case 2: mapPages(aobj, 16, 0, b, size); break;
            case 3: for (int i = 0; i < 4; ++i) texPal[i] = base + i * kPage; break;
            case 4: for (int i = 0; i < 4; ++i) abgExtPal[i] = base + i * 0x2000; break;
            }
            break;
        case 5: case 6: {                                 // F, G (16KB)
            uint32_t page = (ofs & 1) + (ofs >> 1) * 4;   // 16KB 단위로 0,1,4,5 위치
            switch (mst) {
            case 0: mapPages(lcdc, 41, lcdcPage[b], b, size); break;
            case 1: mapPages(abg, 32, page, b, size); break;
            case 2: mapPages(aobj, 16, page, b, size); break;
            case 3: { uint32_t s = (ofs & 1) + (ofs >> 1) * 4; if (s < 6) texPal[s] = base; break; }
            case 4: abgExtPal[(ofs & 1) * 2] = base; abgExtPal[(ofs & 1) * 2 + 1] = base + 0x2000; break;
            case 5: aobjExtPal = base; break;
            }
            break;
        }
        case 7:                                           // H (32KB)
            switch (mst & 3) {
            case 0: mapPages(lcdc, 41, lcdcPage[b], b, size); break;
            case 1: mapPages(bbg, 8, 0, b, size); break;
            case 2: for (int i = 0; i < 4; ++i) bbgExtPal[i] = base + i * 0x2000; break;
            }
            break;
        case 8:                                           // I (16KB)
            switch (mst & 3) {
            case 0: mapPages(lcdc, 41, lcdcPage[b], b, size); break;
            case 1: mapPages(bbg, 8, 2, b, size); break;  // 0x06208000
            case 2: mapPages(bobj, 8, 0, b, size); break;
            case 3: bobjExtPal = base; break;
            }
            break;
        }
    }
}

uint8_t* Vram::cpuPtr9(uint32_t a) {
    uint32_t off;
    uint8_t* p = nullptr;
    switch ((a >> 21) & 7) {                              // 0x06000000부터 2MB 단위 구역
    case 0: off = a & 0x7FFFF; p = abg[off / kPage]; break;          // 엔진A 배경 (512KB 반복)
    case 1: off = a & 0x1FFFF; p = bbg[off / kPage]; break;          // 엔진B 배경
    case 2: off = a & 0x3FFFF; p = aobj[off / kPage]; break;         // 엔진A 스프라이트
    case 3: off = a & 0x1FFFF; p = bobj[off / kPage]; break;         // 엔진B 스프라이트
    default:
        off = a & 0xFFFFF;                                           // LCDC
        if (off >= 41 * kPage) return nullptr;
        p = lcdc[off / kPage]; break;
    }
    return p ? p + (off % kPage) : nullptr;
}

uint8_t* Vram::cpuPtr7(uint32_t a) {
    uint32_t off = a & 0x3FFFF;
    uint8_t* p = arm7[off / kPage];
    return p ? p + (off % kPage) : nullptr;
}

uint8_t Vram::vramStat() const {
    uint8_t s = 0;
    if ((cnt[2] & 0x87) == 0x82) s |= 1;
    if ((cnt[3] & 0x87) == 0x82) s |= 2;
    return s;
}

} // namespace nds
