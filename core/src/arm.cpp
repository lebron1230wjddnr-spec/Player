// arm.cpp — ARM 명령어 해석기
// 원리: (1) PC 위치에서 명령을 읽고(fetch) → (2) 어떤 종류인지 비트를 보고 구분(decode)
//       → (3) 레지스터/메모리를 바꿈(execute). 이걸 1초에 수천만 번 반복합니다.
// CPU에는 두 가지 '말투'가 있습니다.
//   ARM 상태  : 명령 1개 = 32비트. 기능이 많음
//   Thumb 상태: 명령 1개 = 16비트. 코드가 작아서 DS 게임 대부분이 주로 사용
#include "arm.h"
#include <cstdio>

namespace nds {

static inline uint32_t ror32(uint32_t v, unsigned s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }

void Arm::reset(uint32_t entry) {
    for (auto& x : r) x = 0;
    for (int i = 0; i < 6; ++i) bankSp[i] = bankLr[i] = spsr[i] = 0;
    cpsr = ModeSys;         // System 모드, ARM 상태, 인터럽트 허용
    branchExchange(entry);  // 시작 주소 bit0=1이면 Thumb으로 시작
    halted = sleeping = intrWaitActive = false;
    haltReason.clear();
}

// ───────────────────────── CPU 모드와 레지스터 보관함 ─────────────────────────

int Arm::bankIndex(uint32_t mode) {
    switch (mode) {
    case ModeFiq: return 1;
    case ModeIrq: return 2;
    case ModeSvc: return 3;
    case ModeAbt: return 4;
    case ModeUnd: return 5;
    default: return 0;      // USR, SYS (그리고 잘못된 모드 값)
    }
}

// 모드 전환: 지금 모드의 r13/r14를 보관함에 넣고, 새 모드의 것을 꺼냄
void Arm::setMode(uint32_t mode) {
    int oldIdx = bankIndex(cpsr & 0x1F), newIdx = bankIndex(mode);
    if (oldIdx != newIdx) {
        bankSp[oldIdx] = r[13]; bankLr[oldIdx] = r[14];
        r[13] = bankSp[newIdx]; r[14] = bankLr[newIdx];
        if (oldIdx == 1 || newIdx == 1) {
            uint32_t* save = (oldIdx == 1) ? fiqHi : usrHi;
            uint32_t* load = (newIdx == 1) ? fiqHi : usrHi;
            for (int i = 0; i < 5; ++i) { save[i] = r[8 + i]; r[8 + i] = load[i]; }
        }
    }
    cpsr = (cpsr & ~0x1Fu) | mode;
}

void Arm::setModeSp(uint32_t mode, uint32_t sp) {
    if (bankIndex(mode) == bankIndex(cpsr & 0x1F)) r[13] = sp;
    else bankSp[bankIndex(mode)] = sp;
}

// 인터럽트 진입. 원래는 BIOS의 처리 코드가 하는 일을 그대로 흉내:
//   레지스터 저장(r0-r3, r12, lr) → 게임이 등록한 처리 함수 호출 → 돌아오면 복원
void Arm::enterIrq() {
    uint32_t returnTo = r[15];                 // 다음에 실행할 명령
    uint32_t oldCpsr = cpsr;
    setMode(ModeIrq);
    spsr[2] = oldCpsr;
    r[14] = returnTo + 4;                      // 실제 CPU 규칙: LR_irq = 다음 명령 + 4
    cpsr = (cpsr | I) & ~T;                    // 인터럽트 중 또 인터럽트 금지, ARM 상태
    sleeping = false;

    uint32_t sp = r[13] - 24;                  // STMFD sp!, {r0-r3, r12, lr}
    const int regs[6] = {0, 1, 2, 3, 12, 14};
    for (int i = 0; i < 6; ++i) bus.write32(sp + 4 * i, r[regs[i]]);
    r[13] = sp;
    r[14] = kIrqReturnMagic;                   // 처리 함수가 BX LR 하면 여기로 → leaveIrq
    uint32_t handler = bus.read32(irqHandlerAddress());
    if (isArm9) branchExchange(handler); else r[15] = handler & ~3u;
}

void Arm::leaveIrq() {                         // LDMFD sp!, {r0-r3, r12, lr} ; SUBS pc, lr, #4
    uint32_t sp = r[13];
    const int regs[6] = {0, 1, 2, 3, 12, 14};
    for (int i = 0; i < 6; ++i) r[regs[i]] = bus.read32(sp + 4 * i);
    r[13] = sp + 24;
    uint32_t target = r[14] - 4;
    setCpsr(curSpsr());
    r[15] = target & (thumb() ? ~1u : ~3u);
}

void Arm::unimplemented(uint32_t ins, const char* what) {
    char buf[112];
    std::snprintf(buf, sizeof buf, thumb() ? "%s 미구현: Thumb 명령 %04X @ %08X" : "%s 미구현: 명령 %08X @ %08X",
                  what, ins, curPc);
    haltReason = buf;
    halted = true;          // 모르는 명령은 조용히 넘기지 않고 멈춰서 원인을 알려줌
}

void Arm::run(int n) {
    while (n-- > 0 && !halted) {
        if (sleeping && !io.pending()) return;   // 잠자는 중: 할 일 없음 → 바로 반환 (배터리 절약)
        step();
        // 제자리 반복(B .)은 인터럽트 말고는 빠져나올 방법이 없음 → 이번 묶음의 남은 시간은 건너뜀
        if (r[15] == curPc && !io.pending()) return;
    }
}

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
    default:  return false;                           // 0xF: ARMv5 특수 명령 (armStep에서 따로 처리)
    }
}

void Arm::step() {
    if (sleeping) {
        if (!io.pending()) return;
        sleeping = false;                        // 인터럽트 신호가 오면 깨어남 (IME와 무관)
    }
    if ((io.ime & 1) && io.pending() && !(cpsr & I)) enterIrq();
    if (r[15] == kIrqReturnMagic) { leaveIrq(); return; }

    curPc = r[15];
    if (thumb()) {
        uint16_t ins = bus.read16(curPc);
        r[15] = curPc + 2;
        thumbStep(ins);
    } else {
        uint32_t ins = bus.read32(curPc);
        r[15] = curPc + 4;  // 기본: 다음 명령으로. 분기 명령이 덮어쓸 수 있음
        armStep(ins);
    }
}

// ───────────────────────── 공통 계산 도우미 ─────────────────────────

uint32_t Arm::addFlags(uint32_t a, uint32_t b, uint32_t cin, bool s) {
    uint64_t wide = uint64_t(a) + b + cin;
    uint32_t res = uint32_t(wide);
    if (s) { setNZ(res); setFlag(C, wide >> 32); setFlag(V, (~(a ^ b) & (a ^ res)) >> 31); }
    return res;
}

uint32_t Arm::subFlags(uint32_t a, uint32_t b, uint32_t cin, bool s) {
    uint64_t wide = uint64_t(a) + uint32_t(~b) + cin;   // 뺄셈 = 보수 더하기. C=1 이면 '빌림 없음'
    uint32_t res = uint32_t(wide);
    if (s) { setNZ(res); setFlag(C, wide >> 32); setFlag(V, ((a ^ b) & (a ^ res)) >> 31); }
    return res;
}

// 시프트 (amt >= 1). carry 에는 마지막으로 밀려난 비트
uint32_t Arm::shift(unsigned type, uint32_t v, unsigned amt, bool& carry) {
    switch (type) {
    case 0: // LSL
        if (amt < 32) { carry = (v >> (32 - amt)) & 1; return v << amt; }
        carry = (amt == 32) ? (v & 1) : 0; return 0;
    case 1: // LSR
        if (amt < 32) { carry = (v >> (amt - 1)) & 1; return v >> amt; }
        carry = (amt == 32) ? (v >> 31) : 0; return 0;
    case 2: // ASR
        if (amt < 32) { carry = (v >> (amt - 1)) & 1; return uint32_t(int32_t(v) >> amt); }
        carry = v >> 31; return carry ? 0xFFFFFFFF : 0;
    default: { // ROR
        uint32_t res = ror32(v, amt & 31);
        carry = res >> 31;
        return res;
    }
    }
}

// ───────────────────────── ARM (32비트) ─────────────────────────

void Arm::armStep(uint32_t ins) {
    uint32_t cond = ins >> 28;
    if (cond == 0xF) {                                          // ARMv5 무조건 명령 (ARM9 전용)
        if (isArm9 && ((ins >> 25) & 7) == 5) {                 // BLX 즉치값: ARM → Thumb 함수 호출
            int32_t off = int32_t(ins << 8) >> 6;
            r[14] = curPc + 4;
            setFlag(T, true);
            r[15] = curPc + 8 + off + ((ins >> 23) & 2);
            return;
        }
        if (isArm9 && (ins & 0x0D70F000) == 0x0550F000) return; // PLD(미리 읽기 힌트) → 아무것도 안 함
        unimplemented(ins, "ARMv5 무조건 명령");
        return;
    }
    if (!condition(cond)) return;

    if ((ins & 0x0FFFFFF0) == 0x012FFF10) { branchExchange(reg(ins & 15)); return; }     // BX
    if (isArm9 && (ins & 0x0FFFFFF0) == 0x012FFF30) {                                   // BLX Rm
        uint32_t t = reg(ins & 15);
        r[14] = curPc + 4;
        branchExchange(t);
        return;
    }
    if (isArm9 && (ins & 0x0FFF0FF0) == 0x016F0F10) {                                   // CLZ: 앞쪽 0 개수
        uint32_t v = reg(ins & 15);
        r[(ins >> 12) & 15] = v ? uint32_t(__builtin_clz(v)) : 32;
        return;
    }
    if ((ins & 0x0FC000F0) == 0x00000090) { multiply(ins); return; }
    if ((ins & 0x0F8000F0) == 0x00800090) { longMultiply(ins); return; }
    if ((ins & 0x0FB00FF0) == 0x01000090) {                                             // SWP / SWPB
        uint32_t addr = reg((ins >> 16) & 15), src = reg(ins & 15), old;
        if (ins & (1u << 22)) { old = bus.read8(addr); bus.write8(addr, uint8_t(src)); }
        else { old = ror32(bus.read32(addr), (addr & 3) * 8); bus.write32(addr, src); }
        setReg((ins >> 12) & 15, old);
        return;
    }
    if ((ins & 0x0E000090) == 0x00000090) { halfwordTransfer(ins); return; }
    if ((ins & 0x0F900090) == 0x01000080 || (ins & 0x0F9000F0) == 0x01000050) {
        unimplemented(ins, "ARMv5E DSP 명령(SMLAxy/QADD)"); return;                    // TODO
    }
    if ((ins & 0x0FBF0FFF) == 0x010F0000) {                                             // MRS
        r[(ins >> 12) & 15] = (ins & (1u << 22)) ? curSpsr() : cpsr;
        return;
    }
    if ((ins & 0x0DB0F000) == 0x0120F000) {                                             // MSR
        uint32_t v = (ins & (1u << 25)) ? ror32(ins & 0xFF, ((ins >> 8) & 15) * 2) : reg(ins & 15);
        uint32_t mask = 0;
        if (ins & (1u << 19)) mask |= 0xFF000000;   // 플래그
        if (ins & (1u << 16)) mask |= 0x000000FF;   // 제어(모드, I, T)
        if (ins & (1u << 22)) { uint32_t& sp = curSpsr(); sp = (sp & ~mask) | (v & mask); return; }
        if (!privileged()) mask &= 0xFF000000;      // 사용자 모드는 플래그만 바꿀 수 있음
        setCpsr((cpsr & ~mask) | (v & mask));
        return;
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
    case 7:
        if ((ins & 0x0F000000) == 0x0F000000) { hleSwi((ins >> 16) & 0xFF); return; }   // SWI: BIOS 함수
        coprocessor(ins); return;
    default: unimplemented(ins, "코프로세서 메모리 전송"); return;
    }
}

// MCR/MRC: ARM9의 CP15(시스템 제어 장치) 읽기/쓰기
void Arm::coprocessor(uint32_t ins) {
    if (!(ins & (1u << 4)) || ((ins >> 8) & 15) != 15 || !isArm9) { unimplemented(ins, "코프로세서 명령"); return; }
    bool read = ins & (1u << 20);
    unsigned cn = (ins >> 16) & 15, cm = ins & 15, op2 = (ins >> 5) & 7;
    int rd = (ins >> 12) & 15;
    unsigned id = (cn << 8) | (cm << 4) | op2;
    if (read) {
        uint32_t v = 0;
        switch (id) {
        case 0x000: v = 0x41059461; break;     // CPU 식별값 (ARM946E-S)
        case 0x001: v = 0x0F0D2112; break;     // 캐시 종류
        case 0x100: v = cp15Control; break;
        case 0x910: v = cp15Dtcm; break;
        case 0x911: v = cp15Itcm; break;
        default: v = 0; break;                  // TODO: 메모리 보호 영역(c6) 등은 값만 0
        }
        if (rd == 15) cpsr = (cpsr & 0x0FFFFFFF) | (v & 0xF0000000); else r[rd] = v;
        return;
    }
    uint32_t v = reg(rd);
    switch (id) {
    case 0x100: cp15WriteControl(v); break;
    case 0x910: cp15WriteDtcm(v); break;
    case 0x911: cp15WriteItcm(v); break;
    case 0x704: case 0x782: sleeping = true; break;   // '인터럽트 올 때까지 대기' (전력 절약)
    default: break;                                   // 캐시 비우기 등 → 에뮬에선 할 일 없음
    }
}

void Arm::cp15WriteControl(uint32_t v) {
    cp15Control = (cp15Control & ~0x000FF085u) | (v & 0x000FF085u);
    mem.dtcmOn = cp15Control & (1u << 16);
    mem.itcmOn = cp15Control & (1u << 18);
}

void Arm::cp15WriteDtcm(uint32_t v) {           // bit1-5: 크기(512 << n), bit12-31: 시작 주소
    cp15Dtcm = v;
    mem.dtcmBase = v & 0xFFFFF000;
    mem.dtcmSize = 512u << ((v >> 1) & 0x1F);
}

void Arm::cp15WriteItcm(uint32_t v) {           // ITCM은 항상 주소 0에서 시작
    cp15Itcm = v;
    mem.itcmSize = 512u << ((v >> 1) & 0x1F);
}

// 두 번째 피연산자 계산 (즉치값 회전 또는 레지스터 시프트)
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
    if (ins & (1u << 4)) {                                    // 레지스터만큼 시프트
        if ((ins & 15) == 15) rm += 4;                        // 이때 PC는 +12로 보임
        amt = reg((ins >> 8) & 15) & 0xFF;
        if (amt == 0) return rm;
    } else {                                                  // 즉치값만큼 시프트
        amt = (ins >> 7) & 31;
        if (amt == 0) {
            switch (type) {
            case 0: return rm;                                  // LSL #0 = 그대로
            case 1: case 2: amt = 32; break;                    // LSR/ASR #0 = #32
            case 3: { bool c = rm & 1; uint32_t v = (rm >> 1) | (uint32_t(flag(C)) << 31); carry = c; return v; } // RRX
            }
        }
    }
    return shift(type, rm, amt, carry);
}

void Arm::dataProcessing(uint32_t ins) {
    bool carry;
    uint32_t op2 = shifterOperand(ins, carry);
    unsigned opcode = (ins >> 21) & 15;
    bool s = ins & (1u << 20);
    int rd = (ins >> 12) & 15;
    uint32_t rn = reg((ins >> 16) & 15);
    if (!(ins & (1u << 25)) && (ins & (1u << 4)) && ((ins >> 16) & 15) == 15) rn += 4;

    uint32_t res = 0;
    bool logical = false, write = true;
    switch (opcode) {
    case 0x0: res = rn & op2; logical = true; break;               // AND
    case 0x1: res = rn ^ op2; logical = true; break;               // EOR
    case 0x2: res = subFlags(rn, op2, 1, s); break;                // SUB
    case 0x3: res = subFlags(op2, rn, 1, s); break;                // RSB
    case 0x4: res = addFlags(rn, op2, 0, s); break;                // ADD
    case 0x5: res = addFlags(rn, op2, flag(C), s); break;          // ADC
    case 0x6: res = subFlags(rn, op2, flag(C), s); break;          // SBC
    case 0x7: res = subFlags(op2, rn, flag(C), s); break;          // RSC
    case 0x8: res = rn & op2; logical = true; write = false; break; // TST
    case 0x9: res = rn ^ op2; logical = true; write = false; break; // TEQ
    case 0xA: subFlags(rn, op2, 1, s); write = false; break;       // CMP
    case 0xB: addFlags(rn, op2, 0, s); write = false; break;       // CMN
    case 0xC: res = rn | op2; logical = true; break;               // ORR
    case 0xD: res = op2; logical = true; break;                    // MOV
    case 0xE: res = rn & ~op2; logical = true; break;              // BIC
    case 0xF: res = ~op2; logical = true; break;                   // MVN
    }
    if (s && rd == 15) {                            // 예외에서 복귀: SUBS pc, lr, #4 등
        if (write) r[15] = res;
        setCpsr(curSpsr());
        r[15] &= thumb() ? ~1u : ~3u;
        return;
    }
    if (s && logical) { setNZ(res); setFlag(C, carry); }
    if (write) setReg(rd, res);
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
        if (rd == 15 && isArm9) branchExchange(v);          // ARMv5: LDR PC로 Thumb 전환 가능
        else setReg(rd, v);
    } else {
        uint32_t v = (rd == 15) ? curPc + 12 : r[rd];
        if (byte) bus.write8(addr, uint8_t(v)); else bus.write32(addr, v);
        if (!pre || wb) setReg(rn, newBase);
    }
}

void Arm::halfwordTransfer(uint32_t ins) { // LDRH / STRH / LDRSB / LDRSH
    bool pre = ins & (1u << 24), up = ins & (1u << 23), immOff = ins & (1u << 22);
    bool wb = ins & (1u << 21), load = ins & (1u << 20);
    unsigned sh = (ins >> 5) & 3;           // 1=하프워드, 2=부호있는 바이트, 3=부호있는 하프워드
    int rn = (ins >> 16) & 15, rd = (ins >> 12) & 15;
    if (!load && sh != 1) { unimplemented(ins, "LDRD/STRD(ARMv5E)"); return; } // TODO
    uint32_t off = immOff ? (((ins >> 4) & 0xF0) | (ins & 0xF)) : reg(ins & 15);
    uint32_t base = reg(rn);
    uint32_t addr = pre ? (up ? base + off : base - off) : base;
    uint32_t newBase = up ? base + off : base - off;
    if (load) {
        uint32_t v;
        if (sh == 1) v = bus.read16(addr);
        else if (sh == 2) v = uint32_t(int32_t(int8_t(bus.read8(addr))));
        else v = uint32_t(int32_t(int16_t(bus.read16(addr))));   // [단순화] ARM7 비정렬 LDRSH 특이동작 무시
        if (!pre || wb) setReg(rn, newBase);
        setReg(rd, v);
    } else {
        bus.write16(addr, uint16_t(rd == 15 ? curPc + 12 : r[rd]));
        if (!pre || wb) setReg(rn, newBase);
    }
}

void Arm::blockTransfer(uint32_t ins) {    // LDM / STM (PUSH/POP)
    bool userBank = (ins & (1u << 22)) && !((ins & (1u << 20)) && (ins & (1u << 15)));
    bool restoreCpsr = (ins & (1u << 22)) && (ins & (1u << 20)) && (ins & (1u << 15));
    uint32_t savedMode = cpsr & 0x1F;
    if (userBank) setMode(ModeUsr);                  // ^ 표시: 사용자 모드 레지스터로 전송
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
            if (i == 15 && isArm9 && !restoreCpsr) branchExchange(v); else setReg(i, v);
        } else bus.write32(a, i == 15 ? curPc + 12 : r[i]);
        a += 4;
    }
    if (userBank) setMode(savedMode);
    if (wb && !(load && (list & (1u << rn)))) r[rn] = endBase;
    if (restoreCpsr) { setCpsr(curSpsr()); r[15] &= thumb() ? ~1u : ~3u; }
}

void Arm::multiply(uint32_t ins) {         // MUL / MLA
    int rd = (ins >> 16) & 15, rn = (ins >> 12) & 15, rs = (ins >> 8) & 15, rm = ins & 15;
    uint32_t res = r[rm] * r[rs];
    if (ins & (1u << 21)) res += r[rn];
    r[rd] = res;
    if (ins & (1u << 20)) setNZ(res);
}

void Arm::longMultiply(uint32_t ins) {     // UMULL / UMLAL / SMULL / SMLAL (결과 64비트)
    int hi = (ins >> 16) & 15, lo = (ins >> 12) & 15, rs = (ins >> 8) & 15, rm = ins & 15;
    uint64_t res = (ins & (1u << 22))
        ? uint64_t(int64_t(int32_t(r[rm])) * int64_t(int32_t(r[rs])))
        : uint64_t(r[rm]) * r[rs];
    if (ins & (1u << 21)) res += (uint64_t(r[hi]) << 32) | r[lo];
    r[lo] = uint32_t(res);
    r[hi] = uint32_t(res >> 32);
    if (ins & (1u << 20)) { setFlag(N, res >> 63); setFlag(Z, res == 0); }
}

// ───────────────────────── Thumb (16비트) ─────────────────────────
// 위쪽 비트 모양으로 19가지 형식을 구분합니다. 대부분 r0~r7(하위 레지스터)만 다룹니다.

void Arm::thumbStep(uint16_t ins) {
    const unsigned rd = ins & 7, rs = (ins >> 3) & 7;

    switch (ins >> 13) {
    case 0: {
        if (((ins >> 11) & 3) != 3) {                         // [1] LSL/LSR/ASR Rd, Rs, #n
            unsigned type = (ins >> 11) & 3, amt = (ins >> 6) & 31;
            bool carry = flag(C);
            uint32_t v = r[rs];
            if (amt == 0 && type != 0) amt = 32;              // LSR/ASR #0 = #32
            if (amt) v = shift(type, v, amt, carry);
            r[rd] = v; setNZ(v); setFlag(C, carry);
            return;
        }
        // [2] ADD/SUB Rd, Rs, Rn 또는 #imm3
        uint32_t operand = (ins & (1u << 10)) ? ((ins >> 6) & 7) : r[(ins >> 6) & 7];
        r[rd] = (ins & (1u << 9)) ? subFlags(r[rs], operand, 1, true) : addFlags(r[rs], operand, 0, true);
        return;
    }
    case 1: {                                                 // [3] MOV/CMP/ADD/SUB Rd, #imm8
        unsigned d = (ins >> 8) & 7;
        uint32_t imm = ins & 0xFF;
        switch ((ins >> 11) & 3) {
        case 0: r[d] = imm; setNZ(imm); break;
        case 1: subFlags(r[d], imm, 1, true); break;
        case 2: r[d] = addFlags(r[d], imm, 0, true); break;
        case 3: r[d] = subFlags(r[d], imm, 1, true); break;
        }
        return;
    }
    case 2:
        if ((ins >> 10) == 0x10) {                            // [4] ALU 연산 16종
            uint32_t a = r[rd], b = r[rs], res;
            bool carry = flag(C);
            switch ((ins >> 6) & 15) {
            case 0x0: res = a & b; r[rd] = res; setNZ(res); return;                  // AND
            case 0x1: res = a ^ b; r[rd] = res; setNZ(res); return;                  // EOR
            case 0x2: case 0x3: case 0x4: case 0x7: {                                // LSL LSR ASR ROR (레지스터만큼)
                static const unsigned types[] = {0, 0, 0, 1, 2, 0, 0, 3};
                unsigned amt = b & 0xFF;
                res = amt ? shift(types[(ins >> 6) & 7], a, amt, carry) : a;
                r[rd] = res; setNZ(res); setFlag(C, carry);
                return;
            }
            case 0x5: r[rd] = addFlags(a, b, flag(C), true); return;                 // ADC
            case 0x6: r[rd] = subFlags(a, b, flag(C), true); return;                 // SBC
            case 0x8: setNZ(a & b); return;                                          // TST
            case 0x9: r[rd] = subFlags(0, b, 1, true); return;                       // NEG
            case 0xA: subFlags(a, b, 1, true); return;                               // CMP
            case 0xB: addFlags(a, b, 0, true); return;                               // CMN
            case 0xC: res = a | b; r[rd] = res; setNZ(res); return;                  // ORR
            case 0xD: res = a * b; r[rd] = res; setNZ(res); return;                  // MUL
            case 0xE: res = a & ~b; r[rd] = res; setNZ(res); return;                 // BIC
            default:  res = ~b; r[rd] = res; setNZ(res); return;                     // MVN
            }
        }
        if ((ins >> 10) == 0x11) {                            // [5] 상위 레지스터(r8~r15) 연산 / BX / BLX
            unsigned d = rd | ((ins >> 4) & 8), s = (ins >> 3) & 15;
            uint32_t sv = reg(int(s));
            switch ((ins >> 8) & 3) {
            case 0: setReg(int(d), reg(int(d)) + sv); return;                        // ADD (플래그 안 바뀜)
            case 1: subFlags(reg(int(d)), sv, 1, true); return;                      // CMP
            case 2: setReg(int(d), sv); return;                                      // MOV
            case 3:
                if ((ins & 0x80) && isArm9) r[14] = (curPc + 2) | 1;                // BLX: 돌아올 곳(Thumb)
                branchExchange(sv);                                                  // BX
                return;
            }
        }
        if ((ins >> 11) == 0x09) {                            // [6] LDR Rd, [PC, #imm]  (상수 읽기)
            uint32_t addr = ((curPc + 4) & ~3u) + (ins & 0xFF) * 4;
            r[(ins >> 8) & 7] = bus.read32(addr);
            return;
        }
        {                                                     // [7][8] 레지스터 오프셋 읽기/쓰기
            uint32_t addr = r[rs] + r[(ins >> 6) & 7];
            switch ((ins >> 9) & 7) {
            case 0: bus.write32(addr, r[rd]); return;                                        // STR
            case 1: bus.write16(addr, uint16_t(r[rd])); return;                              // STRH
            case 2: bus.write8(addr, uint8_t(r[rd])); return;                                // STRB
            case 3: r[rd] = uint32_t(int32_t(int8_t(bus.read8(addr)))); return;              // LDRSB
            case 4: r[rd] = ror32(bus.read32(addr), (addr & 3) * 8); return;                 // LDR
            case 5: r[rd] = bus.read16(addr); return;                                        // LDRH
            case 6: r[rd] = bus.read8(addr); return;                                         // LDRB
            default: r[rd] = uint32_t(int32_t(int16_t(bus.read16(addr)))); return;          // LDRSH
            }
        }
    case 3: {                                                 // [9] 즉치 오프셋 LDR/STR(B)
        unsigned off = (ins >> 6) & 31;
        bool byte = ins & (1u << 12), load = ins & (1u << 11);
        uint32_t addr = r[rs] + (byte ? off : off * 4);
        if (load) r[rd] = byte ? bus.read8(addr) : ror32(bus.read32(addr), (addr & 3) * 8);
        else if (byte) bus.write8(addr, uint8_t(r[rd]));
        else bus.write32(addr, r[rd]);
        return;
    }
    case 4:
        if (!(ins & (1u << 12))) {                            // [10] LDRH/STRH 즉치 오프셋
            uint32_t addr = r[rs] + ((ins >> 6) & 31) * 2;
            if (ins & (1u << 11)) r[rd] = bus.read16(addr); else bus.write16(addr, uint16_t(r[rd]));
        } else {                                              // [11] SP 기준 LDR/STR (지역 변수)
            uint32_t addr = r[13] + (ins & 0xFF) * 4;
            unsigned d = (ins >> 8) & 7;
            if (ins & (1u << 11)) r[d] = ror32(bus.read32(addr), (addr & 3) * 8); else bus.write32(addr, r[d]);
        }
        return;
    case 5:
        if (!(ins & (1u << 12))) {                            // [12] ADD Rd, PC/SP, #imm (주소 계산)
            uint32_t base = (ins & (1u << 11)) ? r[13] : ((curPc + 4) & ~3u);
            r[(ins >> 8) & 7] = base + (ins & 0xFF) * 4;
            return;
        }
        if ((ins & 0x0F00) == 0x0000) {                       // [13] ADD SP, #±imm (스택 공간 확보/반납)
            uint32_t off = (ins & 0x7F) * 4;
            r[13] = (ins & 0x80) ? r[13] - off : r[13] + off;
            return;
        }
        if ((ins & 0x0600) == 0x0400) {                       // [14] PUSH / POP
            uint32_t list = ins & 0xFF;
            bool extra = ins & (1u << 8);                     // PUSH는 LR, POP은 PC 포함
            int count = __builtin_popcount(list) + extra;
            if (ins & (1u << 11)) {                           // POP
                uint32_t a = r[13];
                for (int i = 0; i < 8; ++i) if (list & (1u << i)) { r[i] = bus.read32(a); a += 4; }
                if (extra) {
                    uint32_t v = bus.read32(a); a += 4;
                    if (isArm9) branchExchange(v); else r[15] = v & ~1u;   // ARMv5는 POP {pc}로 ARM 복귀 가능
                }
                r[13] = a;
            } else {                                          // PUSH
                uint32_t a = r[13] - 4 * count;
                r[13] = a;
                for (int i = 0; i < 8; ++i) if (list & (1u << i)) { bus.write32(a, r[i]); a += 4; }
                if (extra) bus.write32(a, r[14]);
            }
            return;
        }
        if (isArm9 && (ins & 0xFF00) == 0xBE00) { unimplemented(ins, "BKPT(디버그 정지)"); return; }
        unimplemented(ins, "정의되지 않은 Thumb");
        return;
    case 6:
        if (!(ins & (1u << 12))) {                            // [15] LDMIA / STMIA
            unsigned b = (ins >> 8) & 7;
            uint32_t list = ins & 0xFF, a = r[b];
            bool load = ins & (1u << 11);
            for (unsigned i = 0; i < 8; ++i) {
                if (!(list & (1u << i))) continue;
                if (load) r[i] = bus.read32(a); else bus.write32(a, r[i]);
                a += 4;
            }
            if (!(load && (list & (1u << b)))) r[b] = a;
            return;
        }
        if (((ins >> 8) & 15) == 0xF) { hleSwi(ins & 0xFF); return; }                    // [17] SWI
        if (((ins >> 8) & 15) == 0xE) { unimplemented(ins, "정의되지 않은 Thumb"); return; }
        if (condition((ins >> 8) & 15))                       // [16] 조건 분기 (BEQ, BNE ...)
            r[15] = curPc + 4 + uint32_t(int32_t(int8_t(ins & 0xFF)) * 2);
        return;
    default:                                                  // case 7
        switch ((ins >> 11) & 3) {
        case 0: {                                             // [18] B (무조건 분기)
            int32_t off = int32_t(uint32_t(ins) << 21) >> 20;
            r[15] = curPc + 4 + off;
            return;
        }
        case 2: {                                             // [19] BL 앞부분: 상위 오프셋을 LR에 임시 저장
            int32_t off = int32_t(uint32_t(ins) << 21) >> 9;
            r[14] = curPc + 4 + off;
            return;
        }
        case 3: {                                             // [19] BL 뒷부분: 실제 점프
            uint32_t target = r[14] + (ins & 0x7FF) * 2;
            r[14] = (curPc + 2) | 1;
            r[15] = target & ~1u;
            return;
        }
        default:                                              // BLX 뒷부분 (ARM9): ARM 함수 호출
            if (!isArm9) { unimplemented(ins, "정의되지 않은 Thumb"); return; }
            uint32_t target = (r[14] + (ins & 0x7FF) * 2) & ~3u;
            r[14] = (curPc + 2) | 1;
            setFlag(T, false);
            r[15] = target;
            return;
        }
    }
}

} // namespace nds
