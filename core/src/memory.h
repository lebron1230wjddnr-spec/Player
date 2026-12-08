// memory.h — DS 메모리맵(Memory Map)과 I/O 레지스터
// ARM9과 ARM7은 같은 메인 RAM을 공유하지만, 보이는 주소 공간이 조금 다릅니다.
#pragma once
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace nds {

// CPU가 메모리를 읽고 쓰는 통로. ARM9용/ARM7용 두 가지 구현이 있습니다.
class Bus {
public:
    virtual ~Bus() = default;
    virtual uint8_t  read8(uint32_t a) = 0;
    virtual uint16_t read16(uint32_t a) = 0;
    virtual uint32_t read32(uint32_t a) = 0;
    virtual void write8(uint32_t a, uint8_t v) = 0;
    virtual void write16(uint32_t a, uint16_t v) = 0;
    virtual void write32(uint32_t a, uint32_t v) = 0;
};

// 실제 저장 공간과 I/O 레지스터 값을 들고 있는 곳
struct Memory {
    std::vector<uint8_t> mainRam   = std::vector<uint8_t>(4 * 1024 * 1024); // 0x02000000, 4MB
    std::vector<uint8_t> sharedWram= std::vector<uint8_t>(32 * 1024);       // 0x03000000, 32KB
    std::vector<uint8_t> arm7Wram  = std::vector<uint8_t>(64 * 1024);       // 0x03800000, 64KB (ARM7 전용)
    std::vector<uint8_t> palette   = std::vector<uint8_t>(2 * 1024);        // 0x05000000, 엔진A 1KB + 엔진B 1KB
    std::vector<uint8_t> vramA     = std::vector<uint8_t>(128 * 1024);      // 0x06800000 (LCDC 모드의 VRAM 뱅크 A)
    std::vector<uint8_t> oam       = std::vector<uint8_t>(2 * 1024);        // 0x07000000

    // 자주 쓰는 I/O 레지스터
    uint32_t dispcntA = 0, dispcntB = 0;
    uint16_t dispstat = 0, vcount = 0;
    uint16_t keyinput = 0x03FF;   // 0=눌림, 1=안눌림 (Active Low)
    uint16_t extkeyin = 0x007F;   // ARM7 전용: X, Y, 펜 눌림, 힌지
    uint16_t powcnt1  = 0x820F;   // [추측] 펌웨어가 부팅 후 남겨두는 값. bit15=1 → 엔진A가 위 화면
    std::unordered_map<uint32_t, uint16_t> otherIo; // 아직 구현 안 된 레지스터는 값만 저장

    uint16_t ioRead16(uint32_t a, bool arm9);
    void     ioWrite16(uint32_t a, uint16_t v, bool arm9);
};

template <typename T> inline T loadLE(const std::vector<uint8_t>& m, uint32_t off) {
    T v; std::memcpy(&v, &m[off], sizeof(T)); return v;   // DS와 안드로이드 모두 리틀엔디언
}
template <typename T> inline void storeLE(std::vector<uint8_t>& m, uint32_t off, T v) {
    std::memcpy(&m[off], &v, sizeof(T));
}

// 주소 → 실제 저장 공간 포인터를 찾는 공통 로직을 템플릿으로 묶은 버스
class CpuBus : public Bus {
public:
    CpuBus(Memory& m, bool arm9) : mem(m), isArm9(arm9) {}
    uint8_t  read8(uint32_t a) override  { return read<uint8_t>(a); }
    uint16_t read16(uint32_t a) override { return read<uint16_t>(a & ~1u); }
    uint32_t read32(uint32_t a) override { return read<uint32_t>(a & ~3u); }
    void write8(uint32_t a, uint8_t v) override   { write<uint8_t>(a, v); }
    void write16(uint32_t a, uint16_t v) override { write<uint16_t>(a & ~1u, v); }
    void write32(uint32_t a, uint32_t v) override { write<uint32_t>(a & ~3u, v); }

private:
    Memory& mem;
    bool isArm9;

    // 주소를 보고 어느 메모리 영역인지 결정. 없으면 nullptr (=I/O 또는 미구현)
    std::vector<uint8_t>* region(uint32_t a, uint32_t& off);

    template <typename T> T read(uint32_t a) {
        uint32_t off;
        if (auto* r = region(a, off)) return loadLE<T>(*r, off);
        if ((a >> 24) == 0x04) {
            if (sizeof(T) == 4) return mem.ioRead16(a, isArm9) | (uint32_t(mem.ioRead16(a + 2, isArm9)) << 16);
            uint16_t h = mem.ioRead16(a & ~1u, isArm9);
            return sizeof(T) == 1 ? T((a & 1) ? h >> 8 : h & 0xFF) : T(h);
        }
        return 0; // 미구현/빈 영역. 실제 기기는 '열린 버스' 값을 돌려줌 [단순화]
    }
    template <typename T> void write(uint32_t a, T v) {
        uint32_t off;
        if (auto* r = region(a, off)) { storeLE<T>(*r, off, v); return; }
        if ((a >> 24) == 0x04) {
            if (sizeof(T) == 4) { mem.ioWrite16(a, uint16_t(v), isArm9); mem.ioWrite16(a + 2, uint16_t(uint32_t(v) >> 16), isArm9); }
            else if (sizeof(T) == 2) mem.ioWrite16(a, uint16_t(v), isArm9);
            else { // 8비트 쓰기 → 16비트 읽고-고치고-쓰기
                uint16_t h = mem.ioRead16(a & ~1u, isArm9);
                h = (a & 1) ? uint16_t((h & 0x00FF) | (uint16_t(v) << 8)) : uint16_t((h & 0xFF00) | uint8_t(v));
                mem.ioWrite16(a & ~1u, h, isArm9);
            }
        }
    }
};

} // namespace nds
