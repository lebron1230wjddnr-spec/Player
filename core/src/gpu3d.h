// gpu3d.h — DS 3D 엔진 (소프트웨어로 그림)
//
// DS 3D는 두 단계로 나뉩니다:
//   ① 지오메트리 엔진: 게임이 보낸 명령(행렬, 꼭짓점, 색, 텍스처 좌표…)을 받아
//      꼭짓점을 화면 좌표로 바꾸고 다각형 목록을 만듦
//   ② 렌더링 엔진: SWAP_BUFFERS 명령 후 다음 VBlank에 다각형 목록을 256×192 그림으로 그림
//      → 이 그림이 다음 프레임 동안 2D 엔진A의 BG0 자리에 표시됨
#pragma once
#include <cstdint>
#include <vector>
#include "vram.h"

namespace nds {

class Gpu3d {
public:
    Gpu3d() { reset(); }
    Vram* vram = nullptr;                 // 텍스처·팔레트가 있는 VRAM (Memory가 연결)
    void reset();

    // I/O (ARM9 0x04000320~0x040006A3)
    bool owns(uint32_t a) const { return a >= 0x04000320 && a < 0x040006A4; }
    uint32_t read(uint32_t a);
    void write(uint32_t a, uint32_t v, uint32_t mask);

    void vblank();                        // 교체 요청이 있었으면 장면을 그림
    bool fifoIrqWanted() const;           // GXSTAT 설정상 FIFO 인터럽트를 원하는지

    // 2D 엔진이 읽는 결과 (줄 단위)
    uint16_t color(int x, int y) const { return outColor[y * 256 + x]; }
    uint8_t alpha(int x, int y) const { return outAlpha[y * 256 + x]; }   // 0이면 투명

    uint32_t disp3dCnt = 0;               // 엔진A의 0x04000060 (Memory가 반영)
    int polygonCount() const { return int(polys.size()); }

    // 내부 행렬은 20.12 고정소수점 (4096 = 1.0)
    struct Matrix { int32_t m[16]; };

private:

    // ── 명령 처리 ──
    std::vector<uint32_t> params;         // 모으는 중인 매개변수
    uint8_t pendingCmds[4] = {}; int pendingCount = 0, pendingIndex = 0;   // 묶음(packed) 명령
    void fifoWrite(uint32_t v);           // 0x04000400: 묶음 명령 입구
    void commandWrite(uint8_t cmd, uint32_t v);   // 0x04000440~: 명령별 입구
    void execute(uint8_t cmd, const uint32_t* p);
    static int paramCount(uint8_t cmd);

    // ── 행렬 ──
    unsigned mtxMode = 0;
    Matrix proj, pos, vec, tex, clip;
    Matrix projStack, texStack, posStack[32], vecStack[32];
    int posSp = 0, projSp = 0;
    bool stackError = false;
    bool clipDirty = true;
    void updateClip();
    void multCurrent(const Matrix& m, bool includeVector);

    // ── 꼭짓점·다각형 ──
    struct Vertex {
        float x, y, z, w;                 // 잘라내기(clip) 좌표
        float r, g, b;                    // 0~31
        float s, t;                       // 텍스처 좌표 (텍셀 단위)
        float sx = 0, sy = 0, sz = 0;     // 화면 좌표 (그릴 때 계산)
    };
    struct Polygon {
        Vertex v[10]; int n = 0;
        uint32_t attr = 0, texParam = 0, palBase = 0;
        bool translucent = false;
        bool wBuffer = false;
    };
    std::vector<Polygon> polys;           // 이번 장면에 쌓이는 다각형
    std::vector<Polygon> renderList;      // 교체 요청 시점에 확정된 목록
    Vertex cur{};                         // 다음 꼭짓점에 쓰일 색/텍스처 좌표
    int16_t lastX = 0, lastY = 0, lastZ = 0;
    int16_t rawS = 0, rawT = 0;
    unsigned primType = 0;
    std::vector<Vertex> primVerts;        // 지금 만드는 도형의 꼭짓점
    int stripCount = 0;
    uint32_t polyAttr = 0, polyAttrLatched = 0, texParam = 0, palBase = 0;
    bool swapPending = false;
    uint32_t swapParam = 0;
    void submitVertex(int16_t x, int16_t y, int16_t z);
    void emitPolygon(const Vertex* v, int n);

    // ── 빛(조명) ──
    uint16_t difColor = 0, ambColor = 0, speColor = 0, emiColor = 0;
    bool useShininess = false;
    uint8_t shininess[128] = {};
    float lightDir[4][3] = {}; uint16_t lightColor[4] = {};
    void applyLight(int16_t nx, int16_t ny, int16_t nz);

    // ── 뷰포트·결과 ──
    int vpX1 = 0, vpY1 = 0, vpX2 = 255, vpY2 = 191;
    int32_t posResult[4] = {}; int16_t vecResult[3] = {};
    uint16_t clearColor = 0; uint8_t clearAlpha = 0, clearPolyId = 0; uint16_t clearDepth = 0x7FFF;
    uint16_t toonTable[32] = {};
    uint8_t alphaTestRef = 0;
    uint32_t gxstatIrqMode = 0;

    // ── 렌더링 ──
    std::vector<uint16_t> outColor = std::vector<uint16_t>(256 * 192);
    std::vector<uint8_t> outAlpha = std::vector<uint8_t>(256 * 192);
    std::vector<uint32_t> depth = std::vector<uint32_t>(256 * 192);
    void render();
    void drawPolygon(const Polygon& p);
    bool sampleTexture(const Polygon& p, float s, float t, uint16_t& color, uint8_t& alpha) const;
    uint8_t texByte(uint32_t addr) const { return Vram::read8(vram->tex, 32, addr); }
    uint16_t texPalette(uint32_t addr) const;
};

} // namespace nds
