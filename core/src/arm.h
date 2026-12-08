// arm.h — ARM CPU 인터프리터(Interpreter)
// 같은 클래스로 ARM9(ARMv5TE, 67MHz)과 ARM7(ARMv4T, 33MHz) 둘 다 흉내 냅니다.
#pragma once
#include <cstdint>
#include <string>
#include "memory.h"

namespace nds {

class Arm {
public:
    uint32_t currentPc() const { return curPc; }   // 지금 실행 중인 명령 주소 (오류 보고용)
    Arm(Bus& bus, Memory& mem, bool isArm9) : bus(bus), mem(mem), io(isArm9 ? mem.io9 : mem.io7), isArm9(isArm9) {}

    uint32_t r[16] = {};   // r13=SP(스택), r14=LR(복귀주소), r15=PC(다음 명령 위치)
    uint32_t cpsr = 0x1F;  // 상태 레지스터: N Z C V 플래그 + I(인터럽트 금지) + T(Thumb) + 모드
    bool halted = false;   // 오류로 정지 (모르는 명령 등)
    bool sleeping = false; // 정상적인 대기 (인터럽트가 오면 깨어남)
    std::string haltReason;

    void reset(uint32_t entry);
    void run(int instructions);       // 정해진 수만큼 명령 실행
    void step();
    void setModeSp(uint32_t mode, uint32_t sp);   // 직접부팅 때 모드별 스택 설정

    static constexpr uint32_t N = 1u << 31, Z = 1u << 30, C = 1u << 29, V = 1u << 28;
    static constexpr uint32_t I = 1u << 7, T = 1u << 5;
    // CPU 모드: 상황(평상시/인터럽트/BIOS 호출…)마다 r13·r14를 따로 가짐 → 서로의 스택을 망치지 않음
    static constexpr uint32_t ModeUsr = 0x10, ModeFiq = 0x11, ModeIrq = 0x12, ModeSvc = 0x13,
                              ModeAbt = 0x17, ModeUnd = 0x1B, ModeSys = 0x1F;
    // BIOS 대신 쓰는 '가짜 복귀 주소': 게임의 인터럽트 함수가 여기로 돌아오면 에뮬이 마무리
    static constexpr uint32_t kIrqReturnMagic = 0xFFFF0100;

    // ARM9 CP15 (캐시·고속메모리 설정 장치)
    uint32_t cp15Control = 0x00012078, cp15Dtcm = 0, cp15Itcm = 0;
    void cp15WriteDtcm(uint32_t v);
    void cp15WriteItcm(uint32_t v);
    void cp15WriteControl(uint32_t v);

private:
    Bus& bus;
    Memory& mem;
    CpuIo& io;
    bool isArm9;
    uint32_t curPc = 0;               // 지금 실행 중인 명령의 주소

    // 모드별 보관함 [0]=USR/SYS [1]=FIQ [2]=IRQ [3]=SVC [4]=ABT [5]=UND
    uint32_t bankSp[6] = {}, bankLr[6] = {}, spsr[6] = {};
    uint32_t fiqHi[5] = {}, usrHi[5] = {}; // FIQ 모드는 r8~r12도 따로 가짐
    bool intrWaitActive = false;      // IntrWait BIOS 함수 진행 중

    static int bankIndex(uint32_t mode);
    void setMode(uint32_t mode);
    void setCpsr(uint32_t v) { setMode(v & 0x1F); cpsr = v; }
    uint32_t& curSpsr() { return spsr[bankIndex(cpsr & 0x1F)]; }
    bool privileged() const { return (cpsr & 0x1F) != ModeUsr; }
    void enterIrq();
    void leaveIrq();

    bool thumb() const { return cpsr & T; }
    // 파이프라인 때문에 PC는 ARM에선 +8, Thumb에선 +4 앞을 가리키는 것처럼 보임
    uint32_t reg(int n) const { return n == 15 ? curPc + (thumb() ? 4 : 8) : r[n]; }
    void setReg(int n, uint32_t v) { r[n] = (n == 15) ? (v & (thumb() ? ~1u : ~3u)) : v; }
    void branchExchange(uint32_t target) { setFlag(T, target & 1); r[15] = target & ~1u; } // bit0=1이면 Thumb으로
    bool flag(uint32_t f) const { return cpsr & f; }
    void setFlag(uint32_t f, bool on) { cpsr = on ? (cpsr | f) : (cpsr & ~f); }
    void setNZ(uint32_t v) { setFlag(N, v >> 31); setFlag(Z, v == 0); }
    bool condition(uint32_t cond) const;
    void unimplemented(uint32_t ins, const char* what);

    uint32_t shift(unsigned type, uint32_t v, unsigned amt, bool& carry); // amt>=1
    uint32_t addFlags(uint32_t a, uint32_t b, uint32_t cin, bool s);
    uint32_t subFlags(uint32_t a, uint32_t b, uint32_t cin, bool s);    // a - b - !cin
    uint32_t shifterOperand(uint32_t ins, bool& carry);
    void armStep(uint32_t ins);
    void thumbStep(uint16_t ins);
    void dataProcessing(uint32_t ins);
    void singleTransfer(uint32_t ins);
    void halfwordTransfer(uint32_t ins);
    void blockTransfer(uint32_t ins);
    void multiply(uint32_t ins);
    void longMultiply(uint32_t ins);
    void coprocessor(uint32_t ins);

    // bios_hle.cpp: BIOS 함수(SWI)를 C++로 흉내 (High-Level Emulation)
    void hleSwi(uint32_t number);
    uint32_t irqCheckAddress() const { return isArm9 ? mem.dtcmBase + 0x3FF8 : 0x0380FFF8; }
    uint32_t irqHandlerAddress() const { return isArm9 ? mem.dtcmBase + 0x3FFC : 0x0380FFFC; }
};

} // namespace nds
