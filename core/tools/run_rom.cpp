// run_rom.cpp — 화면 없이(PC 터미널에서) 실제 ROM을 돌려 보는 도구
// 사용법: run_rom <게임.nds> [프레임 수=600] [출력 폴더=.]
//   → 일정 간격으로 위/아래 화면을 PPM 그림 파일로 저장하고, 속도와 상태를 출력
// ROM 파일은 저장소에 넣지 않습니다(.gitignore). 본인 소유 파일로만 테스트하세요.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "nds.h"

static void writePpm(const std::string& path, const uint32_t* top, const uint32_t* bottom) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", nds::kWidth, nds::kHeight * 2);
    for (int s = 0; s < 2; ++s) {
        const uint32_t* px = s ? bottom : top;
        for (int i = 0; i < nds::kWidth * nds::kHeight; ++i) {
            uint32_t c = px[i];  // ARGB
            unsigned char rgb[3] = { uint8_t(c >> 16), uint8_t(c >> 8), uint8_t(c) };
            std::fwrite(rgb, 1, 3, f);
        }
    }
    std::fclose(f);
}

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "사용법: %s <게임.nds> [프레임수] [출력폴더]\n", argv[0]); return 2; }
    int frames = argc > 2 ? std::atoi(argv[2]) : 600;
    std::string out = argc > 3 ? argv[3] : ".";

    nds::Nds emu;
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    if (!emu.loadRomPath(argv[1], err)) { std::fprintf(stderr, "불러오기 실패: %s\n", err.c_str()); return 1; }
    auto t1 = std::chrono::steady_clock::now();
    std::printf("불러오기 %.1f ms\n", std::chrono::duration<double, std::milli>(t1 - t0).count());

    for (int i = 1; i <= frames; ++i) {
        // 시작 화면을 넘기려고 120프레임마다 START/A를 잠깐 누름
        uint32_t keys = 0;
        if (i % 120 >= 100 && i % 120 < 106) keys = (i / 120) % 2 ? nds::KeyA : nds::KeyStart;
        emu.setKeys(keys);
        emu.runFrame();
        if (i % 60 == 0 || i == frames) {
            auto now = std::chrono::steady_clock::now();
            double sec = std::chrono::duration<double>(now - t1).count();
            std::printf("프레임 %d  (평균 %.1f fps)  %s\n", i, i / sec, emu.status().c_str());
            char name[64];
            std::snprintf(name, sizeof name, "/frame_%05d.ppm", i);
            writePpm(out + name, emu.topScreen(), emu.bottomScreen());
        }
    }
    return 0;
}
