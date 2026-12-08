// 코어 동작 확인 테스트. 닌텐도 ROM 대신, 테스트가 직접 만든 아주 작은 가짜 ROM을 씁니다.
#include <cstdio>
#include <cstring>
#include <vector>
#include "nds.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("  실패: %s (줄 %d)\n", #cond, __LINE__); ++failures; } } while (0)

// ARM9 코드 + ARM7 코드(무한루프)를 담은 최소 .nds 이미지 생성
static std::vector<uint8_t> makeRom(const std::vector<uint32_t>& arm9Code) {
    std::vector<uint8_t> rom(0x6000, 0);
    std::memcpy(&rom[0], "TEST ROM", 8);
    std::memcpy(&rom[0x0C], "TEST", 4);
    auto put32 = [&](size_t o, uint32_t v) { std::memcpy(&rom[o], &v, 4); };
    put32(0x20, 0x4000); put32(0x24, 0x02000000); put32(0x28, 0x02000000); put32(0x2C, uint32_t(arm9Code.size() * 4));
    put32(0x30, 0x5000); put32(0x34, 0x02380000); put32(0x38, 0x02380000); put32(0x3C, 4);
    for (size_t i = 0; i < arm9Code.size(); ++i) put32(0x4000 + i * 4, arm9Code[i]);
    put32(0x5000, 0xEAFFFFFE); // ARM7: B . (제자리 반복)
    return rom;
}

static void testFillScreenRed() {
    std::printf("[테스트] 위 화면을 빨간색으로 채우는 프로그램\n");
    std::vector<uint32_t> code = {
        0xE3A00301, // MOV r0, #0x04000000      ; I/O 시작 주소
        0xE3A01802, // MOV r1, #0x00020000      ; DISPCNT 모드2 = VRAM 직접 표시
        0xE5801000, // STR r1, [r0]
        0xE3A02668, // MOV r2, #0x06800000      ; VRAM 뱅크 A
        0xE3A0301F, // MOV r3, #0x1F            ; 빨강 (RGB555)
        0xE1833803, // ORR r3, r3, r3, LSL #16  ; 픽셀 2개 한번에
        0xE3A04A06, // MOV r4, #0x6000          ; 256*192/2 워드
        0xE4823004, // loop: STR r3, [r2], #4
        0xE2544001, // SUBS r4, r4, #1
        0x1AFFFFFC, // BNE loop
        0xEAFFFFFE, // B .
    };
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    CHECK(emu.info().title == "TEST ROM");
    emu.runFrame();
    std::printf("  상태: %s\n", emu.status().c_str());
    CHECK(!emu.arm9.halted && !emu.arm7.halted);
    CHECK(emu.arm9.r[4] == 0);
    CHECK(emu.topScreen()[0] == 0xFFFF0000u);                       // 첫 픽셀 빨강
    CHECK(emu.topScreen()[256 * 192 - 1] == 0xFFFF0000u);            // 마지막 픽셀 빨강
}

static void testFlags() {
    std::printf("[테스트] 덧셈 플래그(Z, C) 계산\n");
    std::vector<uint32_t> code = {
        0xE3E00000, // MVN r0, #0        ; r0 = 0xFFFFFFFF
        0xE2901001, // ADDS r1, r0, #1   ; r1 = 0, Z=1, C=1 (올림 발생)
        0xEAFFFFFE, // B .
    };
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    emu.arm9.run(3);
    CHECK(emu.arm9.r[1] == 0);
    CHECK(emu.arm9.cpsr & nds::Arm::Z);
    CHECK(emu.arm9.cpsr & nds::Arm::C);
    CHECK(!(emu.arm9.cpsr & nds::Arm::V));
}

static void testPushPopAndCall() {
    std::printf("[테스트] 함수 호출(BL)과 스택(PUSH/POP)\n");
    std::vector<uint32_t> code = {
        0xE3A00007, // MOV r0, #7
        0xEB000000, // BL func   (+8 → 주소 0x0C)
        0xEAFFFFFE, // B .
        0xE92D4001, // func: PUSH {r0, lr}
        0xE3A00000, // MOV r0, #0
        0xE8BD4001, // POP {r0, lr}
        0xE2800001, // ADD r0, r0, #1
        0xE12FFF1E, // BX lr
    };
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    uint32_t sp = emu.arm9.r[13];
    emu.arm9.run(20);
    CHECK(emu.arm9.r[0] == 8);
    CHECK(emu.arm9.r[13] == sp);
    CHECK(emu.arm9.r[15] == 0x02000008);
}

static void testKeysAndBadRom() {
    std::printf("[테스트] 버튼 레지스터와 잘못된 파일 거부\n");
    nds::Nds emu;
    emu.setKeys(nds::KeyA | nds::KeyStart | nds::KeyX);
    CHECK(emu.bus9.read16(0x04000130) == (0x3FF & ~0x9));            // A(bit0), Start(bit3) 눌림=0
    CHECK((emu.bus7.read16(0x04000136) & 1) == 0);                   // X 눌림
    std::string err;
    CHECK(!emu.loadRom(std::vector<uint8_t>(100, 0), err));
    std::printf("  거부 이유: %s\n", err.c_str());
}

static void testUnknownInstructionHalts() {
    std::printf("[테스트] 모르는 명령은 멈추고 이유를 알림\n");
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom({0xEF000005 /* SWI 5 */}), err));
    emu.runFrame();
    CHECK(emu.arm9.halted);
    std::printf("  상태: %s\n", emu.status().c_str());
}

int main() {
    testFillScreenRed();
    testFlags();
    testPushPopAndCall();
    testKeysAndBadRom();
    testUnknownInstructionHalts();
    std::printf(failures ? "\n실패 %d건\n" : "\n모든 테스트 통과\n", failures);
    return failures ? 1 : 0;
}
