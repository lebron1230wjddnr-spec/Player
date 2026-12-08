#include "memory.h"
#include <cmath>

namespace nds {

std::vector<uint8_t>* CpuBus::region(uint32_t a, uint32_t& off) {
    if (isArm9) {   // ARM9 내부 고속 메모리가 다른 영역보다 우선
        if (mem.itcmOn && a < mem.itcmSize) { off = a & 0x7FFF; return &mem.itcm; }
        if (mem.dtcmOn && a >= mem.dtcmBase && a - mem.dtcmBase < mem.dtcmSize) {
            off = (a - mem.dtcmBase) & 0x3FFF; return &mem.dtcm;
        }
    }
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
    return nullptr; // TODO: BIOS, 게임카드 버스
}

static inline uint32_t merge(uint32_t old, uint32_t v, uint32_t mask) { return (old & ~mask) | (v & mask); }

// ─────────────── IPC FIFO: ARM9 ↔ ARM7 우편함 (각자 16칸) ───────────────
uint32_t Memory::fifoCntValue(bool arm9) {
    CpuIo& me = arm9 ? io9 : io7;
    CpuIo& other = arm9 ? io7 : io9;
    uint32_t v = me.fifoCnt & 0x8404;                                // 설정 비트(IRQ 허용, 오류, 사용)
    if (me.sendFifo.empty()) v |= 1u << 0;
    if (me.sendFifo.size() >= 16) v |= 1u << 1;
    if (other.sendFifo.empty()) v |= 1u << 8;                        // 받을 것 없음
    if (other.sendFifo.size() >= 16) v |= 1u << 9;
    return v;
}

// ─────────────── 타이머 ───────────────
void Memory::writeTimer(CpuIo& io, int n, uint32_t v, uint32_t mask) {
    Timer& t = io.timers[n];
    if (mask & 0xFFFF) t.reload = uint16_t(merge(t.reload, v, mask));
    if (mask & 0xFFFF0000) {
        uint16_t newCtl = uint16_t(merge(uint32_t(t.control) << 16, v, mask) >> 16);
        if (!(t.control & 0x80) && (newCtl & 0x80)) { t.counter = t.reload; t.sub = 0; } // 켜지는 순간 초기값
        t.control = newCtl;
    }
}

void Memory::tickTimers(int cycles) {
    static const unsigned shifts[4] = {0, 6, 8, 10};                 // 1, 64, 256, 1024 분주
    for (int c = 0; c < 2; ++c) {
        CpuIo& io = c ? io7 : io9;
        uint32_t carry = 0;                                          // 앞 타이머 넘침 횟수 (연쇄용)
        for (int n = 0; n < 4; ++n) {
            Timer& t = io.timers[n];
            uint32_t inc = 0;
            if (t.control & 0x80) {
                if (n > 0 && (t.control & 0x04)) inc = carry;       // 연쇄: 앞 타이머가 넘칠 때만 +1
                else {
                    t.sub += uint32_t(cycles);
                    inc = t.sub >> shifts[t.control & 3];
                    t.sub &= (1u << shifts[t.control & 3]) - 1;
                }
            }
            carry = 0;
            if (!inc) continue;
            t.counter += inc;
            while (t.counter > 0xFFFF) {                             // 넘침 → 초기값부터 다시
                t.counter = t.counter - 0x10000 + t.reload;
                ++carry;
                if (t.control & 0x40) io.request(IrqTimer0 << n);
                if (t.reload == 0xFFFF && t.counter == 0xFFFF) break;  // 무한 넘침 방지
            }
        }
    }
}

// ─────────────── 나눗셈기 / 제곱근 (값을 쓰는 즉시 계산, '계산 중' 상태 없음 [단순화]) ───────────────
void Memory::updateDivider() {
    int64_t num = divNumer, den = divDenom;
    switch (divCnt & 3) {
    case 0: num = int32_t(num); den = int32_t(den); break;           // 32 / 32
    case 1: den = int32_t(den); break;                               // 64 / 32
    default: break;                                                  // 64 / 64
    }
    divCnt = uint16_t((divCnt & ~0x4000) | (divDenom == 0 ? 0x4000 : 0));  // 0으로 나누기 표시
    if (den == 0) { divResult = num < 0 ? 1 : -1; divRemain = num; return; }
    if (num == INT64_MIN && den == -1) { divResult = num; divRemain = 0; return; }
    divResult = num / den; divRemain = num % den;
}

void Memory::updateSqrt() {
    uint64_t v = (sqrtCnt & 1) ? sqrtParam : uint32_t(sqrtParam);
    uint64_t r = uint64_t(std::sqrt(double(v)));
    while (r * r > v) --r;
    while ((r + 1) * (r + 1) <= v) ++r;
    sqrtResult = uint32_t(r);
}

// ─────────────── I/O 읽기 ───────────────
uint32_t Memory::ioRead32(uint32_t a, bool arm9) {
    CpuIo& io = arm9 ? io9 : io7;
    switch (a) {
    case 0x04000000: return arm9 ? dispcntA : 0;
    case 0x04000004: return io.dispstat | (uint32_t(vcount) << 16);
    case 0x04000100: case 0x04000104: case 0x04000108: case 0x0400010C: {
        const Timer& t = io.timers[(a >> 2) & 3];
        return uint16_t(t.counter) | (uint32_t(t.control) << 16);
    }
    case 0x04000130: return keyinput;
    case 0x04000134: return arm9 ? 0 : (uint32_t(extkeyin) << 16);
    case 0x04000180: {                                               // IPCSYNC: 상대 출력이 내 입력
        CpuIo& other = arm9 ? io7 : io9;
        return (io.ipcSync & 0x4F00) | ((other.ipcSync >> 8) & 0xF);
    }
    case 0x04000184: return fifoCntValue(arm9);
    case 0x04000208: return io.ime;
    case 0x04000210: return io.ie;
    case 0x04000214: return io.irqFlags;
    case 0x04000300: return 1;                                       // POSTFLG: 부팅 완료
    case 0x04100000: {                                               // IPC FIFO 받기: 상대 우편함에서 꺼냄
        CpuIo& other = arm9 ? io7 : io9;
        if (!(io.fifoCnt & 0x8000)) return other.sendFifo.empty() ? io.lastRecv : other.sendFifo.front();
        if (other.sendFifo.empty()) { io.fifoCnt |= 0x4000; return io.lastRecv; }  // 빈 FIFO 읽기 = 오류
        io.lastRecv = other.sendFifo.front();
        other.sendFifo.pop_front();
        if (other.sendFifo.empty() && (other.fifoCnt & 0x0004)) other.request(IrqIpcSendEmpty);
        return io.lastRecv;
    }
    }
    if (arm9) {
        switch (a) {
        case 0x04000280: return divCnt;
        case 0x04000290: return uint32_t(divNumer);
        case 0x04000294: return uint32_t(uint64_t(divNumer) >> 32);
        case 0x04000298: return uint32_t(divDenom);
        case 0x0400029C: return uint32_t(uint64_t(divDenom) >> 32);
        case 0x040002A0: return uint32_t(divResult);
        case 0x040002A4: return uint32_t(uint64_t(divResult) >> 32);
        case 0x040002A8: return uint32_t(divRemain);
        case 0x040002AC: return uint32_t(uint64_t(divRemain) >> 32);
        case 0x040002B0: return sqrtCnt;
        case 0x040002B4: return sqrtResult;
        case 0x040002B8: return uint32_t(sqrtParam);
        case 0x040002BC: return uint32_t(sqrtParam >> 32);
        case 0x04000304: return powcnt1;
        case 0x04001000: return dispcntB;
        }
    }
    auto it = otherIo.find(a | (arm9 ? 0 : 1u));
    return it == otherIo.end() ? 0 : it->second;
}

// ─────────────── I/O 쓰기 ───────────────
void Memory::ioWrite32(uint32_t a, uint32_t v, uint32_t mask, bool arm9) {
    CpuIo& io = arm9 ? io9 : io7;
    CpuIo& other = arm9 ? io7 : io9;
    switch (a) {
    case 0x04000000: if (arm9) dispcntA = merge(dispcntA, v, mask); return;
    case 0x04000004:                                                 // 하위 3비트는 읽기 전용 상태
        if (mask & 0xFFFF) io.dispstat = uint16_t((io.dispstat & 0x0007) | (merge(io.dispstat, v, mask) & 0xFFB8));
        return;
    case 0x04000100: case 0x04000104: case 0x04000108: case 0x0400010C:
        writeTimer(io, int((a >> 2) & 3), v, mask); return;
    case 0x04000130: case 0x04000134: return;                        // 버튼 상태는 읽기 전용
    case 0x04000180:
        if (mask & 0xFF00) {
            io.ipcSync = uint16_t(merge(io.ipcSync, v, mask & 0x4F00));
            if ((v & mask & 0x2000) && (other.ipcSync & 0x4000)) other.request(IrqIpcSync); // 상대 깨우기
        }
        return;
    case 0x04000184:
        if (mask & 0xFFFF) {
            if (v & mask & 0x0008) io.sendFifo.clear();                    // bit3: 보낸 함 비우기
            if (v & mask & 0x4000) io.fifoCnt &= ~0x4000;                  // 오류 표시 지우기
            uint16_t old = io.fifoCnt;
            io.fifoCnt = uint16_t(merge(io.fifoCnt, v, mask & 0x8404));
            if (!(old & 0x0004) && (io.fifoCnt & 0x0004) && io.sendFifo.empty()) io.request(IrqIpcSendEmpty);
            if (!(old & 0x0400) && (io.fifoCnt & 0x0400) && !other.sendFifo.empty()) io.request(IrqIpcRecvNotEmpty);
        }
        return;
    case 0x04000188:                                                 // IPC FIFO 보내기
        if (!(io.fifoCnt & 0x8000)) return;
        if (io.sendFifo.size() >= 16) { io.fifoCnt |= 0x4000; return; }   // 가득 참 = 오류
        io.sendFifo.push_back(v);
        if (io.sendFifo.size() == 1 && (other.fifoCnt & 0x0400)) other.request(IrqIpcRecvNotEmpty);
        return;
    case 0x04000208: io.ime = merge(io.ime, v, mask) & 1; return;
    case 0x04000210: io.ie = merge(io.ie, v, mask); return;
    case 0x04000214: io.irqFlags &= ~(v & mask); return;             // IF: 1을 쓰면 '처리 완료'로 지움
    case 0x04000300:
        if (!arm9 && (mask & 0xFF00) && ((v >> 8) & 0xC0) == 0x80) io.haltRequest = true; // ARM7 HALTCNT
        return;
    }
    if (arm9) {
        switch (a) {
        case 0x04000280: divCnt = uint16_t(merge(divCnt, v, mask & 3)); updateDivider(); return;
        case 0x04000290: divNumer = int64_t(merge(uint32_t(divNumer), v, mask) | (uint64_t(divNumer) & 0xFFFFFFFF00000000ull)); updateDivider(); return;
        case 0x04000294: divNumer = int64_t((uint64_t(merge(uint32_t(uint64_t(divNumer) >> 32), v, mask)) << 32) | uint32_t(divNumer)); updateDivider(); return;
        case 0x04000298: divDenom = int64_t(merge(uint32_t(divDenom), v, mask) | (uint64_t(divDenom) & 0xFFFFFFFF00000000ull)); updateDivider(); return;
        case 0x0400029C: divDenom = int64_t((uint64_t(merge(uint32_t(uint64_t(divDenom) >> 32), v, mask)) << 32) | uint32_t(divDenom)); updateDivider(); return;
        case 0x040002B0: sqrtCnt = uint16_t(merge(sqrtCnt, v, mask & 1)); updateSqrt(); return;
        case 0x040002B8: sqrtParam = merge(uint32_t(sqrtParam), v, mask) | (sqrtParam & 0xFFFFFFFF00000000ull); updateSqrt(); return;
        case 0x040002BC: sqrtParam = (uint64_t(merge(uint32_t(sqrtParam >> 32), v, mask)) << 32) | uint32_t(sqrtParam); updateSqrt(); return;
        case 0x04000304: powcnt1 = uint16_t(merge(powcnt1, v, mask)); return;
        case 0x04001000: dispcntB = merge(dispcntB, v, mask); return;
        }
    }
    uint32_t key = a | (arm9 ? 0 : 1u);                              // 주소 끝 비트로 CPU 구분
    otherIo[key] = merge(otherIo[key], v, mask);
    // TODO: DMA, SPI(터치/펌웨어), RTC, 사운드, 게임카드, VRAM 뱅크 설정(VRAMCNT)
}

} // namespace nds
