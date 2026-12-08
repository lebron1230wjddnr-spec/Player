// rom.h — .nds 파일 헤더(Header) 읽기
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nds {

struct CpuImage {               // ARM9 또는 ARM7 이 실행할 코드 덩어리
    uint32_t romOffset = 0;     // .nds 파일 안의 위치
    uint32_t entry = 0;         // 처음 실행할 주소
    uint32_t ramAddress = 0;    // RAM 어디에 복사할지
    uint32_t size = 0;
};

struct RomInfo {
    std::string title;          // 0x000, 12글자
    std::string gameCode;       // 0x00C, 4글자
    CpuImage arm9, arm7;        // 0x020 / 0x030
};

// 성공하면 true. 실패하면 err에 한국어 이유
bool parseRomHeader(const uint8_t* rom, size_t size, RomInfo& out, std::string& err);
// 헤더 부분(headerLen ≥ 0x200)만 있을 때: 범위 검사는 전체 파일 크기(fileSize)로
bool parseRomHeaderSized(const uint8_t* header, size_t headerLen, size_t fileSize, RomInfo& out, std::string& err);

} // namespace nds
