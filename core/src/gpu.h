// gpu.h — 화면 그리기. 지금은 'VRAM 직접 표시' 모드만 실제로 그립니다.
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
    void renderFrame();

    static uint32_t rgb555ToArgb(uint16_t c) {  // DS는 색당 5비트 → 8비트로 늘림
        uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
        return 0xFF000000u | (r << 16) | (g << 8) | b;
    }
private:
    Memory& mem;
    void renderEngine(uint32_t dispcnt, bool engineA, uint32_t* out);
};

} // namespace nds
