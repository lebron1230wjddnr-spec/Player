// sound.h — DS 사운드: 16개 채널을 섞어서 스테레오 소리를 만듭니다 (ARM7이 제어)
//   채널 0~15 : 메모리에 있는 소리 데이터(PCM8, PCM16, IMA-ADPCM) 재생
//   채널 8~13 : 사각파(PSG, 삐- 소리)도 가능,  채널 14~15 : 잡음(노이즈)도 가능
// 원리: 채널마다 '타이머'가 정해진 속도로 다음 샘플로 넘어감 → 모든 채널 값을 더해 1/32768초마다 출력
#pragma once
#include <cstdint>
#include <vector>

namespace nds {

class Bus;

class Sound {
public:
    static constexpr int kSampleRate = 32768;            // 출력 샘플 수/초
    static constexpr int kCyclesPerSample = 1024;        // 33MHz ÷ 32768 ≈ 1023 [근사치]

    struct Channel {
        uint32_t cnt = 0, src = 0;
        uint16_t timer = 0, loopStart = 0;
        uint32_t length = 0;
        // 재생 상태
        uint32_t counter = 0;                            // 타이머 진행값
        uint32_t pos = 0;                                // 바이트/니블 위치
        int16_t sample = 0;
        int adpcmValue = 0, adpcmIndex = 0, loopValue = 0, loopIndex = 0;
        uint16_t lfsr = 0x7FFF;
        uint32_t psgStep = 0;
    };
    Channel ch[16];
    uint16_t masterCnt = 0, bias = 0x200;

    Bus* bus = nullptr;                                  // ARM7 버스 (소리 데이터 읽기)

    uint32_t readReg(uint32_t a);
    void writeReg(uint32_t a, uint32_t v, uint32_t mask);
    void advance(int cycles);                            // ARM7 사이클만큼 진행하며 샘플 생성

    // 만들어진 소리 꺼내기 (스테레오 16비트, L R L R …). 꺼낸 프레임 수를 돌려줌
    size_t read(int16_t* out, size_t maxFrames);
    size_t available() const { return (writeIdx - readIdx) / 2; }

private:
    int cycleAcc = 0;
    std::vector<int16_t> ring = std::vector<int16_t>(kSampleRate * 2);  // 1초 분량
    size_t writeIdx = 0, readIdx = 0;
    void startChannel(int n);
    void stepChannel(int n);                             // 다음 샘플로
    void mixOne();
};

} // namespace nds
