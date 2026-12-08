#include "gpu.h"

namespace nds {

void Gpu::renderEngine(uint32_t dispcnt, bool engineA, uint32_t* out) {
    unsigned mode = (dispcnt >> 16) & 3;   // 0=꺼짐, 1=일반 2D, 2=VRAM 직접 표시(엔진A만), 3=메인메모리 표시
    if (mode == 0) { for (int i = 0; i < kWidth * kHeight; ++i) out[i] = 0xFFFFFFFF; return; } // 꺼짐 = 흰 화면
    if (mode == 2 && engineA) {
        // TODO: 지금은 뱅크 A만. 실제로는 DISPCNT bit18-19로 뱅크 A~D 선택
        for (int i = 0; i < kWidth * kHeight; ++i) out[i] = rgb555ToArgb(loadLE<uint16_t>(mem.vramA, i * 2));
        return;
    }
    // TODO: 배경(BG) 0~3 타일/비트맵, 스프라이트(OBJ), 창(Window), 블렌딩, 엔진A의 3D 레이어
    uint16_t backdrop = loadLE<uint16_t>(mem.palette, engineA ? 0 : 0x400);
    uint32_t c = rgb555ToArgb(backdrop);
    for (int i = 0; i < kWidth * kHeight; ++i) out[i] = c;
}

void Gpu::renderFrame() {
    bool aOnTop = mem.powcnt1 & 0x8000;     // POWCNT1 bit15: 엔진A를 위 화면에
    renderEngine(mem.dispcntA, true,  aOnTop ? top : bottom);
    renderEngine(mem.dispcntB, false, aOnTop ? bottom : top);
}

} // namespace nds
