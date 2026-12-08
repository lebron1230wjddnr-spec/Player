#include "gpu3d.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace nds {

using Matrix = Gpu3d::Matrix;

static Matrix identity() { Matrix m{}; m.m[0] = m.m[5] = m.m[10] = m.m[15] = 4096; return m; }

// 행벡터 방식: 결과 = a × b  (DS는 '새 행렬 × 현재 행렬' 순서로 곱함)
static Matrix mul(const Matrix& a, const Matrix& b) {
    Matrix r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            int64_t sum = 0;
            for (int k = 0; k < 4; ++k) sum += int64_t(a.m[i * 4 + k]) * b.m[k * 4 + j];
            r.m[i * 4 + j] = int32_t(sum >> 12);
        }
    return r;
}

static int32_t sext(uint32_t v, int bits) { return int32_t(v << (32 - bits)) >> (32 - bits); }

void Gpu3d::reset() {
    proj = pos = vec = tex = clip = projStack = texStack = identity();
    for (auto& m : posStack) m = identity();
    for (auto& m : vecStack) m = identity();
    posSp = projSp = 0; stackError = false; clipDirty = true;
    polys.clear(); renderList.clear(); primVerts.clear(); params.clear();
    pendingCount = pendingIndex = 0;
    cur = Vertex{}; cur.r = cur.g = cur.b = 31;
    swapPending = false;
    std::fill(outAlpha.begin(), outAlpha.end(), 0);
}

int Gpu3d::paramCount(uint8_t cmd) {
    switch (cmd) {
    case 0x10: case 0x12: case 0x13: case 0x14: return 1;
    case 0x16: case 0x18: return 16;
    case 0x17: case 0x19: return 12;
    case 0x1A: return 9;
    case 0x1B: case 0x1C: return 3;
    case 0x20: case 0x21: case 0x22: case 0x24: case 0x25: case 0x26: case 0x27: case 0x28:
    case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x40: case 0x50: case 0x60: case 0x72: return 1;
    case 0x23: case 0x71: return 2;
    case 0x34: return 32;
    case 0x70: return 3;
    default: return 0;                                     // 0x00(NOP), 0x11, 0x15, 0x41 등
    }
}

// ─────────────── 명령 입구 ───────────────
// 묶음 명령: 첫 워드에 명령 4개(1바이트씩), 이어지는 워드들이 차례로 매개변수
void Gpu3d::fifoWrite(uint32_t v) {
    if (pendingCount == 0) {
        if (v == 0) return;                                // 빈 묶음 = NOP
        for (int i = 0; i < 4; ++i) pendingCmds[i] = uint8_t(v >> (8 * i));
        pendingCount = 4;
        while (pendingCount > 0 && pendingCmds[pendingCount - 1] == 0) --pendingCount;   // 뒤쪽 빈 칸 무시
        pendingIndex = 0;
        params.clear();
    } else {
        params.push_back(v);
        if (int(params.size()) < paramCount(pendingCmds[pendingIndex])) return;
        execute(pendingCmds[pendingIndex], params.data());
        params.clear();
        ++pendingIndex;
    }
    while (pendingIndex < pendingCount && paramCount(pendingCmds[pendingIndex]) == 0) {
        execute(pendingCmds[pendingIndex], nullptr);
        ++pendingIndex;
    }
    if (pendingIndex >= pendingCount) pendingCount = 0;
}

// 명령별 주소(0x04000440~)에 직접 쓰기: 매개변수가 다 모이면 실행
void Gpu3d::commandWrite(uint8_t cmd, uint32_t v) {
    int n = paramCount(cmd);
    if (n == 0) { execute(cmd, nullptr); return; }
    params.push_back(v);
    if (int(params.size()) < n) return;
    execute(cmd, params.data());
    params.clear();
}

void Gpu3d::multCurrent(const Matrix& m, bool includeVector) {
    switch (mtxMode) {
    case 0: proj = mul(m, proj); break;
    case 1: pos = mul(m, pos); break;
    case 2: pos = mul(m, pos); if (includeVector) vec = mul(m, vec); break;
    default: tex = mul(m, tex); break;
    }
    clipDirty = true;
}

void Gpu3d::updateClip() { if (clipDirty) { clip = mul(pos, proj); clipDirty = false; } }

void Gpu3d::execute(uint8_t cmd, const uint32_t* p) {
    switch (cmd) {
    // ── 행렬 ──
    case 0x10: mtxMode = p[0] & 3; break;
    case 0x11:                                             // PUSH
        if (mtxMode == 0) { if (projSp) stackError = true; projStack = proj; projSp = 1; }
        else if (mtxMode == 3) texStack = tex;
        else { if (posSp >= 31) stackError = true; posStack[posSp & 31] = pos; vecStack[posSp & 31] = vec; posSp = std::min(posSp + 1, 31); }
        break;
    case 0x12:                                             // POP
        if (mtxMode == 0) { if (!projSp) stackError = true; projSp = 0; proj = projStack; }
        else if (mtxMode == 3) tex = texStack;
        else {
            posSp -= sext(p[0], 6);
            if (posSp < 0 || posSp > 30) { stackError = true; posSp = std::clamp(posSp, 0, 30); }
            pos = posStack[posSp]; vec = vecStack[posSp];
        }
        clipDirty = true;
        break;
    case 0x13:                                             // STORE
        if (mtxMode == 0) projStack = proj;
        else if (mtxMode == 3) texStack = tex;
        else { int i = p[0] & 31; if (i == 31) stackError = true; posStack[i] = pos; vecStack[i] = vec; }
        break;
    case 0x14:                                             // RESTORE
        if (mtxMode == 0) proj = projStack;
        else if (mtxMode == 3) tex = texStack;
        else { int i = p[0] & 31; if (i == 31) stackError = true; pos = posStack[i]; vec = vecStack[i]; }
        clipDirty = true;
        break;
    case 0x15: case 0x16: case 0x17: {                     // IDENTITY / LOAD 4x4 / LOAD 4x3
        Matrix m = identity();
        if (cmd == 0x16) for (int i = 0; i < 16; ++i) m.m[i] = int32_t(p[i]);
        if (cmd == 0x17) for (int r = 0; r < 4; ++r) for (int c = 0; c < 3; ++c) m.m[r * 4 + c] = int32_t(p[r * 3 + c]);
        switch (mtxMode) {
        case 0: proj = m; break;
        case 1: pos = m; break;
        case 2: pos = vec = m; break;
        default: tex = m; break;
        }
        clipDirty = true;
        break;
    }
    case 0x18: { Matrix m{}; for (int i = 0; i < 16; ++i) m.m[i] = int32_t(p[i]); multCurrent(m, true); break; }
    case 0x19: { Matrix m = identity(); for (int r = 0; r < 4; ++r) for (int c = 0; c < 3; ++c) m.m[r * 4 + c] = int32_t(p[r * 3 + c]); multCurrent(m, true); break; }
    case 0x1A: { Matrix m = identity(); for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m.m[r * 4 + c] = int32_t(p[r * 3 + c]); multCurrent(m, true); break; }
    case 0x1B: { Matrix m = identity(); m.m[0] = int32_t(p[0]); m.m[5] = int32_t(p[1]); m.m[10] = int32_t(p[2]); multCurrent(m, false); break; } // 크기는 방향 행렬에 영향 없음
    case 0x1C: { Matrix m = identity(); m.m[12] = int32_t(p[0]); m.m[13] = int32_t(p[1]); m.m[14] = int32_t(p[2]); multCurrent(m, true); break; }

    // ── 꼭짓점 속성 ──
    case 0x20:                                             // COLOR (RGB555)
        cur.r = float(p[0] & 31); cur.g = float((p[0] >> 5) & 31); cur.b = float((p[0] >> 10) & 31);
        break;
    case 0x21: applyLight(int16_t(sext(p[0], 10)), int16_t(sext(p[0] >> 10, 10)), int16_t(sext(p[0] >> 20, 10))); break;
    case 0x22: {                                           // TEXCOORD (12.4 고정소수점)
        rawS = int16_t(p[0]); rawT = int16_t(p[0] >> 16);
        if ((texParam >> 30) == 1) {                       // 텍스처 행렬로 변환
            int64_t s = (int64_t(rawS) * tex.m[0] + int64_t(rawT) * tex.m[4] + tex.m[8] + tex.m[12]) >> 12;
            int64_t t = (int64_t(rawS) * tex.m[1] + int64_t(rawT) * tex.m[5] + tex.m[9] + tex.m[13]) >> 12;
            cur.s = float(s) / 16.f; cur.t = float(t) / 16.f;
        } else { cur.s = rawS / 16.f; cur.t = rawT / 16.f; }
        break;
    }
    case 0x23: submitVertex(int16_t(p[0]), int16_t(p[0] >> 16), int16_t(p[1])); break;
    case 0x24: submitVertex(int16_t((p[0] & 0x3FF) << 6), int16_t(((p[0] >> 10) & 0x3FF) << 6), int16_t(((p[0] >> 20) & 0x3FF) << 6)); break;
    case 0x25: submitVertex(int16_t(p[0]), int16_t(p[0] >> 16), lastZ); break;
    case 0x26: submitVertex(int16_t(p[0]), lastY, int16_t(p[0] >> 16)); break;
    case 0x27: submitVertex(lastX, int16_t(p[0]), int16_t(p[0] >> 16)); break;
    case 0x28: submitVertex(int16_t(lastX + sext(p[0], 10)), int16_t(lastY + sext(p[0] >> 10, 10)), int16_t(lastZ + sext(p[0] >> 20, 10))); break;
    case 0x29: polyAttr = p[0]; break;
    case 0x2A: texParam = p[0]; break;
    case 0x2B: palBase = p[0] & 0x1FFF; break;

    // ── 빛 ──
    case 0x30:
        difColor = uint16_t(p[0] & 0x7FFF); ambColor = uint16_t((p[0] >> 16) & 0x7FFF);
        if (p[0] & 0x8000) { cur.r = float(difColor & 31); cur.g = float((difColor >> 5) & 31); cur.b = float((difColor >> 10) & 31); }
        break;
    case 0x31: speColor = uint16_t(p[0] & 0x7FFF); emiColor = uint16_t((p[0] >> 16) & 0x7FFF); useShininess = p[0] & 0x8000; break;
    case 0x32: {                                           // LIGHT_VECTOR: 방향 행렬로 회전해서 저장
        int i = p[0] >> 30;
        float x = sext(p[0], 10) / 512.f, y = sext(p[0] >> 10, 10) / 512.f, z = sext(p[0] >> 20, 10) / 512.f;
        for (int c = 0; c < 3; ++c)
            lightDir[i][c] = (x * vec.m[0 * 4 + c] + y * vec.m[1 * 4 + c] + z * vec.m[2 * 4 + c]) / 4096.f;
        break;
    }
    case 0x33: lightColor[p[0] >> 30] = uint16_t(p[0] & 0x7FFF); break;
    case 0x34: for (int i = 0; i < 32; ++i) for (int b = 0; b < 4; ++b) shininess[i * 4 + b] = uint8_t(p[i] >> (8 * b)); break;

    // ── 도형 ──
    case 0x40: primType = p[0] & 3; primVerts.clear(); stripCount = 0; polyAttrLatched = polyAttr; break;
    case 0x41: break;                                      // END_VTXS: 하는 일 없음
    case 0x50: swapPending = true; swapParam = p[0]; break;
    case 0x60:
        vpX1 = p[0] & 0xFF; vpY1 = (p[0] >> 8) & 0xFF; vpX2 = (p[0] >> 16) & 0xFF; vpY2 = (p[0] >> 24) & 0xFF;
        break;
    case 0x70: break;                                      // BOX_TEST: [단순화] 항상 '보임'
    case 0x71: {                                           // POS_TEST
        updateClip();
        int32_t x = int16_t(p[0]), y = int16_t(p[0] >> 16), z = int16_t(p[1]);
        lastX = int16_t(x); lastY = int16_t(y); lastZ = int16_t(z);
        for (int c = 0; c < 4; ++c)
            posResult[c] = int32_t((int64_t(x) * clip.m[c] + int64_t(y) * clip.m[4 + c] + int64_t(z) * clip.m[8 + c] + int64_t(4096) * clip.m[12 + c]) >> 12);
        break;
    }
    case 0x72: {                                           // VEC_TEST
        int32_t x = sext(p[0], 10) * 8, y = sext(p[0] >> 10, 10) * 8, z = sext(p[0] >> 20, 10) * 8;
        for (int c = 0; c < 3; ++c)
            vecResult[c] = int16_t((int64_t(x) * vec.m[c] + int64_t(y) * vec.m[4 + c] + int64_t(z) * vec.m[8 + c]) >> 12);
        break;
    }
    default: break;
    }
}

// 법선(normal)과 빛 방향으로 꼭짓점 색 계산: 방출 + Σ(빛색 × (확산·반사·주변))
void Gpu3d::applyLight(int16_t nx, int16_t ny, int16_t nz) {
    float n[3];
    for (int c = 0; c < 3; ++c)
        n[c] = (nx / 512.f * vec.m[c] + ny / 512.f * vec.m[4 + c] + nz / 512.f * vec.m[8 + c]) / 4096.f;
    float rgb[3] = {float(emiColor & 31), float((emiColor >> 5) & 31), float((emiColor >> 10) & 31)};
    auto ch = [](uint16_t c, int i) { return float((c >> (5 * i)) & 31); };
    for (int l = 0; l < 4; ++l) {
        if (!(polyAttr & (1u << l))) continue;
        const float* L = lightDir[l];
        float dif = std::max(0.f, -(L[0] * n[0] + L[1] * n[1] + L[2] * n[2]));
        float h[3] = {(L[0]) / 2.f, (L[1]) / 2.f, (L[2] - 1.f) / 2.f};   // 빛과 시선(0,0,-1)의 중간 방향
        float spec = std::max(0.f, -(h[0] * n[0] + h[1] * n[1] + h[2] * n[2]));
        spec = std::min(1.f, spec * spec);
        if (useShininess) spec = shininess[std::min(127, int(spec * 127))] / 255.f;
        for (int i = 0; i < 3; ++i) {
            float lc = ch(lightColor[l], i) / 31.f;
            rgb[i] += lc * (ch(speColor, i) * spec + ch(difColor, i) * dif + ch(ambColor, i));
        }
    }
    cur.r = std::min(31.f, rgb[0]); cur.g = std::min(31.f, rgb[1]); cur.b = std::min(31.f, rgb[2]);
}

// ─────────────── 꼭짓점 → 다각형 ───────────────
void Gpu3d::submitVertex(int16_t x, int16_t y, int16_t z) {
    lastX = x; lastY = y; lastZ = z;
    updateClip();
    Vertex v = cur;
    int64_t c[4];
    for (int i = 0; i < 4; ++i)
        c[i] = (int64_t(x) * clip.m[i] + int64_t(y) * clip.m[4 + i] + int64_t(z) * clip.m[8 + i] + int64_t(4096) * clip.m[12 + i]) >> 12;
    v.x = c[0] / 4096.f; v.y = c[1] / 4096.f; v.z = c[2] / 4096.f; v.w = c[3] / 4096.f;
    primVerts.push_back(v);

    switch (primType) {
    case 0: if (primVerts.size() == 3) { emitPolygon(primVerts.data(), 3); primVerts.clear(); } break;   // 삼각형
    case 1: if (primVerts.size() == 4) { emitPolygon(primVerts.data(), 4); primVerts.clear(); } break;   // 사각형
    case 2:                                                                                               // 삼각형 띠
        if (primVerts.size() == 3) {
            Vertex t[3] = {primVerts[0], primVerts[1], primVerts[2]};
            if (stripCount & 1) std::swap(t[0], t[1]);    // 띠는 방향이 번갈아 뒤집힘 → 바로잡기
            emitPolygon(t, 3);
            ++stripCount;
            primVerts.erase(primVerts.begin());
        }
        break;
    default:                                                                                              // 사각형 띠
        if (primVerts.size() == 4) {
            Vertex q[4] = {primVerts[0], primVerts[1], primVerts[3], primVerts[2]};
            emitPolygon(q, 4);
            primVerts.erase(primVerts.begin(), primVerts.begin() + 2);
        }
        break;
    }
}


void Gpu3d::emitPolygon(const Vertex* in, int n) {
    if (polys.size() >= 2048) return;                     // DS 다각형 한도
    // 1) 잘라내기: 화면 밖(-w ≤ x,y,z ≤ w 밖)으로 나간 부분을 평면마다 잘라냄 (Sutherland–Hodgman)
    Vertex a[10], b[10];
    int count = n;
    for (int i = 0; i < n; ++i) a[i] = in[i];
    for (int plane = 0; plane < 6 && count >= 3; ++plane) {
        int axis = plane / 2;
        float sign = (plane & 1) ? -1.f : 1.f;
        auto dist = [&](const Vertex& v) { float comp = axis == 0 ? v.x : axis == 1 ? v.y : v.z; return v.w - sign * comp; };
        int out = 0;
        for (int i = 0; i < count && out < 10; ++i) {
            const Vertex& p = a[i];
            const Vertex& q = a[(i + 1) % count];
            float dp = dist(p), dq = dist(q);
            if (dp >= 0) b[out++] = p;
            if ((dp >= 0) != (dq >= 0) && out < 10) {
                float t = dp / (dp - dq);
                Vertex m;
                m.x = p.x + (q.x - p.x) * t; m.y = p.y + (q.y - p.y) * t; m.z = p.z + (q.z - p.z) * t; m.w = p.w + (q.w - p.w) * t;
                m.r = p.r + (q.r - p.r) * t; m.g = p.g + (q.g - p.g) * t; m.b = p.b + (q.b - p.b) * t;
                m.s = p.s + (q.s - p.s) * t; m.t = p.t + (q.t - p.t) * t;
                b[out++] = m;
            }
        }
        count = out;
        std::copy(b, b + count, a);
    }
    if (count < 3) return;

    // 2) 화면 좌표로 변환 (DS 뷰포트는 아래쪽이 y1)
    Polygon poly;
    poly.n = count;
    float vw = float(vpX2 - vpX1 + 1), vh = float(vpY2 - vpY1 + 1);
    for (int i = 0; i < count; ++i) {
        Vertex v = a[i];
        if (v.w <= 0) return;
        v.sx = (v.x / v.w + 1.f) * vw / 2.f + vpX1;
        v.sy = 192.f - ((v.y / v.w + 1.f) * vh / 2.f + vpY1);
        v.sz = v.z / v.w;
        poly.v[i] = v;
    }
    // 3) 앞/뒷면 판단 후 버리기 [추측: 화면 기준 반시계(y 위쪽)가 앞면]
    float area = 0;
    for (int i = 0; i < count; ++i) {
        const Vertex& p = poly.v[i]; const Vertex& q = poly.v[(i + 1) % count];
        area += p.sx * q.sy - q.sx * p.sy;
    }
    if (area == 0) return;
    bool front = area < 0;
    if (front && !(polyAttrLatched & 0x80)) return;
    if (!front && !(polyAttrLatched & 0x40)) return;

    poly.attr = polyAttrLatched;
    poly.texParam = texParam;
    poly.palBase = palBase;
    unsigned alpha = (poly.attr >> 16) & 31;
    unsigned fmt = (texParam >> 26) & 7;
    poly.translucent = (alpha > 0 && alpha < 31) || fmt == 1 || fmt == 6;
    polys.push_back(poly);
}

// ─────────────── 렌더링 ───────────────
void Gpu3d::vblank() {
    if (!swapPending) return;
    renderList.swap(polys);
    polys.clear();
    swapPending = false;
    render();
}

bool Gpu3d::fifoIrqWanted() const { return gxstatIrqMode != 0; }  // FIFO는 늘 비어 있음 → 1(반 이하), 2(빔) 모두 해당

uint16_t Gpu3d::texPalette(uint32_t addr) const {
    uint8_t* p = vram->texPal[(addr / 0x4000) % 6];
    if (!p) return 0;
    uint32_t o = addr % 0x4000;
    return uint16_t((p[o] | (p[o + 1] << 8)) & 0x7FFF);
}

void Gpu3d::render() {
    // 화면 비우기: CLEAR_COLOR / CLEAR_DEPTH
    uint32_t clearZ = uint32_t(clearDepth) * 0x200 + ((clearDepth + 1) / 0x8000) * 0x1FF;
    std::fill(outColor.begin(), outColor.end(), clearColor);
    std::fill(outAlpha.begin(), outAlpha.end(), clearAlpha);
    std::fill(depth.begin(), depth.end(), clearZ);
    bool wbuf = swapParam & 2;
    for (auto& p : renderList) p.wBuffer = wbuf;
    // 불투명 먼저, 반투명은 나중에 (뒤에 있는 것이 먼저 그려져 있어야 섞을 수 있음)
    for (const auto& p : renderList) if (!p.translucent) drawPolygon(p);
    for (const auto& p : renderList) if (p.translucent) drawPolygon(p);
    // TODO: 테두리 표시(edge marking), 안개(fog), 안티에일리어싱, 뒷면 비트맵(clear image)
}

bool Gpu3d::sampleTexture(const Polygon& p, float s, float t, uint16_t& color, uint8_t& alpha) const {
    uint32_t tp = p.texParam;
    unsigned fmt = (tp >> 26) & 7;
    int w = 8 << ((tp >> 20) & 7), h = 8 << ((tp >> 23) & 7);
    int si = int(std::floor(s)), ti = int(std::floor(t));
    auto wrap = [](int v, int size, bool repeat, bool flip) {
        if (!repeat) return std::clamp(v, 0, size - 1);
        if (flip) { int m = ((v % (2 * size)) + 2 * size) % (2 * size); return m < size ? m : 2 * size - 1 - m; }
        return ((v % size) + size) % size;
    };
    si = wrap(si, w, tp & (1u << 16), tp & (1u << 18));
    ti = wrap(ti, h, tp & (1u << 17), tp & (1u << 19));
    uint32_t base = (tp & 0xFFFF) * 8;
    uint32_t pal = p.palBase * 16;
    bool zeroClear = tp & (1u << 29);
    uint32_t texel = uint32_t(ti * w + si);
    alpha = 31;
    switch (fmt) {
    case 1: {                                              // A3I5: 투명도 3비트 + 색 5비트
        uint8_t b = texByte(base + texel);
        color = texPalette(pal + (b & 31) * 2);
        unsigned a3 = b >> 5; alpha = uint8_t(a3 * 4 + a3 / 2);
        return true;
    }
    case 2: {                                              // 4색
        uint8_t idx = (texByte(base + texel / 4) >> ((texel & 3) * 2)) & 3;
        if (zeroClear && !idx) return false;
        color = texPalette(p.palBase * 8 + idx * 2);
        return true;
    }
    case 3: {                                              // 16색
        uint8_t idx = (texByte(base + texel / 2) >> ((texel & 1) * 4)) & 15;
        if (zeroClear && !idx) return false;
        color = texPalette(pal + idx * 2);
        return true;
    }
    case 4: {                                              // 256색
        uint8_t idx = texByte(base + texel);
        if (zeroClear && !idx) return false;
        color = texPalette(pal + idx * 2);
        return true;
    }
    case 5: {                                              // 4×4 압축: 블록마다 색 4개 중 하나(2비트)
        uint32_t blockAddr = base + uint32_t((ti / 4) * (w / 4) + si / 4) * 4;
        unsigned code = (texByte(blockAddr + (ti & 3)) >> ((si & 3) * 2)) & 3;
        uint32_t slot = (blockAddr >> 17) & 3;
        uint32_t idxAddr = 0x20000 + ((blockAddr & 0x1FFFF) >> 1) + (slot == 2 ? 0x10000 : 0);
        uint16_t info = uint16_t(texByte(idxAddr) | (texByte(idxAddr + 1) << 8));
        uint32_t pa = pal + (info & 0x3FFF) * 4;
        unsigned mode = info >> 14;
        auto c = [&](int i) { return texPalette(pa + i * 2); };
        auto mix = [](uint16_t x, uint16_t y, int wx, int wy, int div) {
            int r = ((x & 31) * wx + (y & 31) * wy) / div, g = (((x >> 5) & 31) * wx + ((y >> 5) & 31) * wy) / div,
                b = (((x >> 10) & 31) * wx + ((y >> 10) & 31) * wy) / div;
            return uint16_t(r | (g << 5) | (b << 10));
        };
        if (code < 2) { color = c(code); return true; }
        switch (mode) {
        case 0: if (code == 3) return false; color = c(2); return true;
        case 1: if (code == 3) return false; color = mix(c(0), c(1), 1, 1, 2); return true;
        case 2: color = c(code); return true;
        default: color = code == 2 ? mix(c(0), c(1), 5, 3, 8) : mix(c(0), c(1), 3, 5, 8); return true;
        }
    }
    case 6: {                                              // A5I3: 투명도 5비트 + 색 3비트
        uint8_t b = texByte(base + texel);
        color = texPalette(pal + (b & 7) * 2);
        alpha = b >> 3;
        return true;
    }
    case 7: {                                              // 직접색
        uint16_t c = uint16_t(texByte(base + texel * 2) | (texByte(base + texel * 2 + 1) << 8));
        if (!(c & 0x8000)) return false;
        color = c & 0x7FFF;
        return true;
    }
    default: return false;
    }
}

void Gpu3d::drawPolygon(const Polygon& p) {
    unsigned polyAlpha = (p.attr >> 16) & 31;
    unsigned mode = (p.attr >> 4) & 3;
    if (polyAlpha == 0) return;                            // TODO: 투명도 0 = 선(와이어프레임)으로 그리기
    if (mode == 3) return;                                 // TODO: 그림자 다각형
    bool texOn = (disp3dCnt & 1) && ((p.texParam >> 26) & 7) != 0;
    bool blendOn = disp3dCnt & 8;
    bool alphaTest = disp3dCnt & 4;
    bool depthEqual = p.attr & (1u << 14);
    bool writeDepthTranslucent = p.attr & (1u << 11);

    for (int k = 1; k + 1 < p.n; ++k) {                    // 부채꼴로 삼각형 나누기
        const Vertex* v[3] = {&p.v[0], &p.v[k], &p.v[k + 1]};
        float area = (v[1]->sx - v[0]->sx) * (v[2]->sy - v[0]->sy) - (v[2]->sx - v[0]->sx) * (v[1]->sy - v[0]->sy);
        if (area == 0) continue;
        int minX = std::max(0, int(std::floor(std::min({v[0]->sx, v[1]->sx, v[2]->sx}))));
        int maxX = std::min(255, int(std::ceil(std::max({v[0]->sx, v[1]->sx, v[2]->sx}))));
        int minY = std::max(0, int(std::floor(std::min({v[0]->sy, v[1]->sy, v[2]->sy}))));
        int maxY = std::min(191, int(std::ceil(std::max({v[0]->sy, v[1]->sy, v[2]->sy}))));
        float invW[3] = {1.f / v[0]->w, 1.f / v[1]->w, 1.f / v[2]->w};
        for (int y = minY; y <= maxY; ++y)
            for (int x = minX; x <= maxX; ++x) {
                float px = x + 0.5f, py = y + 0.5f;
                // 무게중심 좌표: 이 픽셀이 세 꼭짓점에 각각 얼마나 가까운지
                float w0 = ((v[1]->sx - px) * (v[2]->sy - py) - (v[2]->sx - px) * (v[1]->sy - py)) / area;
                float w1 = ((v[2]->sx - px) * (v[0]->sy - py) - (v[0]->sx - px) * (v[2]->sy - py)) / area;
                float w2 = 1.f - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                // 원근 보정: 1/w 로 나눈 값을 보간한 뒤 다시 곱함 (멀리 있는 부분의 텍스처가 휘지 않게)
                float iw = w0 * invW[0] + w1 * invW[1] + w2 * invW[2];
                auto interp = [&](float a, float b, float c) { return (w0 * a * invW[0] + w1 * b * invW[1] + w2 * c * invW[2]) / iw; };
                uint32_t z;
                if (p.wBuffer) z = uint32_t(std::clamp(1.f / iw * 4096.f, 0.f, 16777215.f));
                else z = uint32_t(std::clamp((w0 * v[0]->sz + w1 * v[1]->sz + w2 * v[2]->sz) * 0.5f + 0.5f, 0.f, 1.f) * 16777215.f);
                int idx = y * 256 + x;
                if (depthEqual ? (std::abs(int64_t(z) - int64_t(depth[idx])) > 0x200) : (z >= depth[idx])) continue;

                float vr = interp(v[0]->r, v[1]->r, v[2]->r), vg = interp(v[0]->g, v[1]->g, v[2]->g), vb = interp(v[0]->b, v[1]->b, v[2]->b);
                float r = vr, g = vg, b = vb, a = float(polyAlpha);
                if (texOn) {
                    uint16_t tc; uint8_t ta;
                    if (!sampleTexture(p, interp(v[0]->s, v[1]->s, v[2]->s), interp(v[0]->t, v[1]->t, v[2]->t), tc, ta)) continue;
                    float tr = float(tc & 31), tg = float((tc >> 5) & 31), tb = float((tc >> 10) & 31);
                    if (mode == 1) {                       // 데칼: 텍스처를 꼭짓점 색 위에 붙임
                        float k2 = ta / 31.f;
                        r = tr * k2 + vr * (1 - k2); g = tg * k2 + vg * (1 - k2); b = tb * k2 + vb * (1 - k2);
                    } else {                               // 곱하기(기본)
                        r = tr * vr / 31.f; g = tg * vg / 31.f; b = tb * vb / 31.f;
                        a = a * ta / 31.f;
                    }
                }
                if (mode == 2) {                           // 툰/하이라이트: 빨강 값으로 표에서 색을 고름
                    uint16_t tc = toonTable[std::clamp(int(vr), 0, 31)];
                    float tr = float(tc & 31), tg = float((tc >> 5) & 31), tb = float((tc >> 10) & 31);
                    if (disp3dCnt & 2) { r = std::min(31.f, r + tr); g = std::min(31.f, g + tg); b = std::min(31.f, b + tb); }
                    else if (!texOn) { r = tr; g = tg; b = tb; }
                    else { r = r * tr / 31.f; g = g * tg / 31.f; b = b * tb / 31.f; }
                }
                uint8_t ai = uint8_t(std::clamp(a, 0.f, 31.f) + 0.5f);
                if (ai == 0) continue;
                if (alphaTest && ai <= alphaTestRef) continue;
                if (blendOn && ai < 31 && outAlpha[idx] > 0) {   // 뒤에 있는 색과 섞기
                    float k2 = ai / 31.f;
                    uint16_t d = outColor[idx];
                    r = r * k2 + float(d & 31) * (1 - k2); g = g * k2 + float((d >> 5) & 31) * (1 - k2); b = b * k2 + float((d >> 10) & 31) * (1 - k2);
                    ai = std::max(ai, outAlpha[idx]);
                }
                outColor[idx] = uint16_t(int(std::clamp(r, 0.f, 31.f)) | (int(std::clamp(g, 0.f, 31.f)) << 5) | (int(std::clamp(b, 0.f, 31.f)) << 10));
                outAlpha[idx] = ai;
                if (!p.translucent || writeDepthTranslucent) depth[idx] = z;
            }
    }
}

// ─────────────── 레지스터 ───────────────
uint32_t Gpu3d::read(uint32_t a) {
    if (a == 0x04000320) return 46;                        // RDLINES_COUNT
    if (a == 0x04000600) {                                 // GXSTAT
        return 0x2u                                        // BOX_TEST 결과: 보임
             | (uint32_t(posSp & 31) << 8) | (uint32_t(projSp) << 13) | (stackError ? 1u << 14 : 0)
             | (1u << 25) | (1u << 26)                     // FIFO: 반 이하, 비어 있음 (명령은 즉시 처리)
             | (swapPending ? 1u << 27 : 0)                // 교체 대기 중 = 바쁨
             | (gxstatIrqMode << 30);
    }
    if (a == 0x04000604) return uint32_t(polys.size()) | (uint32_t(std::min<size_t>(polys.size() * 3, 6144)) << 16);
    if (a >= 0x04000620 && a < 0x04000630) return uint32_t(posResult[(a - 0x04000620) / 4]);
    if (a >= 0x04000630 && a < 0x04000636) {
        int i = int(a - 0x04000630) / 2;
        return uint16_t(vecResult[i]) | (i < 2 ? uint32_t(uint16_t(vecResult[i + 1])) << 16 : 0);
    }
    if (a >= 0x04000640 && a < 0x04000680) { updateClip(); return uint32_t(clip.m[(a - 0x04000640) / 4]); }
    if (a >= 0x04000680 && a < 0x040006A4) {
        int i = int(a - 0x04000680) / 4;
        return uint32_t(vec.m[(i / 3) * 4 + (i % 3)]);
    }
    return 0;
}

void Gpu3d::write(uint32_t a, uint32_t v, uint32_t mask) {
    if (a >= 0x04000400 && a < 0x04000440) { fifoWrite(v); return; }
    if (a >= 0x04000440 && a < 0x04000600) { commandWrite(uint8_t((a - 0x04000400) >> 2), v); return; }
    switch (a) {
    case 0x04000340: alphaTestRef = uint8_t(v & 31); return;
    case 0x04000350:
        if (mask & 0xFFFF) clearColor = uint16_t(v & 0x7FFF);
        if (mask & 0xFF0000) clearAlpha = uint8_t((v >> 16) & 31);
        if (mask & 0xFF000000) clearPolyId = uint8_t((v >> 24) & 63);
        return;
    case 0x04000354: if (mask & 0xFFFF) clearDepth = uint16_t(v & 0x7FFF); return;
    case 0x04000600:
        if (mask & 0xFF00 && (v & 0x8000)) { stackError = false; projSp = 0; }
        if (mask & 0xFF000000) gxstatIrqMode = (v >> 30) & 3;
        return;
    }
    if (a >= 0x04000380 && a < 0x040003C0) {               // 툰 테이블 32색
        int i = int(a - 0x04000380) / 2;
        if (mask & 0xFFFF) toonTable[i] = uint16_t(v & 0x7FFF);
        if (mask & 0xFFFF0000) toonTable[i + 1] = uint16_t((v >> 16) & 0x7FFF);
    }
    // TODO: 테두리 색, 안개 색/표, 1점 깊이
}

} // namespace nds
