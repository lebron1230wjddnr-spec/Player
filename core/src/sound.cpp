#include "sound.h"
#include <algorithm>
#include "memory.h"

namespace nds {

// IMA-ADPCM 표 (공개 표준 표)
static const int16_t kAdpcmStep[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
    107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
    5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767};
static const int8_t kAdpcmIndex[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

uint32_t Sound::readReg(uint32_t a) {
    if (a >= 0x04000400 && a < 0x04000500) {
        const Channel& c = ch[(a >> 4) & 15];
        switch (a & 0xF) {
        case 0x0: return c.cnt;
        default: return 0;                               // 나머지는 쓰기 전용
        }
    }
    if (a == 0x04000500) return masterCnt;
    if (a == 0x04000504) return bias;
    return 0;
}

void Sound::writeReg(uint32_t a, uint32_t v, uint32_t mask) {
    auto merge = [&](uint32_t old) { return (old & ~mask) | (v & mask); };
    if (a >= 0x04000400 && a < 0x04000500) {
        int n = (a >> 4) & 15;
        Channel& c = ch[n];
        switch (a & 0xF) {
        case 0x0: {
            bool wasOn = c.cnt & 0x80000000u;
            c.cnt = merge(c.cnt);
            if (!wasOn && (c.cnt & 0x80000000u)) startChannel(n);   // 시작 비트가 켜지는 순간 처음부터
            break;
        }
        case 0x4: c.src = merge(c.src) & 0x07FFFFFC; break;
        case 0x8: {
            uint32_t old = c.timer | (uint32_t(c.loopStart) << 16);
            uint32_t nv = merge(old);
            c.timer = uint16_t(nv); c.loopStart = uint16_t(nv >> 16);
            break;
        }
        case 0xC: c.length = merge(c.length) & 0x3FFFFF; break;
        }
        return;
    }
    if (a == 0x04000500) masterCnt = uint16_t(merge(masterCnt));
    if (a == 0x04000504) bias = uint16_t(merge(bias) & 0x3FF);
    // TODO: 사운드 캡처(0x04000508~)
}

void Sound::startChannel(int n) {
    Channel& c = ch[n];
    c.counter = c.timer;
    c.pos = 0;
    c.psgStep = 0;
    c.lfsr = 0x7FFF;
    c.sample = 0;
    unsigned format = (c.cnt >> 29) & 3;
    if (format == 2 && bus) {                            // ADPCM: 첫 4바이트 = 시작 값 + 단계 번호
        uint32_t header = bus->read32(c.src);
        c.adpcmValue = int16_t(header & 0xFFFF);
        c.adpcmIndex = std::min(88, int((header >> 16) & 0x7F));
        c.pos = 8;                                        // 니블 단위 위치 (헤더 4바이트 = 8니블 건너뜀)
        c.sample = int16_t(c.adpcmValue);
    }
}

void Sound::stepChannel(int n) {
    Channel& c = ch[n];
    unsigned format = (c.cnt >> 29) & 3;
    unsigned repeat = (c.cnt >> 27) & 3;
    uint32_t totalBytes = (uint32_t(c.loopStart) + c.length) * 4;     // 전체 길이 (반복 시작점 + 반복 길이)
    uint32_t loopBytes = uint32_t(c.loopStart) * 4;

    auto endReached = [&](uint32_t posBytes) {
        if (posBytes < totalBytes) return false;
        if (repeat == 1) return true;                     // 반복: 호출한 쪽에서 위치를 되돌림
        c.cnt &= ~0x80000000u;                            // 한 번 재생: 끝나면 정지
        c.sample = 0;
        return true;
    };

    switch (format) {
    case 0:                                               // PCM8
        if (endReached(c.pos)) { if (!(c.cnt & 0x80000000u)) return; c.pos = loopBytes; }
        c.sample = int16_t(int8_t(bus->read8(c.src + c.pos)) * 256);
        c.pos += 1;
        break;
    case 1:                                               // PCM16
        if (endReached(c.pos)) { if (!(c.cnt & 0x80000000u)) return; c.pos = loopBytes; }
        c.sample = int16_t(bus->read16(c.src + c.pos));
        c.pos += 2;
        break;
    case 2: {                                             // IMA-ADPCM: 4비트로 '직전 값에서 얼마나 변하는지' 저장
        if (c.pos == loopBytes * 2 && loopBytes >= 4) { c.loopValue = c.adpcmValue; c.loopIndex = c.adpcmIndex; }
        if (endReached(c.pos / 2)) {
            if (!(c.cnt & 0x80000000u)) return;
            c.pos = loopBytes * 2;
            c.adpcmValue = c.loopValue; c.adpcmIndex = c.loopIndex;
        }
        uint8_t b = bus->read8(c.src + c.pos / 2);
        int nib = (c.pos & 1) ? (b >> 4) : (b & 15);
        int step = kAdpcmStep[c.adpcmIndex];
        int diff = step >> 3;
        if (nib & 1) diff += step >> 2;
        if (nib & 2) diff += step >> 1;
        if (nib & 4) diff += step;
        c.adpcmValue = (nib & 8) ? std::max(-0x7FFF, c.adpcmValue - diff) : std::min(0x7FFF, c.adpcmValue + diff);
        c.adpcmIndex = std::clamp(c.adpcmIndex + kAdpcmIndex[nib & 7], 0, 88);
        c.sample = int16_t(c.adpcmValue);
        c.pos += 1;
        break;
    }
    default:                                              // PSG(사각파) 또는 노이즈
        if (n >= 8 && n <= 13) {
            unsigned duty = (c.cnt >> 24) & 7;            // 8칸 중 (duty+1)칸이 높음
            c.sample = (c.psgStep % 8) >= (7 - duty) ? -0x7FFF : 0x7FFF;
            c.psgStep++;
        } else if (n >= 14) {
            bool carry = c.lfsr & 1;
            c.lfsr >>= 1;
            if (carry) c.lfsr ^= 0x6000;
            c.sample = carry ? -0x7FFF : 0x7FFF;
        } else c.sample = 0;
        break;
    }
}

void Sound::mixOne() {
    static const int shifts[4] = {0, 1, 2, 4};
    int32_t left = 0, right = 0;
    for (int n = 0; n < 16; ++n) {
        Channel& c = ch[n];
        if (!(c.cnt & 0x80000000u) || !bus) continue;
        // 채널 타이머는 33MHz/2 로 증가, 0x10000에 닿을 때마다 다음 샘플
        c.counter += kCyclesPerSample / 2;
        uint32_t period = 0x10000u - c.timer;
        if (period == 0) period = 1;
        while (c.counter >= 0x10000u && (c.cnt & 0x80000000u)) {
            c.counter -= period;
            stepChannel(n);
        }
        int32_t s = c.sample;
        s = s * int32_t(c.cnt & 0x7F) / 128;              // 채널 볼륨
        s >>= shifts[(c.cnt >> 8) & 3];                   // 볼륨 나눗셈
        int pan = (c.cnt >> 16) & 0x7F;                   // 0=왼쪽, 64=가운데, 127=오른쪽
        left += s * (127 - pan) / 128;
        right += s * pan / 128;
    }
    int master = masterCnt & 0x7F;
    if (!(masterCnt & 0x8000)) master = 0;                // 사운드 꺼짐
    // [단순화] 16채널 합이 넘치지 않도록 1/4로 줄임 (실제 기기도 합친 뒤 비트를 잘라냄)
    left = std::clamp(left * master / 128 / 4, -32768, 32767);
    right = std::clamp(right * master / 128 / 4, -32768, 32767);
    if (writeIdx - readIdx >= ring.size()) readIdx += 2;  // 버퍼가 가득 → 가장 오래된 것 버림
    ring[writeIdx % ring.size()] = int16_t(left);
    ring[(writeIdx + 1) % ring.size()] = int16_t(right);
    writeIdx += 2;
}

void Sound::advance(int cycles) {
    cycleAcc += cycles;
    while (cycleAcc >= kCyclesPerSample) { cycleAcc -= kCyclesPerSample; mixOne(); }
}

size_t Sound::read(int16_t* out, size_t maxFrames) {
    size_t frames = std::min(maxFrames, available());
    for (size_t i = 0; i < frames * 2; ++i) out[i] = ring[(readIdx + i) % ring.size()];
    readIdx += frames * 2;
    return frames;
}

} // namespace nds
