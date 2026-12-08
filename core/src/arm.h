// arm.h — ARM CPU 인터프리터(Interpreter)
// 같은 클래스로 ARM9(ARMv5TE, 67MHz)과 ARM7(ARMv4T, 33MHz) 둘 다 흉내 냅니다.
#pragma once
#include <cstdint>
#include <string>
#include "memory.h"

namespace nds {

class Arm {
public:
    Arm(Bus& bus, bool isArm9) : bus(bus), isArm9(isArm9) {}

    uint32_t r[16] = {};   // r13=SP(스택), r14=LR(복귀주소), r15=PC(다음 명령 위치)
    uint32_t cpsr = 0x1F;  // 상태 레지스터: N Z C V 플래그 + 모드
    bool halted = false;
    std::string haltReason;

    void reset(uint32_t entry);
    void run(int instructions);       // 정해진 수만큼 명령 실행
    void step();

    static constexpr uint32_t N = 1u << 31, Z = 1u << 30, C = 1u << 29, V = 1u << 28, T = 1u << 5;

private:
    Bus& bus;
    bool isArm9;
    uint32_t curPc = 0;               // 지금 실행 중인 명령의 주소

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
    void halfwordTransfer(uint32_t ins);
    void longMultiply(uint32_t ins);
    void dataProcessing(uint32_t ins);
    void singleTransfer(uint32_t ins);
    void blockTransfer(uint32_t ins);
    void multiply(uint32_t ins);
};

} // namespace nds
