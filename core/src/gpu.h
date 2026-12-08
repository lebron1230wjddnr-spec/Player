// gpu.h — 2D 그래픽 엔진 2개(A, B)를 한 줄(scanline)씩 그립니다.
// 실제 DS도 한 줄씩 그리기 때문에, 줄마다 바뀌는 효과(HBlank DMA로 스크롤 바꾸기 등)도 재현됩니다.
//
// 한 줄을 그리는 순서 (인과관계):
//   ① 배경(BG) 0~3 과 스프라이트(OBJ)를 각자 줄 버퍼에 그림
//   ② 창(Window)이 이 픽셀에서 어떤 층을 보여줄지 결정
//   ③ 우선순위가 가장 높은 층(맨 위)과 그 다음 층을 고름
//   ④ 반투명/밝게/어둡게 효과 적용 → ⑤ 마스터 밝기 → 화면 픽셀
#pragma once
#include <cstdint>
#include "memory.h"

namespace nds {

constexpr int kWidth = 256, kHeight = 192;

class Gpu {
public:
    explicit Gpu(Memory& m) : mem(m) {}
    uint32_t top[kWidth * kHeight] = {};      // ARGB8888 (안드로이드 Bitmap 형식)
    uint32_t bottom[kWidth * kHeight] = {};

    void renderLine(int line);                // 보이는 줄(0~191)마다 호출

    static uint32_t rgb555ToArgb(uint16_t c) {  // DS는 색당 5비트 → 8비트로 늘림
        uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
        return 0xFF000000u | (r << 16) | (g << 8) | b;
    }

private:
    Memory& mem;

    // 층 번호: 0~3 = BG, 4 = OBJ, 5 = 배경색(backdrop)
    static constexpr uint32_t kOpaque = 0x80000000u;  // 줄 버퍼에서 '그려진 픽셀' 표시
    uint32_t bgLine[4][kWidth];                        // kOpaque | RGB555
    struct ObjPixel { uint16_t color; uint8_t prio; uint8_t kind; uint8_t alpha; }; // kind: 0=없음 1=일반 2=반투명 3=비트맵
    ObjPixel objLine[kWidth];
    bool objWindow[kWidth];
    uint8_t bg0Alpha3d[kWidth];                       // BG0이 3D일 때 픽셀 투명도 (0~31)
    bool bg0Is3d = false;

    int32_t affX[2][2] = {}, affY[2][2] = {};          // [엔진][BG2/BG3] 확대/회전 기준점 (줄마다 이동)

    // 엔진별 메모리 정보
    struct Engine {
        int id;                    // 0=A, 1=B
        uint32_t dispcnt;
        uint8_t* const* bgVram; int bgPages;
        uint8_t* const* objVram; int objPages;
        uint32_t palBase;          // 팔레트 위치 (A: 0, B: 0x400)
        uint32_t oamBase;          // OAM 위치 (A: 0, B: 0x400)
    };
    Engine engine(int id) const;
    uint16_t reg(const Engine& e, uint32_t off) const { return mem.gpuReg16(e.id, off); }
    uint16_t pal(const Engine& e, uint32_t index) const { return loadLE<uint16_t>(mem.palette, e.palBase + index * 2) & 0x7FFF; }
    uint16_t extPalBg(const Engine& e, int slot, uint32_t index) const;
    uint16_t extPalObj(const Engine& e, uint32_t index) const;

    void renderEngine(const Engine& e, int line, uint32_t* out);
    void drawTextBg(const Engine& e, int bg, int line);
    void draw3d(const Engine& e, int line);
    void drawAffineBg(const Engine& e, int bg, bool extended);
    void drawSprites(const Engine& e, int line);
    void compose(const Engine& e, int line, uint32_t* out);
    void reloadAffine(int engineId, int which);
};

} // namespace nds
