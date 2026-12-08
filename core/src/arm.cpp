// arm.cpp — ARM 명령어 해석기
// 원리: (1) PC 위치에서 32비트 명령을 읽고(fetch) → (2) 어떤 종류인지 비트를 보고 구분(decode)
//       → (3) 레지스터/메모리를 바꿈(execute). 이걸 1초에 수천만 번 반복합니다.
#include "arm.h"
#include <cstdio>

namespace nds {

static inline uint32_t ror32(uint32_t v, unsigned s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }

void Arm::reset(uint32_t entry) {
    for (auto& x : r) x = 0;
    r[15] = entry;
    cpsr = 0x1F;            // System 모드, ARM 상태, 인터럽트 허용
    halted = false;
    haltReason.clear();
}

void Arm::unimplemented(uint32_t ins, const char* what) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "%s 미구현: 명령 %08X @ %08X", what, ins, curPc);
    haltReason = buf;
    halted = true;          // 모르는 명령은 조용히 넘기지 않고 멈춰서 원인을 알려줌
}

void Arm::run(int n) { while (n-- > 0 && !halted) step(); }

bool Arm::condition(uint32_t c) const {
    switch (c) {
    case 0x0: return flag(Z);                         // EQ
    case 0x1: return !flag(Z);                        // NE
    case 0x2: return flag(C);                         // CS
    case 0x3: return !flag(C);                        // CC
    case 0x4: return flag(N);                         // MI
    case 0x5: return !flag(N);                        // PL
    case 0x6: return flag(V);                         // VS
    case 0x7: return !flag(V);                        // VC
    case 0x8: return flag(C) && !flag(Z);             // HI
    case 0x9: return !flag(C) || flag(Z);             // LS
    case 0xA: return flag(N) == flag(V);              // GE
    case 0xB: return flag(N) != flag(V);              // LT
    case 0xC: return !flag(Z) && flag(N) == flag(V);  // GT
    case 0xD: return flag(Z) || flag(N) != flag(V);   // LE
    case 0xE: return true;                            // AL
    default:  return false;                           // 0xF: ARMv5 특수 명령 (step에서 따로 처리)
    }
}

void Arm::step() {
    if (cpsr & T) { unimplemented(bus.read16(r[15]), "Thumb(16비트) 명령"); return; } // TODO: Thumb 해석기

    curPc = r[15];
    uint32_t ins = bus.read32(curPc);
    r[15] = curPc + 4;      // 기본: 다음 명령으로. 분기 명령이 덮어쓸 수 있음

    uint32_t cond = ins >> 28;
    if (cond == 0xF) { unimplemented(ins, "ARMv5 무조건 명령(BLX 등)"); return; }
    if (!condition(cond)) return;

    if ((ins & 0x0FFFFFF0) == 0x012FFF10) {                     // BX Rm: ARM↔Thumb 전환 분기
        uint32_t t = reg(ins & 15);
        setFlag(T, t & 1);
        r[15] = t & ~1u;
        return;
    }
    if ((ins & 0x0FC000F0) == 0x00000090) { multiply(ins); return; }
    if ((ins & 0x0E000090) == 0x00000090) { unimplemented(ins, "하프워드/부호 전송(LDRH 등)"); return; }
    if ((ins & 0x0FBF0FFF) == 0x010F0000) { r[(ins >> 12) & 15] = cpsr; return; }   // MRS
    if ((ins & 0x0DB0F000) == 0x0120F000) {                                        // MSR
        uint32_t v = (ins & (1u << 25)) ? ror32(ins & 0xFF, ((ins >> 8) & 15) * 2) : reg(ins & 15);
        uint32_t mask = 0;
        if (ins & (1u << 19)) mask |= 0xFF000000;   // 플래그
        if (ins & (1u << 16)) mask |= 0x000000FF;   // 제어(모드)
        if (!(ins & (1u << 22))) cpsr = (cpsr & ~mask) | (v & mask);
        return; // TODO: SPSR, 모드별 레지스터 뱅킹
    }

    switch ((ins >> 25) & 7) {
    case 0: case 1: dataProcessing(ins); return;
    case 2: case 3:
        if ((ins & (1u << 25)) && (ins & (1u << 4))) { unimplemented(ins, "정의되지 않은 명령"); return; }
        singleTransfer(ins); return;
    case 4: blockTransfer(ins); return;
    case 5: {                                                    // B / BL
        int32_t off = int32_t(ins << 8) >> 6;                    // 24비트 부호 확장 ×4
        if (ins & (1u << 24)) r[14] = curPc + 4;                 // BL: 돌아올 주소 저장
        r[15] = curPc + 8 + off;
        return;
    }
    case 7: if ((ins & 0x0F000000) == 0x0F000000) { unimplemented(ins, "SWI(BIOS 호출)"); return; } [[fallthrough]];
    default: unimplemented(ins, "코프로세서 명령");                // TODO: ARM9 CP15(캐시/TCM 설정)
    }
}

// 두 번째 피연산자 계산 (즉치값 회전 또는 레지스터 시프트). carry는 시프터가 밀어낸 비트
uint32_t Arm::shifterOperand(uint32_t ins, bool& carry) {
    carry = flag(C);
    if (ins & (1u << 25)) {
        unsigned rot = ((ins >> 8) & 15) * 2;
        uint32_t v = ror32(ins & 0xFF, rot);
        if (rot) carry = v >> 31;
        return v;
    }
    uint32_t rm = reg(ins & 15);
    unsigned type = (ins >> 5) & 3;
    unsigned amt;
    bool byReg = ins & (1u << 4);
    if (byReg) {
        if ((ins & 15) == 15) rm += 4;                        // 레지스터 시프트일 때 PC는 +12
        amt = reg((ins >> 8) & 15) & 0xFF;
        if (amt == 0) return rm;
    } else {
        amt = (ins >> 7) & 31;
        if (amt == 0) {
            switch (type) {
            case 0: return rm;                                  // LSL #0 = 그대로
            case 1: amt = 32; break;                            // LSR #0 = LSR #32
            case 2: amt = 32; break;                            // ASR #0 = ASR #32
            case 3: { bool c = rm & 1; uint32_t v = (rm >> 1) | (uint32_t(flag(C)) << 31); carry = c; return v; } // RRX
            }
        }
    }
    switch (type) {
    case 0: // LSL
        if (amt < 32) { carry = (rm >> (32 - amt)) & 1; return rm << amt; }
        carry = (amt == 32) ? (rm & 1) : 0; return 0;
    case 1: // LSR
        if (amt < 32) { carry = (rm >> (amt - 1)) & 1; return rm >> amt; }
        carry = (amt == 32) ? (rm >> 31) : 0; return 0;
    case 2: // ASR
        if (amt < 32) { carry = (rm >> (amt - 1)) & 1; return uint32_t(int32_t(rm) >> amt); }
        carry = rm >> 31; return carry ? 0xFFFFFFFF : 0;
    default: { // ROR
        unsigned s = amt & 31;
        uint32_t v = ror32(rm, s);
        carry = v >> 31;
        return v;
    }
    }
}

void Arm::dataProcessing(uint32_t ins) {
    bool carry;
    uint32_t op2 = shifterOperand(ins, carry);
    unsigned opcode = (ins >> 21) & 15;
    bool s = ins & (1u << 20);
    int rd = (ins >> 12) & 15;
    uint32_t rn = reg((ins >> 16) & 15);
    if (!(ins & (1u << 25)) && (ins & (1u << 4)) && ((ins >> 16) & 15) == 15) rn += 4;

    uint64_t wide = 0;
    uint32_t res = 0;
    bool logical = false, write = true;
    auto add = [&](uint32_t a, uint32_t b, uint32_t cin) {
        wide = uint64_t(a) + b + cin; res = uint32_t(wide);
        if (s) { setFlag(C, wide >> 32); setFlag(V, (~(a ^ b) & (a ^ res)) >> 31); }
    };
    auto sub = [&](uint32_t a, uint32_t b, uint32_t cin) { // a - b - !cin
        wide = uint64_t(a) + uint32_t(~b) + cin; res = uint32_t(wide);
        if (s) { setFlag(C, wide >> 32); setFlag(V, ((a ^ b) & (a ^ res)) >> 31); }
    };
    switch (opcode) {
    case 0x0: res = rn & op2; logical = true; break;            // AND
    case 0x1: res = rn ^ op2; logical = true; break;            // EOR
    case 0x2: sub(rn, op2, 1); break;                           // SUB
    case 0x3: sub(op2, rn, 1); break;                           // RSB
    case 0x4: add(rn, op2, 0); break;                           // ADD
    case 0x5: add(rn, op2, flag(C)); break;                     // ADC
    case 0x6: sub(rn, op2, flag(C)); break;                     // SBC
    case 0x7: sub(op2, rn, flag(C)); break;                     // RSC
    case 0x8: res = rn & op2; logical = true; write = false; break; // TST
    case 0x9: res = rn ^ op2; logical = true; write = false; break; // TEQ
    case 0xA: sub(rn, op2, 1); write = false; break;            // CMP
    case 0xB: add(rn, op2, 0); write = false; break;            // CMN
    case 0xC: res = rn | op2; logical = true; break;            // ORR
    case 0xD: res = op2; logical = true; break;                 // MOV
    case 0xE: res = rn & ~op2; logical = true; break;           // BIC
    case 0xF: res = ~op2; logical = true; break;                // MVN
    }
    if (s) { setNZ(res); if (logical) setFlag(C, carry); }
    if (write) setReg(rd, res);
    // TODO: S비트 + Rd=PC 이면 SPSR→CPSR 복원 (예외 복귀)
}

void Arm::singleTransfer(uint32_t ins) {   // LDR / STR / LDRB / STRB
    bool regOff = ins & (1u << 25), pre = ins & (1u << 24), up = ins & (1u << 23);
    bool byte = ins & (1u << 22), wb = ins & (1u << 21), load = ins & (1u << 20);
    int rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
    uint32_t off;
    if (regOff) { bool c; off = shifterOperand(ins & ~(1u << 25) & ~(1u << 4), c); }
    else off = ins & 0xFFF;
    uint32_t base = reg(rn);
    uint32_t addr = pre ? (up ? base + off : base - off) : base;
    uint32_t newBase = up ? base + off : base - off;

    if (load) {
        uint32_t v = byte ? bus.read8(addr) : ror32(bus.read32(addr), (addr & 3) * 8); // 비정렬 읽기는 회전
        if (!pre || wb) setReg(rn, newBase);
        if (rd == 15 && isArm9) { setFlag(T, v & 1); v &= ~1u; }   // ARMv5: LDR PC로 Thumb 전환 가능
        setReg(rd, v);
    } else {
        uint32_t v = (rd == 15) ? curPc + 12 : r[rd];
        if (byte) bus.write8(addr, uint8_t(v)); else bus.write32(addr, v);
        if (!pre || wb) setReg(rn, newBase);
    }
}

void Arm::blockTransfer(uint32_t ins) {    // LDM / STM (PUSH/POP)
    if (ins & (1u << 22)) { unimplemented(ins, "LDM/STM ^(사용자 뱅크)"); return; }
    bool pre = ins & (1u << 24), up = ins & (1u << 23), wb = ins & (1u << 21), load = ins & (1u << 20);
    int rn = (ins >> 16) & 15;
    uint32_t list = ins & 0xFFFF;
    int count = __builtin_popcount(list);
    uint32_t base = r[rn];
    uint32_t start = up ? base : base - 4 * count;   // 가장 낮은 주소부터 순서대로 처리
    if (pre == up) start += 4;                        // IB 또는 DB
    uint32_t endBase = up ? base + 4 * count : base - 4 * count;
    uint32_t a = start;
    for (int i = 0; i < 16; ++i) {
        if (!(list & (1u << i))) continue;
        if (load) {
            uint32_t v = bus.read32(a);
            if (i == 15 && isArm9) { setFlag(T, v & 1); v &= ~1u; }
            setReg(i, v);
        } else bus.write32(a, i == 15 ? curPc + 12 : r[i]);
        a += 4;
    }
    if (wb && !(load && (list & (1u << rn)))) r[rn] = endBase;
}

void Arm::multiply(uint32_t ins) {         // MUL / MLA
    int rd = (ins >> 16) & 15, rn = (ins >> 12) & 15, rs = (ins >> 8) & 15, rm = ins & 15;
    uint32_t res = r[rm] * r[rs];
    if (ins & (1u << 21)) res += r[rn];
    r[rd] = res;
    if (ins & (1u << 20)) setNZ(res);
    // TODO: UMULL/SMULL(64비트 곱셈), ARM9 전용 SMLAxy, CLZ, QADD
}

} // namespace nds
