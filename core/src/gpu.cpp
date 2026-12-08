#include "gpu.h"
#include <algorithm>

namespace nds {

Gpu::Engine Gpu::engine(int id) const {
    const Vram& v = mem.vram;
    if (id == 0) return {0, mem.dispcntA, v.abg, 32, v.aobj, 16, 0x000, 0x000};
    return {1, mem.dispcntB, v.bbg, 8, v.bobj, 8, 0x400, 0x400};
}

uint16_t Gpu::extPalBg(const Engine& e, int slot, uint32_t index) const {
    uint8_t* p = (e.id == 0 ? mem.vram.abgExtPal : mem.vram.bbgExtPal)[slot];
    if (!p) return 0;
    return uint16_t((p[index * 2] | (p[index * 2 + 1] << 8)) & 0x7FFF);
}

uint16_t Gpu::extPalObj(const Engine& e, uint32_t index) const {
    uint8_t* p = e.id == 0 ? mem.vram.aobjExtPal : mem.vram.bobjExtPal;
    if (!p) return 0;
    return uint16_t((p[index * 2] | (p[index * 2 + 1] << 8)) & 0x7FFF);
}

static int32_t signExtend28(uint32_t v) { return int32_t(v << 4) >> 4; }

void Gpu::reloadAffine(int eid, int which) {
    uint32_t off = which ? 0x38 : 0x28;
    uint32_t x = mem.gpuReg16(eid, off) | (uint32_t(mem.gpuReg16(eid, off + 2)) << 16);
    uint32_t y = mem.gpuReg16(eid, off + 4) | (uint32_t(mem.gpuReg16(eid, off + 6)) << 16);
    affX[eid][which] = signExtend28(x);
    affY[eid][which] = signExtend28(y);
    mem.affineDirty[eid][which] = false;
}

void Gpu::renderLine(int line) {
    bool aOnTop = mem.powcnt1 & 0x8000;     // POWCNT1 bit15: 엔진A를 위 화면에
    uint32_t* outA = (aOnTop ? top : bottom) + line * kWidth;
    uint32_t* outB = (aOnTop ? bottom : top) + line * kWidth;
    renderEngine(engine(0), line, outA);
    renderEngine(engine(1), line, outB);
}

void Gpu::renderEngine(const Engine& e, int line, uint32_t* out) {
    for (int w = 0; w < 2; ++w)                             // 프레임 시작이나 새로 쓰인 경우 기준점 다시 읽기
        if (line == 0 || mem.affineDirty[e.id][w]) reloadAffine(e.id, w);

    unsigned mode = (e.dispcnt >> 16) & 3;   // 0=꺼짐, 1=일반 2D, 2=VRAM 직접 표시(엔진A만), 3=메인메모리 표시
    if (mode == 0) { std::fill(out, out + kWidth, 0xFFFFFFFFu); return; }   // 꺼짐 = 흰 화면
    if (mode == 2 && e.id == 0) {
        const auto& bank = mem.vram.bank[(e.dispcnt >> 18) & 3];  // 뱅크 A~D 중 하나를 그대로 표시
        for (int x = 0; x < kWidth; ++x) out[x] = rgb555ToArgb(loadLE<uint16_t>(bank, (line * kWidth + x) * 2));
        return;
    }
    if (mode == 3) { std::fill(out, out + kWidth, 0xFF000000u); return; }   // TODO: 메인 메모리 표시 (DMA 연동)

    // ① 층별로 그리기
    for (int bg = 0; bg < 4; ++bg) std::fill(bgLine[bg], bgLine[bg] + kWidth, 0u);
    bg0Is3d = false;
    unsigned bgMode = e.dispcnt & 7;
    for (int bg = 0; bg < 4; ++bg) {
        if (!(e.dispcnt & (0x100u << bg))) continue;                  // 이 BG가 꺼져 있음
        if (bg == 0 && e.id == 0 && (e.dispcnt & 8)) { draw3d(e, line); continue; }   // BG0 = 3D 화면
        if (bg < 2) { drawTextBg(e, bg, line); continue; }
        // BG2/BG3 종류는 BG 모드에 따라 결정 (text / 확대회전 / 확장)
        static const char kind[8][2] = {   // [모드][BG2, BG3]  t=텍스트 a=확대회전 e=확장 -=없음
            {'t','t'}, {'t','a'}, {'a','a'}, {'t','e'}, {'a','e'}, {'e','e'}, {'-','-'}, {'-','-'}};
        char k = kind[bgMode][bg - 2];
        if (k == 't') drawTextBg(e, bg, line);
        else if (k == 'a') drawAffineBg(e, bg, false);
        else if (k == 'e') drawAffineBg(e, bg, true);
        // TODO: 모드 6 (엔진A 큰 비트맵 BG2)
    }
    // 확대/회전 기준점은 매 줄 PB, PD 만큼 이동 (그리지 않아도 진행)
    for (int w = 0; w < 2; ++w) {
        uint32_t base = w ? 0x30 : 0x20;
        affX[e.id][w] += int16_t(reg(e, base + 2));
        affY[e.id][w] += int16_t(reg(e, base + 6));
    }
    drawSprites(e, line);
    // ②~⑤ 합치기
    compose(e, line, out);
}

// ─────────────── 텍스트 BG: 8×8 타일을 바둑판처럼 배치, 스크롤 가능 ───────────────
void Gpu::drawTextBg(const Engine& e, int bg, int line) {
    uint16_t cnt = reg(e, 0x08 + bg * 2);
    uint32_t hofs = reg(e, 0x10 + bg * 4) & 0x1FF, vofs = reg(e, 0x12 + bg * 4) & 0x1FF;
    uint32_t charBase = ((cnt >> 2) & 15) * 0x4000u + (e.id == 0 ? ((e.dispcnt >> 24) & 7) * 0x10000u : 0);
    uint32_t screenBase = ((cnt >> 8) & 31) * 0x800u + (e.id == 0 ? ((e.dispcnt >> 27) & 7) * 0x10000u : 0);
    unsigned size = cnt >> 14;
    uint32_t w = (size & 1) ? 512 : 256, h = (size & 2) ? 512 : 256;
    bool color256 = cnt & 0x80;
    bool extPal = color256 && (e.dispcnt & (1u << 30));
    int extSlot = (bg < 2 && (cnt & 0x2000)) ? bg + 2 : bg;

    uint32_t sy = (uint32_t(line) + vofs) & (h - 1);
    for (int x = 0; x < kWidth; ++x) {
        uint32_t sx = (uint32_t(x) + hofs) & (w - 1);
        uint32_t block = (sx >> 8) + ((sy >> 8) * (w >> 8));         // 32×32 타일 묶음(2KB) 번호
        uint32_t entryAddr = screenBase + block * 0x800 + ((sy & 255) >> 3) * 64 + ((sx & 255) >> 3) * 2;
        uint16_t entry = Vram::read16(e.bgVram, e.bgPages, entryAddr);
        uint32_t tile = entry & 0x3FF;
        uint32_t px = sx & 7, py = sy & 7;
        if (entry & 0x400) px = 7 - px;                              // 좌우 뒤집기
        if (entry & 0x800) py = 7 - py;                              // 상하 뒤집기
        uint16_t color;
        if (color256) {
            uint8_t idx = Vram::read8(e.bgVram, e.bgPages, charBase + tile * 64 + py * 8 + px);
            if (!idx) continue;                                      // 색 0 = 투명
            color = extPal ? extPalBg(e, extSlot, (entry >> 12) * 256 + idx) : pal(e, idx);
        } else {
            uint8_t b = Vram::read8(e.bgVram, e.bgPages, charBase + tile * 32 + py * 4 + px / 2);
            uint8_t idx = (px & 1) ? b >> 4 : b & 15;
            if (!idx) continue;
            color = pal(e, (entry >> 12) * 16 + idx);
        }
        bgLine[bg][x] = kOpaque | color;
    }
    // TODO: 모자이크(BGCNT bit6)
}

// ─────────────── 3D 화면을 BG0 자리에 (가로 스크롤만 적용) ───────────────
void Gpu::draw3d(const Engine& e, int line) {
    bg0Is3d = true;
    uint32_t hofs = reg(e, 0x10) & 0x1FF;
    for (int x = 0; x < kWidth; ++x) {
        uint32_t sx = (uint32_t(x) + hofs) & 0x1FF;
        bg0Alpha3d[x] = 0;
        if (sx >= 256) continue;
        uint8_t a = mem.gpu3d.alpha(int(sx), line);
        if (!a) continue;
        bg0Alpha3d[x] = a;
        bgLine[0][x] = kOpaque | mem.gpu3d.color(int(sx), line);
    }
}

// ─────────────── 확대/회전 BG, 확장 BG(16비트 맵 / 256색 비트맵 / 직접색 비트맵) ───────────────
void Gpu::drawAffineBg(const Engine& e, int bg, bool extended) {
    int w = bg - 2;
    uint16_t cnt = reg(e, 0x08 + bg * 2);
    uint32_t base = w ? 0x30 : 0x20;
    int32_t pa = int16_t(reg(e, base)), pc = int16_t(reg(e, base + 4));
    int32_t x0 = affX[e.id][w], y0 = affY[e.id][w];
    bool wrap = cnt & 0x2000;
    unsigned sz = cnt >> 14;

    enum { Tiles8, Map16, Bitmap256, BitmapDirect } kind = Tiles8;
    int width, height;
    if (!extended) { width = height = 128 << sz; }
    else if (!(cnt & 0x80)) { kind = Map16; width = height = 128 << sz; }
    else {
        kind = (cnt & 4) ? BitmapDirect : Bitmap256;
        static const int bw[4] = {128, 256, 512, 512}, bh[4] = {128, 256, 256, 512};
        width = bw[sz]; height = bh[sz];
    }
    uint32_t charBase = ((cnt >> 2) & 15) * 0x4000u + (e.id == 0 ? ((e.dispcnt >> 24) & 7) * 0x10000u : 0);
    uint32_t screenBase = ((cnt >> 8) & 31) * 0x800u + (e.id == 0 ? ((e.dispcnt >> 27) & 7) * 0x10000u : 0);
    uint32_t bitmapBase = ((cnt >> 8) & 31) * 0x4000u;
    bool extPal = e.dispcnt & (1u << 30);

    for (int x = 0; x < kWidth; ++x) {
        int32_t tx = (x0 + pa * x) >> 8, ty = (y0 + pc * x) >> 8;   // 화면 좌표 → BG 안의 좌표 (8비트 소수)
        if (wrap && kind <= Map16) { tx &= width - 1; ty &= height - 1; }
        if (tx < 0 || ty < 0 || tx >= width || ty >= height) continue;
        uint16_t color;
        switch (kind) {
        case Tiles8: {
            uint8_t tile = Vram::read8(e.bgVram, e.bgPages, screenBase + (ty >> 3) * (width >> 3) + (tx >> 3));
            uint8_t idx = Vram::read8(e.bgVram, e.bgPages, charBase + tile * 64u + (ty & 7) * 8 + (tx & 7));
            if (!idx) continue;
            color = pal(e, idx);
            break;
        }
        case Map16: {
            uint16_t entry = Vram::read16(e.bgVram, e.bgPages, screenBase + ((ty >> 3) * (width >> 3) + (tx >> 3)) * 2);
            uint32_t px = tx & 7, py = ty & 7;
            if (entry & 0x400) px = 7 - px;
            if (entry & 0x800) py = 7 - py;
            uint8_t idx = Vram::read8(e.bgVram, e.bgPages, charBase + (entry & 0x3FF) * 64u + py * 8 + px);
            if (!idx) continue;
            color = extPal ? extPalBg(e, bg, (entry >> 12) * 256 + idx) : pal(e, idx);
            break;
        }
        case Bitmap256: {
            uint8_t idx = Vram::read8(e.bgVram, e.bgPages, bitmapBase + uint32_t(ty * width + tx));
            if (!idx) continue;
            color = pal(e, idx);
            break;
        }
        default: {
            uint16_t c = Vram::read16(e.bgVram, e.bgPages, bitmapBase + uint32_t(ty * width + tx) * 2);
            if (!(c & 0x8000)) continue;                             // bit15 = 보이는 픽셀
            color = c & 0x7FFF;
            break;
        }
        }
        bgLine[bg][x] = kOpaque | color;
    }
}

// ─────────────── 스프라이트(OBJ): OAM에 적힌 128개 ───────────────
void Gpu::drawSprites(const Engine& e, int line) {
    std::fill(objLine, objLine + kWidth, ObjPixel{0, 4, 0, 0});
    std::fill(objWindow, objWindow + kWidth, false);
    if (!(e.dispcnt & (1u << 12))) return;                           // OBJ 꺼짐

    static const uint8_t sizes[3][4][2] = {                          // [모양][크기] = {폭, 높이}
        {{8, 8}, {16, 16}, {32, 32}, {64, 64}},
        {{16, 8}, {32, 8}, {32, 16}, {64, 32}},
        {{8, 16}, {8, 32}, {16, 32}, {32, 64}}};
    bool map1D = e.dispcnt & (1u << 4);
    uint32_t boundary1D = 32u << ((e.dispcnt >> 20) & 3);
    bool extPal = e.dispcnt & (1u << 31);

    for (int i = 0; i < 128; ++i) {
        uint32_t o = e.oamBase + i * 8;
        uint16_t a0 = loadLE<uint16_t>(mem.oam, o), a1 = loadLE<uint16_t>(mem.oam, o + 2), a2 = loadLE<uint16_t>(mem.oam, o + 4);
        bool affine = a0 & 0x100;
        if (!affine && (a0 & 0x200)) continue;                       // 숨김
        unsigned shape = (a0 >> 14) & 3;
        if (shape == 3) continue;
        unsigned objMode = (a0 >> 10) & 3;
        int w = sizes[shape][a1 >> 14][0], h = sizes[shape][a1 >> 14][1];
        int bw = w, bh = h;
        if (affine && (a0 & 0x200)) { bw *= 2; bh *= 2; }            // 두 배 크기 영역 (회전해도 잘리지 않게)
        int lineY = (line - (a0 & 0xFF)) & 0xFF;
        if (lineY >= bh) continue;
        int ox = a1 & 0x1FF; if (ox >= 256) ox -= 512;
        uint8_t prio = (a2 >> 10) & 3;
        uint32_t tile = a2 & 0x3FF;
        bool color256 = a0 & 0x2000;

        int32_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
        if (affine) {
            uint32_t p = e.oamBase + ((a1 >> 9) & 31) * 32;
            pa = int16_t(loadLE<uint16_t>(mem.oam, p + 6));  pb = int16_t(loadLE<uint16_t>(mem.oam, p + 14));
            pc = int16_t(loadLE<uint16_t>(mem.oam, p + 22)); pd = int16_t(loadLE<uint16_t>(mem.oam, p + 30));
        }

        for (int sx = 0; sx < bw; ++sx) {
            int x = ox + sx;
            if (x < 0 || x >= kWidth) continue;
            int tx, ty;
            if (affine) {
                int dx = sx - bw / 2, dy = lineY - bh / 2;
                tx = ((pa * dx + pb * dy) >> 8) + w / 2;
                ty = ((pc * dx + pd * dy) >> 8) + h / 2;
                if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
            } else {
                tx = (a1 & 0x1000) ? w - 1 - sx : sx;
                ty = (a1 & 0x2000) ? h - 1 - lineY : lineY;
            }

            uint16_t color = 0;
            uint8_t alpha = 0;
            bool opaque = false;
            if (objMode == 3) {                                      // 비트맵 스프라이트 (직접색)
                uint32_t addr;
                if (e.dispcnt & (1u << 6)) addr = tile * (128u << ((e.dispcnt >> 22) & 1)) + uint32_t(ty * w + tx) * 2;
                else if (e.dispcnt & (1u << 5)) addr = (tile & 0x1F) * 0x10 + (tile & ~0x1Fu) * 0x80 + uint32_t(ty * 256 + tx) * 2;
                else addr = (tile & 0x0F) * 0x10 + (tile & ~0x0Fu) * 0x80 + uint32_t(ty * 128 + tx) * 2;
                uint16_t c = Vram::read16(e.objVram, e.objPages, addr);
                alpha = uint8_t(a2 >> 12);
                opaque = (c & 0x8000) && alpha;
                color = c & 0x7FFF;
            } else {
                uint32_t bytesPerTile = color256 ? 64 : 32;
                uint32_t addr;
                if (map1D) addr = tile * boundary1D + uint32_t((ty >> 3) * (w >> 3) + (tx >> 3)) * bytesPerTile;
                else addr = tile * 32 + uint32_t(ty >> 3) * 0x400 + uint32_t(tx >> 3) * bytesPerTile;  // 2D: 한 줄 32타일
                if (color256) {
                    uint8_t idx = Vram::read8(e.objVram, e.objPages, addr + (ty & 7) * 8 + (tx & 7));
                    opaque = idx != 0;
                    color = extPal ? extPalObj(e, (a2 >> 12) * 256u + idx) : pal(e, 0x100 + idx);
                } else {
                    uint8_t b = Vram::read8(e.objVram, e.objPages, addr + (ty & 7) * 4 + (tx & 7) / 2);
                    uint8_t idx = (tx & 1) ? b >> 4 : b & 15;
                    opaque = idx != 0;
                    color = pal(e, 0x100 + (a2 >> 12) * 16u + idx);
                }
            }
            if (!opaque) continue;
            if (objMode == 2) { objWindow[x] = true; continue; }     // 창 모양으로만 쓰는 스프라이트
            if (objLine[x].kind && objLine[x].prio <= prio) continue; // 앞 번호 스프라이트가 이김
            objLine[x] = {color, prio, uint8_t(objMode == 1 ? 2 : objMode == 3 ? 3 : 1), alpha};
        }
    }
    // TODO: 모자이크, 한 줄당 스프라이트 처리 시간 한계
}

// ─────────────── 합치기: 창 → 우선순위 → 효과 → 마스터 밝기 ───────────────
static uint16_t blendAlpha(uint16_t a, uint16_t b, int eva, int evb) {
    int r = std::min(31, ((a & 31) * eva + (b & 31) * evb) / 16);
    int g = std::min(31, (((a >> 5) & 31) * eva + ((b >> 5) & 31) * evb) / 16);
    int bl = std::min(31, (((a >> 10) & 31) * eva + ((b >> 10) & 31) * evb) / 16);
    return uint16_t(r | (g << 5) | (bl << 10));
}
static uint16_t brighten(uint16_t c, int evy) {
    int ch[3] = {c & 31, (c >> 5) & 31, (c >> 10) & 31};
    for (int& v : ch) v += (31 - v) * evy / 16;
    return uint16_t(ch[0] | (ch[1] << 5) | (ch[2] << 10));
}
static uint16_t darken(uint16_t c, int evy) {
    int ch[3] = {c & 31, (c >> 5) & 31, (c >> 10) & 31};
    for (int& v : ch) v -= v * evy / 16;
    return uint16_t(ch[0] | (ch[1] << 5) | (ch[2] << 10));
}

void Gpu::compose(const Engine& e, int line, uint32_t* out) {
    uint16_t bldcnt = reg(e, 0x50), bldalpha = reg(e, 0x52);
    int eva = std::min(16, bldalpha & 31), evb = std::min(16, (bldalpha >> 8) & 31);
    int evy = std::min(16, reg(e, 0x54) & 31);
    unsigned effect = (bldcnt >> 6) & 3;
    uint16_t backdrop = pal(e, 0);
    uint8_t bgPrio[4];
    for (int bg = 0; bg < 4; ++bg) bgPrio[bg] = reg(e, 0x08 + bg * 2) & 3;

    // 창 설정
    bool win0 = e.dispcnt & (1u << 13), win1 = e.dispcnt & (1u << 14), winObj = e.dispcnt & (1u << 15);
    bool anyWin = win0 || win1 || winObj;
    uint16_t winIn = reg(e, 0x48), winOut = reg(e, 0x4A);
    auto inside = [&](int idx, int x) {
        uint16_t hr = reg(e, 0x40 + idx * 2), vr = reg(e, 0x44 + idx * 2);
        int x1 = hr >> 8, x2 = hr & 0xFF, y1 = vr >> 8, y2 = vr & 0xFF;
        bool inX = x1 <= x2 ? (x >= x1 && x < x2) : (x >= x1 || x < x2);   // 끝이 앞보다 작으면 화면 끝을 넘어 감음
        bool inY = y1 <= y2 ? (line >= y1 && line < y2) : (line >= y1 || line < y2);
        return inX && inY;
    };

    uint16_t mb = reg(e, 0x6C);
    unsigned mbMode = (mb >> 14) & 3;
    int mbFactor = std::min(16, mb & 31);

    for (int x = 0; x < kWidth; ++x) {
        uint8_t enable = 0x3F;                                       // bit0-3 BG, bit4 OBJ, bit5 효과
        if (anyWin) {
            if (win0 && inside(0, x)) enable = winIn & 0x3F;
            else if (win1 && inside(1, x)) enable = (winIn >> 8) & 0x3F;
            else if (winObj && objWindow[x]) enable = (winOut >> 8) & 0x3F;
            else enable = winOut & 0x3F;
        }
        // 맨 위 층과 그 다음 층 찾기 (우선순위 숫자가 작을수록 위, 같으면 OBJ > BG0 > BG1 …)
        int layer[2] = {5, 5};
        uint16_t color[2] = {backdrop, backdrop};
        int found = 0;
        for (int p = 0; p < 4 && found < 2; ++p) {
            if ((enable & 0x10) && objLine[x].kind && objLine[x].prio == p) {
                layer[found] = 4; color[found] = objLine[x].color; ++found;
            }
            for (int bg = 0; bg < 4 && found < 2; ++bg) {
                if (!(enable & (1u << bg)) || bgPrio[bg] != p || !(bgLine[bg][x] & kOpaque)) continue;
                layer[found] = bg; color[found] = uint16_t(bgLine[bg][x]); ++found;
            }
        }
        uint16_t c = color[0];
        bool secondIsTarget = bldcnt & (0x100u << layer[1]);
        bool topIsTarget = bldcnt & (1u << layer[0]);
        if (layer[0] == 0 && bg0Is3d && bg0Alpha3d[x] < 31 && secondIsTarget) {
            // 3D 화면의 반투명 픽셀은 아래 층과 자기 투명도로 섞임
            int a = (bg0Alpha3d[x] + 1) / 2;
            c = blendAlpha(c, color[1], a, 16 - a);
        } else if (layer[0] == 4 && objLine[x].kind >= 2 && secondIsTarget) {
            // 반투명/비트맵 스프라이트는 창 설정과 상관없이 항상 섞임
            if (objLine[x].kind == 3) { int a = objLine[x].alpha + 1; c = blendAlpha(c, color[1], a, 16 - a); }
            else c = blendAlpha(c, color[1], eva, evb);
        } else if ((enable & 0x20) && topIsTarget) {
            if (effect == 1 && secondIsTarget) c = blendAlpha(c, color[1], eva, evb);
            else if (effect == 2) c = brighten(c, evy);
            else if (effect == 3) c = darken(c, evy);
        }
        if (mbMode == 1) c = brighten(c, mbFactor);                  // 화면 전체 밝게 (페이드 효과)
        else if (mbMode == 2) c = darken(c, mbFactor);
        out[x] = rgb555ToArgb(c);
    }
}

} // namespace nds
