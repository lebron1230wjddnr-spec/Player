#include "memory.h"
#include <cmath>

namespace nds {

uint8_t* CpuBus::ptr(uint32_t a) {
    if (isArm9) {   // ARM9 내부 고속 메모리가 다른 영역보다 우선
        if (mem.itcmOn && a < mem.itcmSize) return &mem.itcm[a & 0x7FFF];
        if (mem.dtcmOn && a >= mem.dtcmBase && a - mem.dtcmBase < mem.dtcmSize) return &mem.dtcm[(a - mem.dtcmBase) & 0x3FFF];
    }
    switch (a >> 24) {
    case 0x02: return &mem.mainRam[a & 0x3FFFFF];                     // 4MB, 미러링
    case 0x03: {
        if (!isArm9 && a >= 0x03800000) return &mem.arm7Wram[a & 0xFFFF];
        // 공유 WRAM: WRAMCNT 설정에 따라 ARM9/ARM7이 나눠 가짐
        uint32_t off = a & 0x7FFF;
        switch (mem.wramCnt & 3) {
        case 0: if (isArm9) return &mem.sharedWram[off]; break;
        case 1: return &mem.sharedWram[(isArm9 ? 0x4000 : 0) + (off & 0x3FFF)];
        case 2: return &mem.sharedWram[(isArm9 ? 0 : 0x4000) + (off & 0x3FFF)];
        case 3: if (!isArm9) return &mem.sharedWram[off]; break;
        }
        return isArm9 ? nullptr : &mem.arm7Wram[a & 0xFFFF];            // ARM7은 빈 자리에 자기 WRAM이 보임
    }
    case 0x05: if (isArm9) return &mem.palette[a & 0x7FF]; break;
    case 0x06: return isArm9 ? mem.vram.cpuPtr9(a) : mem.vram.cpuPtr7(a);
    case 0x07: if (isArm9) return &mem.oam[a & 0x7FF]; break;
    }
    return nullptr; // TODO: BIOS, 게임카드 버스(GBA 슬롯)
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

// ─────────────── 게임카드 ───────────────
void Memory::finishCardIfDone() {
    if (!card.takeTransferDone()) return;
    if (card.spiCnt & 0x4000) { io9.request(IrqCardDone); io7.request(IrqCardDone); } // [단순화] 두 CPU 모두에 알림
}

// ─────────────── DMA 설정 쓰기 ───────────────
void Memory::writeDmaCnt(bool arm9, int ch, uint32_t v, uint32_t mask) {
    Dma& d = (arm9 ? io9 : io7).dma[ch];
    bool wasOn = d.cnt & 0x80000000u;
    d.cnt = merge(d.cnt, v, mask);
    if (!wasOn && (d.cnt & 0x80000000u)) {                   // 켜지는 순간 시작 위치를 기억
        d.curSrc = d.src;
        d.curDst = d.dst;
        unsigned mode = arm9 ? (d.cnt >> 27) & 7 : (d.cnt >> 28) & 3;
        // '즉시' 모드, 또는 3D 명령 FIFO 모드(ARM9 7: 우리 FIFO는 늘 비어 있어 바로 받을 수 있음) → 바로 복사
        if ((mode == 0 || (arm9 && mode == 7)) && startDma) startDma(arm9, ch);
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
    if (!arm9 && a >= 0x04000400 && a < 0x04000500) return sound.readReg(a);   // 사운드 채널
    if (arm9 && gpu3d.owns(a)) return gpu3d.read(a);                            // 3D 엔진
    switch (a) {
    case 0x04000000: return arm9 ? dispcntA : 0;
    case 0x04000004: return io.dispstat | (uint32_t(vcount) << 16);
    case 0x04000100: case 0x04000104: case 0x04000108: case 0x0400010C: {
        const Timer& t = io.timers[(a >> 2) & 3];
        return uint16_t(t.counter) | (uint32_t(t.control) << 16);
    }
    case 0x040000B0: case 0x040000BC: case 0x040000C8: case 0x040000D4: return io.dma[(a - 0x040000B0) / 12].src;
    case 0x040000B4: case 0x040000C0: case 0x040000CC: case 0x040000D8: return io.dma[(a - 0x040000B4) / 12].dst;
    case 0x040000B8: case 0x040000C4: case 0x040000D0: case 0x040000DC: return io.dma[(a - 0x040000B8) / 12].cnt;
    case 0x04000130: return keyinput;
    case 0x04000134: return arm9 ? 0 : (uint32_t(extkeyin) << 16);
    case 0x04000138: return arm9 ? 0 : rtc.reg;
    case 0x04000500: case 0x04000504: return arm9 ? 0 : sound.readReg(a);
    case 0x040001C0: return arm9 ? 0 : (spi.cnt & ~0x80u) | (uint32_t(spi.data) << 16);   // bit7 '바쁨'은 항상 0
    case 0x04000180: {                                               // IPCSYNC: 상대 출력이 내 입력
        CpuIo& other = arm9 ? io7 : io9;
        return (io.ipcSync & 0x4F00) | ((other.ipcSync >> 8) & 0xF);
    }
    case 0x04000184: return fifoCntValue(arm9);
    case 0x04000208: return io.ime;
    case 0x04000210: return io.ie;
    case 0x04000214: return io.irqFlags;
    case 0x04000240:                                                 // VRAMCNT A~D / ARM7: VRAMSTAT, WRAMSTAT
        if (arm9) return vram.cnt[0] | (vram.cnt[1] << 8) | (vram.cnt[2] << 16) | (uint32_t(vram.cnt[3]) << 24);
        return vram.vramStat() | (uint32_t(wramCnt) << 8);
    case 0x04000244:
        return arm9 ? (vram.cnt[4] | (vram.cnt[5] << 8) | (vram.cnt[6] << 16) | (uint32_t(wramCnt) << 24)) : 0;
    case 0x04000248: return arm9 ? (vram.cnt[7] | (vram.cnt[8] << 8)) : 0;
    case 0x040001A0: return card.spiCnt | (uint32_t(card.spiData) << 16);
    case 0x040001A4: return card.romCtrl;
    case 0x040001A8: return 0;                                       // 명령 레지스터는 쓰기 전용
    case 0x040001AC: return 0;
    case 0x04100010: { uint32_t d = card.readData(); finishCardIfDone(); return d; }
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
    if (arm9 && (a & 0xFFFFEFFF) >= 0x04000008 && (a & 0xFFFFEFFF) < 0x04000070) {   // 2D 엔진 레지스터
        int e = (a >> 12) & 1; uint32_t off = a & 0x7F;
        return gpuRegs[e][off] | (gpuRegs[e][off + 1] << 8) | (gpuRegs[e][off + 2] << 16) | (uint32_t(gpuRegs[e][off + 3]) << 24);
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
    if (!arm9 && a >= 0x04000400 && a < 0x04000500) { sound.writeReg(a, v, mask); return; }
    if (arm9 && gpu3d.owns(a)) { gpu3d.write(a, v, mask); return; }
    CpuIo& other = arm9 ? io7 : io9;
    switch (a) {
    case 0x04000000: if (arm9) dispcntA = merge(dispcntA, v, mask); return;
    case 0x04000004:                                                 // 하위 3비트는 읽기 전용 상태
        if (mask & 0xFFFF) io.dispstat = uint16_t((io.dispstat & 0x0007) | (merge(io.dispstat, v, mask) & 0xFFB8));
        return;
    case 0x04000100: case 0x04000104: case 0x04000108: case 0x0400010C:
        writeTimer(io, int((a >> 2) & 3), v, mask); return;
    case 0x040000B0: case 0x040000BC: case 0x040000C8: case 0x040000D4: {
        Dma& d = io.dma[(a - 0x040000B0) / 12]; d.src = merge(d.src, v, mask); return;
    }
    case 0x040000B4: case 0x040000C0: case 0x040000CC: case 0x040000D8: {
        Dma& d = io.dma[(a - 0x040000B4) / 12]; d.dst = merge(d.dst, v, mask); return;
    }
    case 0x040000B8: case 0x040000C4: case 0x040000D0: case 0x040000DC:
        writeDmaCnt(arm9, int((a - 0x040000B8) / 12), v, mask); return;
    case 0x04000130: case 0x04000134: return;                        // 버튼 상태는 읽기 전용
    case 0x04000138: if (!arm9 && (mask & 0xFFFF)) rtc.write(uint16_t(merge(rtc.reg, v, mask))); return;
    case 0x04000500: case 0x04000504: if (!arm9) sound.writeReg(a, v, mask); return;
    case 0x040001C0:
        if (arm9) break;
        if (mask & 0xFFFF) spi.writeCnt(uint16_t(v), uint16_t(mask));
        if (mask & 0x00FF0000) spi.writeData(uint8_t(v >> 16));
        return;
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
    case 0x040001A0:
        if (mask & 0xFFFF) card.writeSpiCnt(uint16_t(v), uint16_t(mask));
        if (mask & 0x00FF0000) card.writeSpiData(uint8_t(v >> 16));
        return;
    case 0x040001A4:
        card.writeRomCtrl(v, mask);
        finishCardIfDone();
        if (card.transferActive() && cardStarted) cardStarted();
        return;
    case 0x040001A8: case 0x040001AC:                                // 카드 명령 8바이트
        for (int i = 0; i < 4; ++i)
            if (mask & (0xFFu << (8 * i))) card.command[(a - 0x040001A8) + i] = uint8_t(v >> (8 * i));
        return;
    case 0x04000208: io.ime = merge(io.ime, v, mask) & 1; return;
    case 0x04000210: io.ie = merge(io.ie, v, mask); return;
    case 0x04000214: io.irqFlags &= ~(v & mask); return;             // IF: 1을 쓰면 '처리 완료'로 지움
    case 0x04000300:
        if (!arm9 && (mask & 0xFF00) && ((v >> 8) & 0xC0) == 0x80) io.haltRequest = true; // ARM7 HALTCNT
        return;
    }
    if (arm9 && (a & 0xFFFFEFFF) >= 0x04000008 && (a & 0xFFFFEFFF) < 0x04000070) {   // 2D 엔진 레지스터
        int e = (a >> 12) & 1; uint32_t off = a & 0x7F;
        for (int i = 0; i < 4; ++i)
            if (mask & (0xFFu << (8 * i))) gpuRegs[e][off + i] = uint8_t(v >> (8 * i));
        if (off >= 0x28 && off < 0x30) affineDirty[e][0] = true;      // BG2X/BG2Y
        if (off >= 0x38 && off < 0x40) affineDirty[e][1] = true;      // BG3X/BG3Y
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
        case 0x04000240: case 0x04000244: case 0x04000248:            // VRAM 뱅크 연결 설정 (바이트마다 뱅크 1개)
            for (int i = 0; i < 4; ++i) {
                if (!(mask & (0xFFu << (8 * i)))) continue;
                uint8_t b = uint8_t(v >> (8 * i));
                int idx = int((a - 0x04000240) + i);              // 0~3: A~D, 4~6: E~G, 7: WRAMCNT, 8~9: H~I
                if (idx == 7) wramCnt = b & 3;
                else if (idx < 7) vram.setCnt(idx, b);
                else if (idx < 10) vram.setCnt(idx - 1, b);
            }
            return;
        case 0x04000304: powcnt1 = uint16_t(merge(powcnt1, v, mask)); return;
        case 0x04001000: dispcntB = merge(dispcntB, v, mask); return;
        }
    }
    uint32_t key = a | (arm9 ? 0 : 1u);                              // 주소 끝 비트로 CPU 구분
    otherIo[key] = merge(otherIo[key], v, mask);
    // TODO: SPI(터치/펌웨어), RTC, 사운드, 게임카드
}

} // namespace nds
