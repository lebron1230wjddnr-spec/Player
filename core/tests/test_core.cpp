// 코어 동작 확인 테스트. 닌텐도 ROM 대신, 테스트가 직접 만든 아주 작은 가짜 ROM을 씁니다.
#include <cstdio>
#include <cstring>
#include <ctime>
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
        0xE3A01802, // MOV r1, #0x00020000      ; DISPCNT 모드2 = VRAM 직접 표시 (뱅크 A)
        0xE5801000, // STR r1, [r0]
        0xE3A01080, // MOV r1, #0x80
        0xE5C01240, // STRB r1, [r0, #0x240]   ; VRAMCNT_A = 켜기, LCDC 연결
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
    emu.runFrame();   // 화면은 한 줄씩 그려지므로, 채우기가 끝난 뒤 한 프레임 더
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

// 16비트 Thumb 명령 묶음을 32비트 워드 배열로 포장 (리틀엔디언: 앞 명령이 하위 16비트)
static std::vector<uint32_t> packThumb(std::vector<uint16_t> h) {
    if (h.size() % 2) h.push_back(0);
    std::vector<uint32_t> w;
    for (size_t i = 0; i < h.size(); i += 2) w.push_back(h[i] | (uint32_t(h[i + 1]) << 16));
    return w;
}

static void testThumb() {
    std::printf("[테스트] ARM → Thumb 전환, 반복문, PUSH/POP, BL 함수 호출\n");
    std::vector<uint32_t> code = {
        0xE28F0001, // ADD r0, pc, #1   ; r0 = 다음다음 명령 주소 + 1 (bit0=1 → Thumb)
        0xE12FFF10, // BX r0
    };
    auto thumb = packThumb({
        0x210A, // 0: MOV r1, #10
        0x2200, // 1: MOV r2, #0
        0x1852, // 2: loop: ADD r2, r2, r1
        0x3901, // 3: SUB r1, #1
        0xD1FC, // 4: BNE loop          ; r2 = 10+9+...+1 = 55
        0xB504, // 5: PUSH {r2, lr}
        0x2200, // 6: MOV r2, #0
        0xBC08, // 7: POP {r3}          ; r3 = 55 (스택에서 꺼냄)
        0xF000, // 8: BL func (앞)
        0xF802, // 9: BL func (뒤)
        0xE7FE, // 10: B .
        0x0000, // 11: (빈칸)
        0x005B, // 12: func: LSL r3, r3, #1   ; r3 = 110
        0x4770, // 13: BX lr
    });
    code.insert(code.end(), thumb.begin(), thumb.end());
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    emu.runFrame();
    std::printf("  상태: %s\n", emu.status().c_str());
    CHECK(!emu.arm9.halted);
    CHECK(emu.arm9.cpsr & nds::Arm::T);
    CHECK(emu.arm9.r[2] == 0);
    CHECK(emu.arm9.r[3] == 110);
    CHECK(emu.arm9.r[15] == 0x02000008 + 10 * 2);
}

static void testThumbAlu() {
    std::printf("[테스트] Thumb ALU (NEG, MUL, LDR 상수, 시프트 캐리)\n");
    std::vector<uint32_t> code = { 0xE28F0001, 0xE12FFF10 };
    auto thumb = packThumb({
        0x2005, // MOV r0, #5
        0x4241, // NEG r1, r0           ; r1 = -5
        0x2207, // MOV r2, #7
        0x4342, // MUL r2, r0           ; r2 = 35
        0x4B01, // LDR r3, [pc, #4]     ; r3 = 아래 상수
        0x0FDC, // LSR r4, r3, #31      ; r4 = 1, C = bit30
        0xE7FE, // B .
        0x0000,
        0x0000, 0xC000,                 // 상수 0xC0000000
    });
    code.insert(code.end(), thumb.begin(), thumb.end());
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    emu.arm9.run(20);
    CHECK(!emu.arm9.halted);
    CHECK(emu.arm9.r[1] == uint32_t(-5));
    CHECK(emu.arm9.r[2] == 35);
    CHECK(emu.arm9.r[3] == 0xC0000000u);
    CHECK(emu.arm9.r[4] == 1);
    CHECK(emu.arm9.cpsr & nds::Arm::C);
}

static void testHalfwordAndV5() {
    std::printf("[테스트] LDRH/STRH/LDRSB/LDRSH, CLZ, 64비트 곱셈\n");
    std::vector<uint32_t> code = {
        0xE3A00621, // MOV r0, #0x02100000
        0xE3E0107F, // MVN r1, #0x7F          ; r1 = 0xFFFFFF80 (-128)
        0xE1C010B2, // STRH r1, [r0, #2]
        0xE1D020F2, // LDRSH r2, [r0, #2]     ; 0xFFFFFF80
        0xE1D030B2, // LDRH r3, [r0, #2]      ; 0x0000FF80
        0xE1D040D2, // LDRSB r4, [r0, #2]     ; 0xFFFFFF80
        0xE16F5F13, // CLZ r5, r3             ; 16
        0xE0C76191, // SMULL r6, r7, r1, r1   ; (-128)^2 = 16384
        0xE0898191, // UMULL r8, r9, r1, r1
        0xEAFFFFFE, // B .
    };
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    emu.arm9.run(10);
    std::printf("  상태: %s\n", emu.status().c_str());
    CHECK(!emu.arm9.halted);
    CHECK(emu.arm9.r[2] == 0xFFFFFF80u);
    CHECK(emu.arm9.r[3] == 0x0000FF80u);
    CHECK(emu.arm9.r[4] == 0xFFFFFF80u);
    CHECK(emu.arm9.r[5] == 16);
    CHECK(emu.arm9.r[6] == 16384 && emu.arm9.r[7] == 0);
    CHECK(emu.arm9.r[8] == 0x4000 && emu.arm9.r[9] == 0xFFFFFF00u);
}

static void testVBlankInterrupt() {
    std::printf("[테스트] VBlank 인터럽트 + VBlankIntrWait(BIOS 대기 함수)\n");
    std::vector<uint32_t> code = {
        0xE3A01008, // MOV r1, #8              ; DISPSTAT: VBlank 인터럽트 켜기
        0xE5801004, // STR r1, [r0, #4]
        0xE3A01001, // MOV r1, #1
        0xE5801210, // STR r1, [r0, #0x210]    ; IE = VBlank
        0xE5801208, // STR r1, [r0, #0x208]    ; IME = 1
        0xEF050000, // loop: SWI VBlankIntrWait
        0xE2888001, // ADD r8, r8, #1          ; 프레임마다 +1
        0xEAFFFFFC, // B loop
        // 인터럽트 처리 함수 (0x02000020)
        0xE3A00301, // MOV r0, #0x04000000
        0xE3A01001, // MOV r1, #1
        0xE5801214, // STR r1, [r0, #0x214]    ; IF: VBlank 처리 완료 표시
        0xE3A02403, // MOV r2, #0x03000000
        0xE3822C3F, // ORR r2, r2, #0x3F00
        0xE38220F8, // ORR r2, r2, #0xF8       ; r2 = 0x03003FF8 (BIOS 확인용 칸)
        0xE5923000, // LDR r3, [r2]
        0xE3833001, // ORR r3, r3, #1
        0xE5823000, // STR r3, [r2]
        0xE2899001, // ADD r9, r9, #1          ; 인터럽트 횟수
        0xE12FFF1E, // BX lr
    };
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    emu.arm9.r[0] = 0x04000000;
    emu.bus9.write32(0x03003FFC, 0x02000020);       // 게임이 하듯 인터럽트 함수 주소 등록
    for (int f = 0; f < 3; ++f) emu.runFrame();
    std::printf("  상태: %s / 인터럽트 %u회, 대기 종료 %u회\n", emu.status().c_str(), emu.arm9.r[9], emu.arm9.r[8]);
    CHECK(!emu.arm9.halted);
    CHECK(emu.arm9.r[9] == 3);
    CHECK(emu.arm9.r[8] >= 2 && emu.arm9.r[8] <= 3);
    CHECK((emu.arm9.cpsr & 0x1F) == nds::Arm::ModeSys);   // 인터럽트 모드에서 잘 돌아옴
}

static void testModeBanking() {
    std::printf("[테스트] CPU 모드 전환 시 스택 포인터 분리\n");
    std::vector<uint32_t> code = {
        0xE10F0000, // MRS r0, CPSR
        0xE3C0101F, // BIC r1, r0, #0x1F
        0xE3811012, // ORR r1, r1, #0x12      ; IRQ 모드
        0xE121F001, // MSR CPSR_c, r1
        0xE1A0200D, // MOV r2, sp             ; IRQ 모드의 스택
        0xE121F000, // MSR CPSR_c, r0         ; 원래 모드로
        0xE1A0300D, // MOV r3, sp
        0xEAFFFFFE, // B .
    };
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom(code), err));
    emu.arm9.run(8);
    CHECK(emu.arm9.r[2] == 0x03003F80u);
    CHECK(emu.arm9.r[3] == 0x03002F7Cu);
}

static void testTimers() {
    std::printf("[테스트] 타이머 넘침 인터럽트와 연쇄 타이머\n");
    nds::Nds emu;
    emu.bus9.write32(0x04000100, 0xFFF0 | (0xC0u << 16));   // 타이머0: 시작값 0xFFF0, IRQ, 켜기
    emu.bus9.write32(0x04000104, 0x0000 | (0x84u << 16));   // 타이머1: 타이머0 넘칠 때마다 +1
    emu.mem.tickTimers(0x10 * 3);                             // 16사이클마다 넘침 → 3번
    CHECK(emu.mem.io9.irqFlags & nds::IrqTimer0);
    CHECK(emu.bus9.read16(0x04000104) == 3);
    emu.bus9.write32(0x04000214, nds::IrqTimer0);            // IF에 1 쓰기 = 지우기
    CHECK(!(emu.mem.io9.irqFlags & nds::IrqTimer0));
    CHECK(emu.mem.io7.timers[0].counter == 0);               // ARM7 타이머는 별개
}

static void testIpc() {
    std::printf("[테스트] ARM9 ↔ ARM7 통신 (IPCSYNC, FIFO)\n");
    nds::Nds emu;
    emu.bus9.write16(0x04000180, 0x0500);                    // ARM9 출력 = 5
    CHECK((emu.bus7.read16(0x04000180) & 0xF) == 5);         // ARM7 입력 = 5
    emu.bus9.write16(0x04000184, 0x8000);                    // FIFO 사용
    emu.bus7.write16(0x04000184, 0x8400);                    // ARM7: 받을 것 생기면 IRQ
    CHECK(emu.bus7.read16(0x04000184) & 0x100);              // 아직 비어 있음
    emu.bus9.write32(0x04000188, 0x12345678);
    emu.bus9.write32(0x04000188, 0xCAFEBABE);
    CHECK(emu.mem.io7.irqFlags & nds::IrqIpcRecvNotEmpty);
    CHECK(emu.bus7.read32(0x04100000) == 0x12345678u);
    CHECK(emu.bus7.read32(0x04100000) == 0xCAFEBABEu);
    CHECK(emu.bus7.read16(0x04000184) & 0x100);
}

static void testDividerAndTcm() {
    std::printf("[테스트] 하드웨어 나눗셈/제곱근, ARM9 고속 메모리(DTCM)\n");
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom({0xEAFFFFFE}), err));
    emu.bus9.write16(0x04000280, 0);                         // 32/32 모드
    emu.bus9.write32(0x04000290, uint32_t(-100));
    emu.bus9.write32(0x04000298, 7);
    CHECK(int32_t(emu.bus9.read32(0x040002A0)) == -14);
    CHECK(int32_t(emu.bus9.read32(0x040002A8)) == -2);
    emu.bus9.write32(0x040002B8, 1000000);
    CHECK(emu.bus9.read32(0x040002B4) == 1000);
    emu.bus9.write32(0x03000000, 0xABCD1234);                // ARM9에게는 DTCM
    CHECK(emu.bus9.read32(0x03000000) == 0xABCD1234u);
    CHECK(emu.bus7.read32(0x03000000) == 0);                 // ARM7은 공유 WRAM을 봄 → 다른 메모리
}

static void testLz77() {
    std::printf("[테스트] BIOS LZ77 압축 풀기\n");
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom({0xEF110000 /* SWI LZ77UnCompWram */, 0xEAFFFFFE}), err));
    const uint8_t packed[] = {0x10, 8, 0, 0, 0x20, 'A', 'B', 0x30, 0x01};  // "AB" + (2칸 전부터 6글자 복사)
    for (unsigned i = 0; i < sizeof packed; ++i) emu.bus9.write8(0x02100000 + i, packed[i]);
    emu.arm9.r[0] = 0x02100000;
    emu.arm9.r[1] = 0x02200000;
    emu.arm9.run(2);
    char out[9] = {};
    for (int i = 0; i < 8; ++i) out[i] = char(emu.bus9.read8(0x02200000 + i));
    std::printf("  결과: %s\n", out);
    CHECK(std::strcmp(out, "ABABABAB") == 0);
}

static void testVramBanks() {
    std::printf("[테스트] VRAM 뱅크 연결 (용도별 주소 바꾸기)\n");
    nds::Nds emu;
    emu.bus9.write8(0x04000240, 0x80);                       // A → LCDC (0x06800000)
    emu.bus9.write16(0x06800010, 0x1234);
    CHECK(emu.bus9.read16(0x06800010) == 0x1234);
    emu.bus9.write8(0x04000240, 0x80 | (1 << 3) | 1);        // A → 엔진A 배경, 위치 1 (0x06020000)
    CHECK(emu.bus9.read16(0x06800010) == 0);                 // LCDC에서는 사라짐
    CHECK(emu.bus9.read16(0x06020010) == 0x1234);            // 배경 주소에서 같은 데이터가 보임
    CHECK(emu.bus9.read16(0x06000010) == 0);                 // 위치 0은 비어 있음
    emu.bus9.write8(0x06020010, 0xFF);                       // VRAM 8비트 쓰기는 무시됨
    CHECK(emu.bus9.read16(0x06020010) == 0x1234);
    emu.bus9.write8(0x04000242, 0x82);                       // C → ARM7 메모리
    emu.bus7.write32(0x06000000, 0xDEADBEEF);
    CHECK(emu.bus7.read32(0x06000000) == 0xDEADBEEFu);
    CHECK(emu.bus7.read8(0x04000240) & 1);                   // VRAMSTAT: C가 ARM7에 연결됨
    CHECK(emu.mem.vram.bank[2][0] == 0xEF);
}

static void testSharedWram() {
    std::printf("[테스트] 공유 WRAM 나누기 (WRAMCNT)\n");
    nds::Nds emu;
    emu.bus9.write8(0x04000247, 1);                          // ARM9 = 뒤 16KB, ARM7 = 앞 16KB
    emu.bus9.write32(0x03000000, 0x11111111);
    emu.bus7.write32(0x03000000, 0x22222222);
    CHECK(emu.mem.sharedWram[0x4000] == 0x11);
    CHECK(emu.mem.sharedWram[0] == 0x22);
    emu.bus9.write8(0x04000247, 3);                          // 모두 ARM7
    CHECK(emu.bus9.read32(0x03000000) == 0);                 // ARM9에게는 안 보임 (DTCM 꺼진 상태)
}

static void testDma() {
    std::printf("[테스트] DMA 즉시 복사 / 채우기 / VBlank 반복\n");
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom({0xEAFFFFFE}), err));
    for (int i = 0; i < 8; ++i) emu.bus9.write32(0x02100000 + i * 4, 0x100 + i);
    // ① 즉시 복사 8워드 (32비트)
    emu.bus9.write32(0x040000B0, 0x02100000);
    emu.bus9.write32(0x040000B4, 0x02200000);
    emu.bus9.write32(0x040000B8, 8 | (1u << 26) | 0x80000000u);
    CHECK(emu.bus9.read32(0x0220001C) == 0x107);
    CHECK(!(emu.bus9.read32(0x040000B8) & 0x80000000u));    // 끝나면 꺼짐
    // ② 고정 주소에서 채우기 (16비트, 소스 고정)
    emu.bus9.write32(0x040000BC, 0x02100000);
    emu.bus9.write32(0x040000C0, 0x02300000);
    emu.bus9.write32(0x040000C4, 4 | (2u << 23) | 0x80000000u);
    CHECK(emu.bus9.read16(0x02300006) == 0x100);
    // ③ VBlank마다 반복, 끝나면 인터럽트
    emu.bus9.write32(0x040000C8, 0x02100000);
    emu.bus9.write32(0x040000CC, 0x02380100);
    emu.bus9.write32(0x040000D0, 1 | (1u << 26) | (3u << 21) | (1u << 25) | (1u << 27) | (1u << 30) | 0x80000000u);
    CHECK(emu.bus9.read32(0x02380100) == 0);                 // 아직 VBlank 전
    emu.runFrame();
    CHECK(emu.bus9.read32(0x02380100) == 0x100);             // 첫 VBlank: 첫 워드 복사
    emu.runFrame();
    CHECK(emu.bus9.read32(0x02380100) == 0x101);             // 다음 VBlank: 소스는 이어서, 목적지는 처음으로(재시작)
    CHECK(emu.mem.io9.irqFlags & (nds::IrqDma0 << 2));
    CHECK(emu.bus9.read32(0x040000D0) & 0x80000000u);        // 반복 DMA는 켜진 채 유지
}

// 2D 엔진 테스트 공통 준비: 엔진A 일반 모드, VRAM A=배경, B=스프라이트, 색 지정
static void setup2d(nds::Nds& emu, uint32_t dispcnt) {
    emu.bus9.write8(0x04000240, 0x81);                        // 뱅크 A → 엔진A 배경 (0x06000000)
    emu.bus9.write8(0x04000241, 0x82);                        // 뱅크 B → 엔진A 스프라이트 (0x06400000)
    emu.bus9.write32(0x04000000, dispcnt);
    emu.bus9.write16(0x05000000, 0x7C00);                     // 배경색(backdrop) = 파랑
    emu.bus9.write16(0x05000002, 0x001F);                     // BG 팔레트 1 = 빨강
    emu.bus9.write16(0x05000204, 0x03E0);                     // OBJ 팔레트 2 = 초록
    for (int i = 0; i < 32; i += 2) emu.bus9.write16(0x06004020 + i, 0x1111);  // 타일 1: 모두 색 1
    emu.bus9.write16(0x06000000, 1);                          // 맵 (0,0) = 타일 1
    for (int i = 0; i < 32; i += 2) emu.bus9.write16(0x06400000 + i, 0x2222); // OBJ 타일 0: 모두 색 2
}

static const uint32_t RED = 0xFFFF0000u, BLUE = 0xFF0000FFu, GREEN = 0xFF00FF00u;

static void testTextBgAndScroll() {
    std::printf("[테스트] 2D: 타일 배경과 가로 스크롤\n");
    nds::Nds emu;
    setup2d(emu, 0x10000 | 0x100);                            // 일반 모드, BG0 켜기
    emu.bus9.write16(0x04000008, 1 << 2);                     // BG0: 타일 데이터 0x4000
    emu.gpu.renderLine(0);
    const uint32_t* t = emu.topScreen();
    CHECK(t[0] == RED && t[7] == RED);
    CHECK(t[8] == BLUE);                                      // 타일 밖 = 배경색
    emu.bus9.write16(0x04000010, 4);                          // 가로 스크롤 4픽셀
    emu.gpu.renderLine(0);
    CHECK(t[3] == RED && t[4] == BLUE);
}

static void testSpritePriority() {
    std::printf("[테스트] 2D: 스프라이트와 우선순위\n");
    nds::Nds emu;
    setup2d(emu, 0x10000 | 0x100 | 0x1000 | 0x10);            // BG0 + OBJ, 1D 매핑
    emu.bus9.write16(0x04000008, 1 << 2);
    emu.bus9.write16(0x07000000, 0);                          // OBJ0: y=0, 8x8, 16색
    emu.bus9.write16(0x07000002, 4);                          // x=4
    emu.bus9.write16(0x07000004, 0);                          // 타일 0, 우선순위 0
    for (int i = 1; i < 128; ++i) emu.bus9.write16(0x07000000 + i * 8, 0x0200); // 나머지 숨김
    emu.gpu.renderLine(0);
    const uint32_t* t = emu.topScreen();
    CHECK(t[0] == RED && t[4] == GREEN && t[11] == GREEN && t[12] == BLUE);
    emu.bus9.write16(0x07000004, 2 << 10);                    // OBJ 우선순위 2 (BG0는 0) → BG가 위
    emu.gpu.renderLine(0);
    CHECK(t[4] == RED && t[8] == GREEN);
}

static void testBlendWindowBrightness() {
    std::printf("[테스트] 2D: 반투명, 창, 마스터 밝기\n");
    nds::Nds emu;
    setup2d(emu, 0x10000 | 0x100);
    emu.bus9.write16(0x04000008, 1 << 2);
    emu.bus9.write16(0x04000050, 0x0001 | (1 << 6) | (1 << 13));   // BG0 + 배경색을 반반 섞기
    emu.bus9.write16(0x04000052, 8 | (8 << 8));
    emu.gpu.renderLine(0);
    const uint32_t* t = emu.topScreen();
    CHECK(t[0] == nds::Gpu::rgb555ToArgb(15 | (15 << 10)));  // 빨강 절반 + 파랑 절반
    emu.bus9.write16(0x04000050, 0);
    emu.bus9.write32(0x04000000, 0x10000 | 0x100 | (1 << 13)); // 창0 켜기
    emu.bus9.write16(0x04000040, (0 << 8) | 2);                // 창0: x 0~1
    emu.bus9.write16(0x04000044, (0 << 8) | 192);
    emu.bus9.write16(0x04000048, 0);                           // 창 안: 아무 층도 안 보임
    emu.bus9.write16(0x0400004A, 0x3F);                        // 창 밖: 모두 보임
    emu.gpu.renderLine(0);
    CHECK(t[0] == BLUE && t[1] == BLUE && t[2] == RED);
    emu.bus9.write16(0x0400006C, (2 << 14) | 16);              // 마스터 밝기: 완전히 어둡게
    emu.gpu.renderLine(0);
    CHECK(t[2] == 0xFF000000u);
}

static void testBitmapBgAndEngineB() {
    std::printf("[테스트] 2D: 직접색 비트맵 BG, 엔진B(아래 화면)\n");
    nds::Nds emu;
    setup2d(emu, 0x10000 | 3 | 0x800);                        // 모드 3, BG3(확장) 켜기
    emu.bus9.write16(0x0400000E, 0x4084);                     // BG3: 직접색 비트맵 256×256
    emu.bus9.write16(0x04000030, 0x100);                      // 확대 1배 (PA)
    emu.bus9.write16(0x04000036, 0x100);                      // (PD)
    emu.bus9.write16(0x06000002, 0x801F);                     // (1,0) 빨강, bit15 = 보임
    emu.bus9.write32(0x04001000, 0x10000);                    // 엔진B 일반 모드
    emu.bus9.write16(0x05000400, 0x03E0);                     // 엔진B 배경색 = 초록
    emu.gpu.renderLine(0);
    CHECK(emu.topScreen()[1] == RED && emu.topScreen()[0] == BLUE);
    CHECK(emu.bottomScreen()[0] == GREEN);
}

static std::vector<uint8_t> makeBigRom() {
    auto rom = makeRom({0xEAFFFFFE});
    rom.resize(0x20000);
    for (size_t i = 0x8000; i < rom.size(); ++i) rom[i] = uint8_t(i * 7 + (i >> 8));
    return rom;
}

static void cardCommandRead(nds::Nds& emu, uint32_t addr) {
    emu.bus9.write32(0x040001A8, 0xB7u | ((addr >> 24) << 8) | (((addr >> 16) & 0xFF) << 16) | (((addr >> 8) & 0xFF) << 24));
    emu.bus9.write32(0x040001AC, addr & 0xFF);
    emu.bus9.write32(0x040001A4, 0x80000000u | (1u << 24));      // 시작, 0x200바이트
}

static void testCardRead() {
    std::printf("[테스트] 게임카드: 데이터 읽기 명령(B7)과 완료 인터럽트\n");
    nds::Nds emu;
    std::string err;
    auto rom = makeBigRom();
    CHECK(emu.loadRom(rom, err));
    emu.bus9.write16(0x040001A0, 0xC000);                          // 카드 켜기 + 완료 IRQ 허용
    cardCommandRead(emu, 0x9000);
    CHECK(emu.bus9.read32(0x040001A4) & 0x00800000u);             // 데이터 준비됨
    uint32_t first = emu.bus9.read32(0x04100010);
    CHECK(first == (rom[0x9000] | (rom[0x9001] << 8) | (rom[0x9002] << 16) | (uint32_t(rom[0x9003]) << 24)));
    for (int i = 1; i < 128; ++i) emu.bus9.read32(0x04100010);
    CHECK(!(emu.bus9.read32(0x040001A4) & 0x80000000u));          // 끝
    CHECK(emu.mem.io9.irqFlags & nds::IrqCardDone);
}

static void testRomFromFile() {
    std::printf("[테스트] 파일에서 ROM 불러오기(mmap): 복사 없이 연결 + 카드 읽기\n");
    auto rom = makeBigRom();
    const char* path = "/tmp/ndsemu_test_rom.nds";
    FILE* f = std::fopen(path, "wb");
    CHECK(f != nullptr);
    if (!f) return;
    std::fwrite(rom.data(), 1, rom.size(), f);
    std::fclose(f);
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRomPath(path, err));
    CHECK(emu.info().title == "TEST ROM");
    emu.bus9.write16(0x040001A0, 0x8000);
    cardCommandRead(emu, 0x9000);
    uint32_t first = emu.bus9.read32(0x04100010);
    CHECK(first == (rom[0x9000] | (rom[0x9001] << 8) | (rom[0x9002] << 16) | (uint32_t(rom[0x9003]) << 24)));
    // 두 번째 ROM으로 바꿔 불러도 문제없어야 함 (이전 연결 해제)
    CHECK(emu.loadRomPath(path, err));
    emu.runFrame();
    CHECK(!emu.loadRomPath("/tmp/없는파일.nds", err));
    std::remove(path);
}

static void testCardDma() {
    std::printf("[테스트] 게임카드: 카드 DMA로 자동 복사\n");
    nds::Nds emu;
    std::string err;
    auto rom = makeBigRom();
    CHECK(emu.loadRom(rom, err));
    emu.bus9.write16(0x040001A0, 0x8000);
    emu.bus9.write32(0x040000B0, 0x04100010);
    emu.bus9.write32(0x040000B4, 0x02200000);
    emu.bus9.write32(0x040000B8, 1 | (1u << 26) | (2u << 23) | (1u << 25) | (5u << 27) | 0x80000000u);
    cardCommandRead(emu, 0x10000);
    CHECK(!(emu.bus9.read32(0x040001A4) & 0x80000000u));          // DMA가 다 가져감
    bool same = true;
    for (int i = 0; i < 0x200; ++i) same &= emu.bus9.read8(0x02200000 + i) == rom[0x10000 + i];
    CHECK(same);
}

static uint8_t spi(nds::Nds& emu, uint8_t v, bool last) {
    emu.bus9.write16(0x040001A0, uint16_t(0x8000 | 0x2000 | (last ? 0 : 0x40)));
    emu.bus9.write8(0x040001A2, v);
    return emu.bus9.read8(0x040001A2);
}

static void testSaveEeprom() {
    std::printf("[테스트] 세이브: EEPROM 종류 자동 판별, 쓰기/읽기, 파일로 내보내기\n");
    nds::Nds emu;
    spi(emu, 0x06, true);                                          // 쓰기 허용
    const uint8_t cmd[] = {0x02, 0x00, 0x10};                      // 주소 2바이트 쓰기 명령
    for (uint8_t b : cmd) spi(emu, b, false);
    for (int i = 0; i < 8; ++i) spi(emu, uint8_t(0xA0 + i), i == 7);
    CHECK(emu.mem.card.saveType == nds::Card::SaveType::Eeprom64K);
    CHECK(emu.saveData().size() == 64 * 1024);
    CHECK(emu.saveData()[0x10] == 0xA0 && emu.saveData()[0x17] == 0xA7);
    CHECK(emu.saveDirty());
    for (uint8_t b : {uint8_t(0x03), uint8_t(0x00), uint8_t(0x12)}) spi(emu, b, false);
    CHECK(spi(emu, 0, false) == 0xA2);
    CHECK(spi(emu, 0, true) == 0xA3);
    // 파일에서 불러오기: 크기로 종류 결정
    nds::Nds emu2;
    std::vector<uint8_t> file(512 * 1024, 0x5A);
    emu2.loadSave(file);
    CHECK(emu2.mem.card.saveType == nds::Card::SaveType::Flash512K);
    for (uint8_t b : {uint8_t(0x03), uint8_t(0x01), uint8_t(0x00), uint8_t(0x00)}) spi(emu2, b, false);
    CHECK(spi(emu2, 0, true) == 0x5A);
}

static uint8_t spi7(nds::Nds& emu, int device, uint8_t v, bool last) {
    emu.bus7.write16(0x040001C0, uint16_t(0x8000 | (device << 8) | (last ? 0 : 0x0800)));
    emu.bus7.write8(0x040001C2, v);
    return emu.bus7.read8(0x040001C2);
}

static void testTouchAndFirmware() {
    std::printf("[테스트] ARM7 SPI: 터치 좌표, 펌웨어 사용자 설정, 전원 관리\n");
    nds::Nds emu;
    std::string err;
    CHECK(emu.loadRom(makeRom({0xEAFFFFFE}), err));
    emu.setTouch(true, 100, 50);
    CHECK(!(emu.bus7.read16(0x04000136) & 0x40));            // 펜 눌림 표시
    spi7(emu, 2, 0xD0, false);                                // X 좌표 측정
    int hi = spi7(emu, 2, 0, false), lo = spi7(emu, 2, 0, true);
    CHECK((((hi << 8) | lo) >> 3) == 100 * nds::Spi::kAdcPerPixel);
    spi7(emu, 2, 0x90, false);                                // Y 좌표
    hi = spi7(emu, 2, 0, false); lo = spi7(emu, 2, 0, true);
    CHECK((((hi << 8) | lo) >> 3) == 50 * nds::Spi::kAdcPerPixel);
    // 펌웨어에서 사용자 설정 읽기 → CRC가 맞아야 게임이 믿고 씀
    for (uint8_t b : {uint8_t(0x03), uint8_t(0x03), uint8_t(0xFE), uint8_t(0x00)}) spi7(emu, 1, b, false);
    uint8_t user[0x74];
    for (int i = 0; i < 0x74; ++i) user[i] = spi7(emu, 1, 0, i == 0x73);
    CHECK(nds::crc16(0xFFFF, user, 0x70) == (user[0x72] | (user[0x73] << 8)));
    CHECK(user[0x06] == 'P');
    CHECK(emu.bus9.read8(0x027FFC80 + 0x06) == 'P');          // RAM 사본도 있음
    // 전원 관리: 레지스터 4(밝기) 쓰고 읽기
    spi7(emu, 0, 0x04, false); spi7(emu, 0, 0x02, true);
    spi7(emu, 0, 0x84, false);
    CHECK(spi7(emu, 0, 0, true) == 0x02);
}

static std::time_t fixedTime() {
    std::tm t{};
    t.tm_year = 2026 - 1900; t.tm_mon = 11; t.tm_mday = 8; t.tm_hour = 20; t.tm_min = 30; t.tm_sec = 45; t.tm_isdst = -1;
    return std::mktime(&t);
}

static void testRtc() {
    std::printf("[테스트] 실시간 시계(RTC) 날짜·시간 읽기\n");
    nds::Nds emu;
    emu.mem.rtc.now = fixedTime;
    auto w = [&](uint16_t v) { emu.bus7.write16(0x04000138, v); };
    w(0x0070);                                                // 모두 출력 방향, 선택 해제
    w(0x0074);                                                // 선택
    uint8_t cmd = 0x06 | (2 << 4) | 0x80;                     // 날짜+시간 읽기
    for (int i = 0; i < 8; ++i) {
        uint16_t bit = (cmd >> i) & 1;
        w(uint16_t(0x0074 | bit)); w(uint16_t(0x0076 | bit));
    }
    uint8_t got[7] = {};
    for (int byte = 0; byte < 7; ++byte)
        for (int i = 0; i < 8; ++i) {
            w(0x0064); w(0x0066);                             // 데이터 핀 = 입력, 클럭 0→1
            got[byte] |= uint8_t((emu.bus7.read16(0x04000138) & 1) << i);
        }
    w(0x0060);
    std::printf("  읽은 값: 20%02X-%02X-%02X %02X:%02X:%02X\n", got[0], got[1], got[2], got[4] & 0x3F, got[5], got[6]);
    CHECK(got[0] == 0x26 && got[1] == 0x12 && got[2] == 0x08);
    CHECK((got[4] & 0x3F) == 0x20 && got[5] == 0x30 && got[6] == 0x45);
    CHECK(got[4] & 0x40);                                     // 오후
}

static void testSoundPcmAndPsg() {
    std::printf("[테스트] 사운드: PCM16 한 번 재생, 사각파(PSG), ADPCM\n");
    nds::Nds emu;
    const int16_t pcm[4] = {1000, 2000, 3000, 4000};
    for (int i = 0; i < 4; ++i) emu.bus7.write16(0x02300000 + i * 2, uint16_t(pcm[i]));
    emu.bus7.write16(0x04000500, 0x807F);                         // 사운드 켜기, 최대 볼륨
    emu.bus7.write32(0x04000404, 0x02300000);                     // 채널0 소스
    emu.bus7.write16(0x04000408, uint16_t(0x10000 - 512));        // 출력 1샘플마다 소스 1샘플
    emu.bus7.write32(0x0400040C, 2);                              // 길이 2워드 = 4샘플
    emu.bus7.write32(0x04000400, 127 | (64u << 16) | (2u << 27) | (1u << 29) | 0x80000000u);
    emu.mem.sound.advance(1024 * 6);
    int16_t out[12] = {};
    CHECK(emu.readAudio(out, 6) == 6);
    std::printf("  오른쪽: %d %d %d %d %d\n", out[1], out[3], out[5], out[7], out[9]);
    CHECK(out[1] > 0 && out[3] > out[1] && out[5] > out[3] && out[7] > out[5]);
    CHECK(out[9] == 0);                                            // 끝나면 조용
    CHECK(!(emu.bus7.read32(0x04000400) & 0x80000000u));          // 한 번 재생 → 자동 정지

    // 사각파: 채널 8, 듀티 50% → 4칸 +, 4칸 -
    emu.bus7.write16(0x04000488, uint16_t(0x10000 - 512));
    emu.bus7.write32(0x04000480, 127 | (64u << 16) | (3u << 24) | (3u << 29) | 0x80000000u);
    emu.mem.sound.advance(1024 * 8);
    int16_t sq[16] = {};
    CHECK(emu.readAudio(sq, 8) == 8);
    int pos = 0, neg = 0;
    for (int i = 0; i < 8; ++i) (sq[i * 2 + 1] > 0 ? pos : neg)++;
    CHECK(pos == 4 && neg == 4);
    emu.bus7.write32(0x04000480, 0);

    // ADPCM: 시작값 0, 니블 7(크게 증가)이 반복 → 값이 계속 커져야 함
    emu.bus7.write32(0x02310000, 0x00000000);                     // 헤더: 값 0, 단계 0
    for (int i = 0; i < 8; ++i) emu.bus7.write32(0x02310004 + i * 4, 0x77777777);
    emu.bus7.write32(0x04000414, 0x02310000);
    emu.bus7.write16(0x04000418, uint16_t(0x10000 - 512));
    emu.bus7.write32(0x0400041C, 8);
    emu.bus7.write32(0x04000410, 127 | (64u << 16) | (2u << 27) | (2u << 29) | 0x80000000u);
    int prev = -1; bool rising = true;
    for (int i = 0; i < 10; ++i) {
        emu.mem.sound.advance(1024);
        int v = emu.mem.sound.ch[1].sample;
        rising &= v > prev; prev = v;
    }
    CHECK(rising);
    CHECK(emu.mem.sound.ch[1].adpcmIndex == 80);                   // 매번 +8
}

// 3D 명령 보내기 도우미 (명령별 주소에 직접 쓰기)
static void gx(nds::Nds& emu, uint8_t cmd, std::initializer_list<uint32_t> params) {
    uint32_t addr = 0x04000400 + cmd * 4u;
    if (params.size() == 0) emu.bus9.write32(addr, 0);
    for (uint32_t p : params) emu.bus9.write32(addr, p);
}
static uint32_t xy(int x, int y) { return uint32_t(uint16_t(x)) | (uint32_t(uint16_t(y)) << 16); }

static void drawTriangle(nds::Nds& emu, uint16_t color, int z) {
    gx(emu, 0x29, {(31u << 16) | 0xC0});                       // 불투명, 앞뒷면 모두
    gx(emu, 0x40, {0});                                        // 삼각형 시작
    gx(emu, 0x20, {color});
    gx(emu, 0x23, {xy(-2048, -2048), uint32_t(uint16_t(z))});  // (-0.5, -0.5)
    gx(emu, 0x23, {xy(2048, -2048), uint32_t(uint16_t(z))});   // ( 0.5, -0.5)
    gx(emu, 0x23, {xy(0, 2048), uint32_t(uint16_t(z))});       // ( 0  ,  0.5)
    gx(emu, 0x41, {});
}

static void test3dTriangle() {
    std::printf("[테스트] 3D: 삼각형 그리기 → BG0으로 화면에 표시\n");
    nds::Nds emu;
    drawTriangle(emu, 0x001F, 0);
    CHECK(emu.bus9.read32(0x04000604) == (1u | (3u << 16)));   // 다각형 1개
    gx(emu, 0x50, {0});                                        // SWAP_BUFFERS
    CHECK(emu.bus9.read32(0x04000600) & (1u << 27));           // VBlank 전까지 바쁨
    emu.mem.gpu3d.vblank();
    CHECK(emu.mem.gpu3d.alpha(128, 96) == 31);
    CHECK(emu.mem.gpu3d.color(128, 96) == 0x001F);
    CHECK(emu.mem.gpu3d.alpha(5, 5) == 0);                     // 삼각형 밖은 투명
    emu.bus9.write32(0x04000000, 0x10000 | 0x100 | 8);         // 엔진A: BG0 = 3D
    emu.bus9.write16(0x05000000, 0x7C00);
    emu.gpu.renderLine(96);
    CHECK(emu.topScreen()[96 * 256 + 128] == RED);
    CHECK(emu.topScreen()[96 * 256 + 5] == BLUE);
}

static void test3dPackedAndDepth() {
    std::printf("[테스트] 3D: 묶음 명령(FIFO), 깊이 비교\n");
    nds::Nds emu;
    // 묶음: [POLYGON_ATTR, BEGIN, COLOR, VTX_16] + 매개변수들
    emu.bus9.write32(0x04000400, 0x29u | (0x40u << 8) | (0x20u << 16) | (0x23u << 24));
    for (uint32_t v : {(31u << 16) | 0xC0u, 0u, 0x7C00u, xy(-2048, -2048), uint32_t(uint16_t(-2048))}) emu.bus9.write32(0x04000400, v);
    emu.bus9.write32(0x04000400, 0x23u | (0x23u << 8));
    for (uint32_t v : {xy(2048, -2048), uint32_t(uint16_t(-2048)), xy(0, 2048), uint32_t(uint16_t(-2048))}) emu.bus9.write32(0x04000400, v);
    CHECK(emu.mem.gpu3d.polygonCount() == 1);
    drawTriangle(emu, 0x001F, 0);                              // 빨강은 더 멀리(z=0) → 가려져야 함
    gx(emu, 0x50, {0});
    emu.mem.gpu3d.vblank();
    CHECK(emu.mem.gpu3d.color(128, 96) == 0x7C00);             // 가까운 파랑이 보임
}

static void test3dTexture() {
    std::printf("[테스트] 3D: 텍스처(직접색) 입히기\n");
    nds::Nds emu;
    emu.bus9.write8(0x04000240, 0x80);                         // 뱅크 A를 잠시 CPU 창구로
    for (int i = 0; i < 64; ++i) emu.bus9.write16(0x06800000 + i * 2, 0x83E0);   // 8×8 초록, 보임
    emu.bus9.write8(0x04000240, 0x83);                         // 뱅크 A → 텍스처 슬롯 0
    emu.bus9.write32(0x04000060, 1);                           // 3D 텍스처 켜기
    gx(emu, 0x2A, {7u << 26});                                 // 직접색, 8×8, 주소 0
    gx(emu, 0x29, {(31u << 16) | 0xC0});
    gx(emu, 0x40, {0});
    gx(emu, 0x20, {0x7FFF});                                   // 흰색 × 텍스처 = 텍스처 색
    gx(emu, 0x22, {xy(0, 0)});      gx(emu, 0x23, {xy(-2048, -2048), 0});
    gx(emu, 0x22, {xy(128, 0)});    gx(emu, 0x23, {xy(2048, -2048), 0});
    gx(emu, 0x22, {xy(64, 128)});   gx(emu, 0x23, {xy(0, 2048), 0});
    gx(emu, 0x50, {0});
    emu.mem.gpu3d.disp3dCnt = emu.mem.gpuReg16(0, 0x60);
    emu.mem.gpu3d.vblank();
    CHECK(emu.mem.gpu3d.color(128, 96) == 0x03E0);
}

static void test3dMatrices() {
    std::printf("[테스트] 3D: 행렬 이동·스택, 위치 테스트\n");
    nds::Nds emu;
    gx(emu, 0x10, {2});                                        // 위치+방향 행렬
    gx(emu, 0x15, {});                                         // 단위 행렬
    gx(emu, 0x11, {});                                         // PUSH
    CHECK(((emu.bus9.read32(0x04000600) >> 8) & 31) == 1);
    gx(emu, 0x1C, {4096, 0, 0});                               // x로 1.0 이동
    gx(emu, 0x71, {0, 0});                                     // POS_TEST (0,0,0)
    CHECK(int32_t(emu.bus9.read32(0x04000620)) == 4096 && int32_t(emu.bus9.read32(0x0400062C)) == 4096);
    gx(emu, 0x12, {1});                                        // POP 1
    gx(emu, 0x71, {0, 0});
    CHECK(int32_t(emu.bus9.read32(0x04000620)) == 0);
    CHECK(((emu.bus9.read32(0x04000600) >> 8) & 31) == 0);
}

int main() {
    testFillScreenRed();
    testFlags();
    testPushPopAndCall();
    testKeysAndBadRom();
    testUnknownInstructionHalts();
    testThumb();
    testThumbAlu();
    testHalfwordAndV5();
    testVBlankInterrupt();
    testModeBanking();
    testTimers();
    testIpc();
    testDividerAndTcm();
    testLz77();
    testVramBanks();
    testSharedWram();
    testDma();
    testTextBgAndScroll();
    testSpritePriority();
    testBlendWindowBrightness();
    testBitmapBgAndEngineB();
    testCardRead();
    testRomFromFile();
    testCardDma();
    testSaveEeprom();
    testTouchAndFirmware();
    testRtc();
    testSoundPcmAndPsg();
    test3dTriangle();
    test3dPackedAndDepth();
    test3dTexture();
    test3dMatrices();
    std::printf(failures ? "\n실패 %d건\n" : "\n모든 테스트 통과\n", failures);
    return failures ? 1 : 0;
}
