// vram.h — VRAM 뱅크 A~I 와 '어디에 연결할지' 설정(VRAMCNT)
// DS의 그래픽 메모리는 9개 뱅크로 나뉘어 있고, 게임이 각 뱅크를 용도(배경/스프라이트/텍스처/팔레트…)에
// 맞게 연결합니다. 같은 뱅크라도 설정에 따라 보이는 주소가 바뀌므로, 16KB 단위 '주소 → 뱅크' 표를 만들어 둡니다.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace nds {

struct Vram {
    static constexpr int kBanks = 9;                               // A B C D E F G H I
    static constexpr uint32_t kBankSize[kBanks] = {128 << 10, 128 << 10, 128 << 10, 128 << 10,
                                                   64 << 10, 16 << 10, 16 << 10, 32 << 10, 16 << 10};
    static constexpr uint32_t kPage = 16 << 10;                    // 16KB 단위 표

    std::vector<uint8_t> bank[kBanks];
    uint8_t cnt[kBanks] = {};                                      // bit0-2 용도(MST), bit3-4 위치(OFS), bit7 켜기

    // 용도별 '주소 → 실제 메모리' 표 (nullptr = 연결 안 됨 → 0으로 읽힘)
    uint8_t* lcdc[41] = {};      // 0x06800000~ : CPU가 직접 쓰는 창구 (656KB)
    uint8_t* abg[32] = {};       // 엔진A 배경   0x06000000~ (최대 512KB)
    uint8_t* bbg[8] = {};        // 엔진B 배경   0x06200000~ (128KB)
    uint8_t* aobj[16] = {};      // 엔진A 스프라이트 0x06400000~ (256KB)
    uint8_t* bobj[8] = {};       // 엔진B 스프라이트 0x06600000~ (128KB)
    uint8_t* arm7[16] = {};      // ARM7이 보는 0x06000000~ (256KB)
    uint8_t* tex[32] = {};       // 3D 텍스처 (512KB) — CPU 주소 없음, 3D 엔진 전용
    uint8_t* texPal[6] = {};     // 3D 텍스처 팔레트 (6 × 16KB)
    uint8_t* abgExtPal[4] = {};  // 확장 팔레트 (슬롯당 8KB)
    uint8_t* bbgExtPal[4] = {};
    uint8_t* aobjExtPal = nullptr;
    uint8_t* bobjExtPal = nullptr;

    Vram();
    void setCnt(int b, uint8_t v) { cnt[b] = v; remap(); }
    void remap();

    // ARM9 CPU 주소(0x06xxxxxx) → 메모리 포인터. 없으면 nullptr
    uint8_t* cpuPtr9(uint32_t a);
    uint8_t* cpuPtr7(uint32_t a);
    uint8_t vramStat() const;    // ARM7용: 뱅크 C/D가 ARM7에 연결됐는지

    // 그래픽 엔진이 읽을 때 쓰는 도우미
    static uint16_t read16(uint8_t* const* table, int pages, uint32_t off) {
        uint8_t* p = table[(off / kPage) % pages];
        if (!p) return 0;
        uint16_t v; std::memcpy(&v, p + (off % kPage), 2); return v;
    }
    static uint8_t read8(uint8_t* const* table, int pages, uint32_t off) {
        uint8_t* p = table[(off / kPage) % pages];
        return p ? p[off % kPage] : 0;
    }

private:
    void mapPages(uint8_t** table, int tablePages, uint32_t firstPage, int b, uint32_t bytes);
};

} // namespace nds
