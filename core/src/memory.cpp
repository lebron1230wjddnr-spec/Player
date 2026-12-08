#include "memory.h"

namespace nds {

std::vector<uint8_t>* CpuBus::region(uint32_t a, uint32_t& off) {
    switch (a >> 24) {
    case 0x02: off = a & 0x3FFFFF; return &mem.mainRam;              // 4MB, 미러링
    case 0x03:
        if (!isArm9 && a >= 0x03800000) { off = a & 0xFFFF; return &mem.arm7Wram; }
        off = a & 0x7FFF; return &mem.sharedWram;                      // [단순화] WRAMCNT 분배 무시
    case 0x05: if (isArm9) { off = a & 0x7FF; return &mem.palette; } break;
    case 0x06:
        if (isArm9 && a >= 0x06800000 && a < 0x06820000) { off = a & 0x1FFFF; return &mem.vramA; }
        break; // TODO: 나머지 VRAM 뱅크 B~I와 BG/OBJ 매핑
    case 0x07: if (isArm9) { off = a & 0x7FF; return &mem.oam; } break;
    }
    return nullptr; // TODO: ITCM/DTCM(ARM9 내부 고속 메모리), BIOS, 게임카드 버스
}

uint16_t Memory::ioRead16(uint32_t a, bool arm9) {
    switch (a) {
    case 0x04000000: return arm9 ? uint16_t(dispcntA) : 0;
    case 0x04000002: return arm9 ? uint16_t(dispcntA >> 16) : 0;
    case 0x04000004: return dispstat;
    case 0x04000006: return vcount;
    case 0x04000130: return keyinput;
    case 0x04000136: return arm9 ? 0 : extkeyin;
    case 0x04000304: return arm9 ? powcnt1 : 0;
    case 0x04001000: return arm9 ? uint16_t(dispcntB) : 0;
    case 0x04001002: return arm9 ? uint16_t(dispcntB >> 16) : 0;
    }
    auto it = otherIo.find(a | (arm9 ? 0 : 0x80000000u));
    return it == otherIo.end() ? 0 : it->second;
}

void Memory::ioWrite16(uint32_t a, uint16_t v, bool arm9) {
    switch (a) {
    case 0x04000000: if (arm9) dispcntA = (dispcntA & 0xFFFF0000) | v; return;
    case 0x04000002: if (arm9) dispcntA = (dispcntA & 0x0000FFFF) | (uint32_t(v) << 16); return;
    case 0x04000004: dispstat = (dispstat & 0x0007) | (v & 0xFFF8); return; // 하위 3비트는 읽기 전용 상태
    case 0x04000006: case 0x04000130: case 0x04000136: return;             // 읽기 전용
    case 0x04000304: if (arm9) powcnt1 = v; return;
    case 0x04001000: if (arm9) dispcntB = (dispcntB & 0xFFFF0000) | v; return;
    case 0x04001002: if (arm9) dispcntB = (dispcntB & 0x0000FFFF) | (uint32_t(v) << 16); return;
    }
    otherIo[a | (arm9 ? 0 : 0x80000000u)] = v; // TODO: 타이머, DMA, IRQ, IPC, SPI(터치), 사운드...
}

} // namespace nds
