// bios_hle.cpp — BIOS 함수 흉내 (HLE: High-Level Emulation)
// 게임은 SWI 명령으로 BIOS의 공용 함수(나눗셈, 복사, 압축 풀기, 대기…)를 부릅니다.
// 닌텐도 BIOS 파일이 없으므로, 같은 결과를 내는 C++ 코드로 대신합니다.
// 함수 번호와 동작은 공개 문서 GBATEK 기준입니다.
#include <cmath>
#include <cstdio>
#include <vector>
#include "arm.h"

namespace nds {

void Arm::hleSwi(uint32_t n) {
    switch (n) {
    case 0x03:                                   // WaitByLoop: 정해진 횟수만큼 빈 반복 → 그냥 넘어감
        r[0] = 0;
        return;

    case 0x04: case 0x05: {                      // IntrWait / VBlankIntrWait: 특정 인터럽트가 올 때까지 대기
        // 동작 원리: 게임의 인터럽트 함수가 '확인용 칸'(irqCheckAddress)에 처리한 종류를 표시해 둠
        //   → 그 표시가 원하는 종류와 겹치면 대기 끝. 아니면 다시 잠듦.
        // 구현: 조건이 안 맞으면 PC를 SWI 명령으로 되돌리고 잠듦 → 인터럽트 처리 후 SWI를 다시 실행해 재확인
        uint32_t want = (n == 0x05) ? 1u : r[1];
        bool discardOld = (n == 0x05) ? true : (r[0] & 1);
        io.ime = 1;                              // BIOS가 IME를 켜는 것과 동일
        uint32_t check = bus.read32(irqCheckAddress());
        if (!intrWaitActive && discardOld) { check &= ~want; bus.write32(irqCheckAddress(), check); }
        if (check & want) {                      // 기다리던 인터럽트가 이미 처리됨 → 끝
            bus.write32(irqCheckAddress(), check & ~want);
            intrWaitActive = false;
            if (n == 0x05) { r[0] = 1; r[1] = 1; }
            return;
        }
        intrWaitActive = true;
        if (n == 0x05) { r[0] = 1; r[1] = 1; }  // 다시 실행할 때 같은 조건이 되도록
        else r[0] = 0;                           // 두 번째부터는 '기존 표시 지우기' 하지 않음
        r[15] = curPc;                           // 이 SWI를 다시 실행하도록 되감기
        sleeping = true;
        return;
    }

    case 0x06:                                   // Halt: 아무 인터럽트나 올 때까지 잠자기
        sleeping = true;
        return;

    case 0x09: {                                 // Div: r0 / r1 → 몫 r0, 나머지 r1, |몫| r3
        int32_t num = int32_t(r[0]), den = int32_t(r[1]);
        if (den == 0) { unimplemented(0x09, "SWI Div 0으로 나누기"); return; }
        int32_t q = (num == INT32_MIN && den == -1) ? num : num / den;
        int32_t m = (num == INT32_MIN && den == -1) ? 0 : num % den;
        r[0] = uint32_t(q); r[1] = uint32_t(m); r[3] = uint32_t(q < 0 ? -int64_t(q) : q);
        return;
    }

    case 0x0B: {                                 // CpuSet: 메모리 복사/채우기 (16 또는 32비트 단위)
        uint32_t src = r[0], dst = r[1], count = r[2] & 0x1FFFFF;
        bool fill = r[2] & (1u << 24), word = r[2] & (1u << 26);
        if (word) {
            uint32_t v = bus.read32(src);
            for (uint32_t i = 0; i < count; ++i) {
                if (!fill) v = bus.read32(src + i * 4);
                bus.write32(dst + i * 4, v);
            }
        } else {
            uint16_t v = bus.read16(src);
            for (uint32_t i = 0; i < count; ++i) {
                if (!fill) v = bus.read16(src + i * 2);
                bus.write16(dst + i * 2, v);
            }
        }
        return;
    }

    case 0x0C: {                                 // CpuFastSet: 32비트 단위 고속 복사/채우기 (8개씩)
        uint32_t src = r[0], dst = r[1], count = r[2] & 0x1FFFFF;
        count = (count + 7) & ~7u;
        bool fill = r[2] & (1u << 24);
        uint32_t v = bus.read32(src);
        for (uint32_t i = 0; i < count; ++i) {
            if (!fill) v = bus.read32(src + i * 4);
            bus.write32(dst + i * 4, v);
        }
        return;
    }

    case 0x0D: {                                 // Sqrt: 정수 제곱근
        uint32_t v = r[0];
        uint32_t s = uint32_t(std::sqrt(double(v)));
        while (uint64_t(s) * s > v) --s;
        while (uint64_t(s + 1) * (s + 1) <= v) ++s;
        r[0] = s;
        return;
    }

    case 0x0E: {                                 // GetCRC16: 데이터 검사값 계산
        uint32_t crc = r[0] & 0xFFFF, addr = r[1], len = r[2];
        for (uint32_t i = 0; i < len; i += 2) {
            uint16_t data = bus.read16(addr + i);
            // GBATEK의 4비트 표 방식과 결과가 같은 비트 단위 CRC-16 (다항식 0xA001)
            for (int b = 0; b < 16; ++b) {
                bool bit = (crc ^ (data >> b)) & 1;
                crc >>= 1;
                if (bit) crc ^= 0xA001;
            }
        }
        r[0] = crc;
        r[3] = len ? bus.read16(addr + len - 2) : 0;
        return;
    }

    case 0x0F:                                   // IsDebugger: 개발기 아님
        r[0] = 0;
        return;

    case 0x11: case 0x12: {                      // LZ77 압축 풀기 (0x11: 일반 RAM, 0x12: VRAM용 16비트 쓰기)
        // 그래픽·데이터 압축에 아주 흔히 쓰임
        uint32_t src = r[0], dst = r[1];
        uint32_t header = bus.read32(src); src += 4;
        uint32_t size = header >> 8;
        std::vector<uint8_t> out;
        out.reserve(size);
        while (out.size() < size) {
            uint8_t flags = bus.read8(src++);
            for (int b = 7; b >= 0 && out.size() < size; --b) {
                if (flags & (1u << b)) {         // 1 = "앞에 나온 내용을 다시 복사"
                    uint8_t b0 = bus.read8(src++), b1 = bus.read8(src++);
                    uint32_t disp = (((b0 & 0xF) << 8) | b1) + 1, len = (b0 >> 4) + 3;
                    for (uint32_t k = 0; k < len && out.size() < size; ++k)
                        out.push_back(disp <= out.size() ? out[out.size() - disp] : 0);
                } else out.push_back(bus.read8(src++));   // 0 = 그대로 1바이트
            }
        }
        if (n == 0x11) for (uint32_t i = 0; i < size; ++i) bus.write8(dst + i, out[i]);
        else for (uint32_t i = 0; i < size; i += 2)
            bus.write16(dst + i, uint16_t(out[i] | ((i + 1 < size ? out[i + 1] : 0) << 8)));
        return;
    }

    case 0x14: case 0x15: {                      // RL(반복 길이) 압축 풀기
        uint32_t src = r[0], dst = r[1];
        uint32_t size = bus.read32(src) >> 8; src += 4;
        std::vector<uint8_t> out;
        while (out.size() < size) {
            uint8_t f = bus.read8(src++);
            if (f & 0x80) { uint8_t v = bus.read8(src++); for (int k = 0; k < (f & 0x7F) + 3; ++k) out.push_back(v); }
            else for (int k = 0; k < (f & 0x7F) + 1; ++k) out.push_back(bus.read8(src++));
        }
        out.resize(size);
        if (n == 0x14) for (uint32_t i = 0; i < size; ++i) bus.write8(dst + i, out[i]);
        else for (uint32_t i = 0; i < size; i += 2)
            bus.write16(dst + i, uint16_t(out[i] | ((i + 1 < size ? out[i + 1] : 0) << 8)));
        return;
    }

    default: {
        char what[48];
        std::snprintf(what, sizeof what, "BIOS 함수 0x%02X(SWI)", n);
        unimplemented(thumb() ? bus.read16(curPc) : bus.read32(curPc), what); // TODO: BitUnPack, Huffman, Diff, 사운드 표 등
        return;
    }
    }
}

} // namespace nds
