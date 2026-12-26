// 色彩转换的实现。整数近似，系数是标准里的那几个各放大 256 倍（BT.601 和 BT.709 各一套），
// 见下面的 Coef。SSE2 一次处理 8 个像素，每行末尾不足 8 个的部分用同样的算式逐个算，两处必须逐字节一致
//（用例 yuv_sse2_matches_the_plain_implementation 守着）。x64 一定有 SSE2，不用查 CPU。
#include "yuv.h"

#include <emmintrin.h>
#include <string.h>

namespace yuv {
namespace {

// 正向（RGB → YUV，R、G、B 是 0–255）：
//   Y = ((yr·R + yg·G + yb·B + 128) >> 8) + 16                     luma 的系数放大了 256 倍
//   U = ((((cbr·ΣR + cbg·ΣG + cbb·ΣB) >> 2) + 256) >> 9) + 128       Σ 是 2×2 四个像素的和，>> 2 相当于取平均；
//   V 同 U，用 cr* 那一组                                             色度的系数放大了 512 倍
// 反向（YUV → RGB）：C = Y − 16、D = U − 128、E = V − 128，
//   R = (ir·C + ire·E + 128) >> 8
//   G = (ir·C + igd·D + ige·E + 128) >> 8
//   B = (ir·C + ib·D + 128) >> 8
// 负数右移是向下取整（MSVC 的 >> 对有符号数是算术移位）。
//
// 系数取整时有一条硬规矩：每一组 luma 系数之和是 220（白色正好是 235），每一组色度系数之和是 0（灰色的
// U、V 正好是 128）。差 1 都不行：BT.709 的 Cb 按 256 倍取整是 −26、−87、112，和是 −1，白色转出去 U 成了 127，
// 转回来蓝色通道掉 2 级，整个白底发黄。色度用 512 倍就是为了有余地把和凑成 0。
struct Coef {
    short yr, yg, yb;
    short cbr, cbg, cbb;
    short crr, crg, crb;
    short ir, ire, igd, ige, ib;
};

const Coef k601 = {66, 129, 25, -76, -148, 224, 224, -188, -36, 298, 409, -100, -208, 516};
const Coef k709 = {47, 157, 16, -52, -173, 225, 225, -204, -21, 298, 459, -55, -136, 541};

const Coef& coef(Matrix matrix) { return matrix == Matrix::Bt709 ? k709 : k601; }

inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

// 尺寸合法（都是偶数、不是 0）才往下走
bool validSize(int width, int height) {
    return width > 0 && height > 0 && (width & 1) == 0 && (height & 1) == 0 && width <= 0x7fff && height <= 0x7fff;
}

// ---- 正向：逐个算的那一份（每行末尾不足 8 个像素时用） ----

// 一个 2×2 的块：r0、r1 是上下两行的起点，四个 Y 写进 y0、y1，一对 U、V 写进 uv[x]、uv[x + 1]
void block(const unsigned char* r0, const unsigned char* r1, int x, unsigned char* y0, unsigned char* y1,
           unsigned char* uv, const Coef& c) {
    int sr = 0, sg = 0, sb = 0;
    for (int dy = 0; dy < 2; ++dy) {
        const unsigned char* p = dy ? r1 : r0;
        unsigned char* yrow = dy ? y1 : y0;
        for (int dx = 0; dx < 2; ++dx) {
            const unsigned char* q = p + (size_t)(x + dx) * 4;
            const int b = q[0], g = q[1], r = q[2];
            sr += r;
            sg += g;
            sb += b;
            yrow[x + dx] = (unsigned char)clamp255(((c.yr * r + c.yg * g + c.yb * b + 128) >> 8) + 16);
        }
    }
    int s = c.cbr * sr + c.cbg * sg + c.cbb * sb;
    uv[x] = (unsigned char)clamp255((((s >> 2) + 256) >> 9) + 128);
    s = c.crr * sr + c.crg * sg + c.crb * sb;
    uv[x + 1] = (unsigned char)clamp255((((s >> 2) + 256) >> 9) + 128);
}

// ---- 正向：SSE2 ----

// load8 给出的顺序是 0 4 2 6 1 5 3 7（拆通道时交错的副产物），这里还原成 0…7
inline __m128i natural(__m128i v) {
    const __m128i hi = _mm_unpackhi_epi64(v, v);
    const __m128i lo16 = _mm_unpacklo_epi16(v, hi);      // p0 p1 p4 p5 | p2 p3 p6 p7
    const __m128i odd = _mm_unpackhi_epi64(lo16, lo16);  // p2 p3 p6 p7 | …
    return _mm_unpacklo_epi32(lo16, odd);                // p0 p1 p2 p3 p4 p5 p6 p7
}

// 读 8 个 BGRX 像素（32 个字节），拆成三组 16 位的 B、G、R，顺序 0 4 2 6 1 5 3 7
void load8(const unsigned char* p, __m128i* B, __m128i* G, __m128i* R) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i a = _mm_loadu_si128((const __m128i*)p);
    const __m128i b = _mm_loadu_si128((const __m128i*)(p + 16));
    const __m128i al = _mm_unpacklo_epi8(a, zero);  // B0 G0 R0 X0 B1 G1 R1 X1
    const __m128i ah = _mm_unpackhi_epi8(a, zero);  // B2 G2 R2 X2 B3 G3 R3 X3
    const __m128i bl = _mm_unpacklo_epi8(b, zero);
    const __m128i bh = _mm_unpackhi_epi8(b, zero);
    const __m128i lo = _mm_unpacklo_epi16(al, bl);   // B0 B4 G0 G4 R0 R4 X0 X4
    const __m128i lo2 = _mm_unpacklo_epi16(ah, bh);  // B2 B6 G2 G6 R2 R6 X2 X6
    const __m128i hi = _mm_unpackhi_epi16(al, bl);   // B1 B5 G1 G5 R1 R5 X1 X5
    const __m128i hi2 = _mm_unpackhi_epi16(ah, bh);  // B3 B7 G3 G7 R3 R7 X3 X7
    const __m128i bgLo = _mm_unpacklo_epi32(lo, lo2);   // B0 B4 B2 B6 G0 G4 G2 G6
    const __m128i bgHi = _mm_unpacklo_epi32(hi, hi2);   // B1 B5 B3 B7 G1 G5 G3 G7
    *B = _mm_unpacklo_epi64(bgLo, bgHi);
    *G = _mm_unpackhi_epi64(bgLo, bgHi);
    const __m128i rxLo = _mm_unpackhi_epi32(lo, lo2);
    const __m128i rxHi = _mm_unpackhi_epi32(hi, hi2);
    *R = _mm_unpacklo_epi64(rxLo, rxHi);
}

// 一行的 8 个像素的亮度。返回的还是 load8 的交错顺序（0 4 2 6 1 5 3 7），由调用方用 natural() 还原成
// 自然顺序再写进输出的平面（直接写出去的话，每 8 个像素里的次序就乱了）
inline __m128i luma(const __m128i& B, const __m128i& G, const __m128i& R, const __m128i& yr, const __m128i& yg,
                    const __m128i& yb) {
    const __m128i sum = _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(R, yr), _mm_mullo_epi16(G, yg)),
                                      _mm_add_epi16(_mm_mullo_epi16(B, yb), _mm_set1_epi16(128)));
    return _mm_add_epi16(_mm_srli_epi16(sum, 8), _mm_set1_epi16(16));
}

// 2×2 四个像素的和算色度：Rs、Gs、Bs 已经是上下两行的和（自然顺序），这里再把相邻的两个像素并起来，
// 正好是一个 2×2 的和。pmaddwd 把相邻两个 16 位相乘再相加，所以系数是「同一个值重复 8 次」的 16 位向量；
// 得到的 4 个 32 位依次是像素对 (0,1) (2,3) (4,5) (6,7) 的色度（放大了 512 倍，还没取整）
inline __m128i chroma(const __m128i& Rs, const __m128i& Gs, const __m128i& Bs, const __m128i& cr,
                      const __m128i& cg, const __m128i& cb) {
    const __m128i s = _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(Rs, cr), _mm_madd_epi16(Gs, cg)),
                                    _mm_madd_epi16(Bs, cb));
    const __m128i rounded = _mm_add_epi32(_mm_srai_epi32(s, 2), _mm_set1_epi32(256));
    return _mm_add_epi32(_mm_srai_epi32(rounded, 9), _mm_set1_epi32(128));
}

// ---- 反向：逐个算的那一份 ----

void pixelToBgrx(int Y, int U, int V, unsigned char* out, const Coef& c) {
    const int C = Y - 16, D = U - 128, E = V - 128;
    out[2] = (unsigned char)clamp255((c.ir * C + c.ire * E + 128) >> 8);
    out[1] = (unsigned char)clamp255((c.ir * C + c.igd * D + c.ige * E + 128) >> 8);
    out[0] = (unsigned char)clamp255((c.ir * C + c.ib * D + 128) >> 8);
    out[3] = 255;
}

// ---- 反向：SSE2（NV12 和 I420 共用） ----

struct InvK {
    __m128i zero, c16, d128, x255, r128, kce, kcdG, kceG, kcdB;
};

InvK makeInvK(const Coef& c) {
    InvK k;
    k.zero = _mm_setzero_si128();
    k.c16 = _mm_set1_epi16(16);
    k.d128 = _mm_set1_epi16(128);
    k.x255 = _mm_set1_epi16(255);
    k.r128 = _mm_set1_epi32(128);
    // pmaddwd 把相邻两个 16 位（一个像素、一个色差）相乘再相加，所以系数按 16 位交错着排
    const short ir = c.ir, ire = c.ire, igd = c.igd, ige = c.ige, ib = c.ib;
    k.kce = _mm_setr_epi16(ir, ire, ir, ire, ir, ire, ir, ire);
    k.kcdG = _mm_setr_epi16(ir, igd, ir, igd, ir, igd, ir, igd);
    k.kceG = _mm_setr_epi16(0, ige, 0, ige, 0, ige, 0, ige);
    k.kcdB = _mm_setr_epi16(ir, ib, ir, ib, ir, ib, ir, ib);
    return k;
}

// cc = Y − 16（8 个像素，自然顺序），d = U − 128、e = V − 128（每个重复两次：u0 u0 u1 u1 …）。写 32 个字节
void inv8(const InvK& k, const __m128i& cc, const __m128i& d, const __m128i& e, unsigned char* out) {
    const __m128i cdLo = _mm_unpacklo_epi16(cc, d), cdHi = _mm_unpackhi_epi16(cc, d);
    const __m128i ceLo = _mm_unpacklo_epi16(cc, e), ceHi = _mm_unpackhi_epi16(cc, e);
    const __m128i rLo = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(ceLo, k.kce), k.r128), 8);
    const __m128i rHi = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(ceHi, k.kce), k.r128), 8);
    const __m128i gLo = _mm_srai_epi32(
        _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(cdLo, k.kcdG), _mm_madd_epi16(ceLo, k.kceG)), k.r128), 8);
    const __m128i gHi = _mm_srai_epi32(
        _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(cdHi, k.kcdG), _mm_madd_epi16(ceHi, k.kceG)), k.r128), 8);
    const __m128i bLo = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(cdLo, k.kcdB), k.r128), 8);
    const __m128i bHi = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(cdHi, k.kcdB), k.r128), 8);
    const __m128i b16 = _mm_packs_epi32(bLo, bHi), g16 = _mm_packs_epi32(gLo, gHi);
    const __m128i r16 = _mm_packs_epi32(rLo, rHi);
    const __m128i t0 = _mm_unpacklo_epi16(b16, g16), t1 = _mm_unpackhi_epi16(b16, g16);
    const __m128i u0 = _mm_unpacklo_epi16(r16, k.x255), u1 = _mm_unpackhi_epi16(r16, k.x255);
    const __m128i v0 = _mm_unpacklo_epi32(t0, u0), v1 = _mm_unpackhi_epi32(t0, u0);
    const __m128i v2 = _mm_unpacklo_epi32(t1, u1), v3 = _mm_unpackhi_epi32(t1, u1);
    _mm_storeu_si128((__m128i*)out, _mm_packus_epi16(v0, v1));
    _mm_storeu_si128((__m128i*)(out + 16), _mm_packus_epi16(v2, v3));
}

inline __m128i load4(const unsigned char* p) {
    unsigned v = 0;
    memcpy(&v, p, 4);
    return _mm_cvtsi32_si128((int)v);
}

// ---- 三个入口共用的循环 ----

void bgrxToNv12Impl(const unsigned char* bgrx, int bstride, unsigned char* yPlane, int ystride,
                    unsigned char* uvPlane, int uvstride, int w, int h, const Coef& c) {
    const __m128i yr = _mm_set1_epi16(c.yr), yg = _mm_set1_epi16(c.yg), yb = _mm_set1_epi16(c.yb);
    const __m128i cbr = _mm_set1_epi16(c.cbr), cbg = _mm_set1_epi16(c.cbg), cbb = _mm_set1_epi16(c.cbb);
    const __m128i crr = _mm_set1_epi16(c.crr), crg = _mm_set1_epi16(c.crg), crb = _mm_set1_epi16(c.crb);
    for (int y = 0; y < h; y += 2) {
        const unsigned char* r0 = bgrx + (size_t)y * bstride;
        const unsigned char* r1 = r0 + bstride;
        unsigned char* y0 = yPlane + (size_t)y * ystride;
        unsigned char* y1 = y0 + ystride;
        unsigned char* uv = uvPlane + (size_t)(y / 2) * uvstride;
        int x = 0;
        for (; x + 8 <= w; x += 8) {
            __m128i B0, G0, R0, B1, G1, R1;
            load8(r0 + (size_t)x * 4, &B0, &G0, &R0);
            load8(r1 + (size_t)x * 4, &B1, &G1, &R1);
            const __m128i yRow0 = natural(luma(B0, G0, R0, yr, yg, yb));
            const __m128i yRow1 = natural(luma(B1, G1, R1, yr, yg, yb));
            _mm_storel_epi64((__m128i*)(y0 + x), _mm_packus_epi16(yRow0, yRow0));
            _mm_storel_epi64((__m128i*)(y1 + x), _mm_packus_epi16(yRow1, yRow1));
            const __m128i Bs = natural(_mm_add_epi16(B0, B1));
            const __m128i Gs = natural(_mm_add_epi16(G0, G1));
            const __m128i Rs = natural(_mm_add_epi16(R0, R1));
            const __m128i u = chroma(Rs, Gs, Bs, cbr, cbg, cbb);
            const __m128i v = chroma(Rs, Gs, Bs, crr, crg, crb);
            // 两个 32 位的向量各只有低半部分有用（8 个像素 → 4 个色度）。先把 32 位压成 16 位、再带饱和地压成 8 位，
            // 然后 u、v 交错
            const __m128i u8 = _mm_packus_epi16(_mm_packs_epi32(u, u), _mm_packs_epi32(u, u));
            const __m128i v8 = _mm_packus_epi16(_mm_packs_epi32(v, v), _mm_packs_epi32(v, v));
            _mm_storel_epi64((__m128i*)(uv + x), _mm_unpacklo_epi8(u8, v8));  // u0 v0 u1 v1 u2 v2 u3 v3
        }
        for (; x < w; x += 2) block(r0, r1, x, y0, y1, uv, c);
    }
}

void nv12ToBgrxImpl(const unsigned char* yPlane, int ystride, const unsigned char* uvPlane, int uvstride,
                    unsigned char* bgrx, int bstride, int w, int h, const Coef& c) {
    const InvK k = makeInvK(c);
    const int shuffle = _MM_SHUFFLE(3, 1, 2, 0);
    for (int y = 0; y < h; ++y) {
        const unsigned char* yp = yPlane + (size_t)y * ystride;
        const unsigned char* uvp = uvPlane + (size_t)(y / 2) * uvstride;
        unsigned char* out = bgrx + (size_t)y * bstride;
        int x = 0;
        for (; x + 8 <= w; x += 8) {
            const __m128i cc = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)(yp + x)), k.zero), k.c16);
            const __m128i uv8 = _mm_loadl_epi64((const __m128i*)(uvp + x));  // u0 v0 u1 v1 u2 v2 u3 v3
            const __m128i dup = _mm_unpacklo_epi8(uv8, uv8);
            const __m128i tlo = _mm_shuffle_epi32(_mm_unpacklo_epi8(dup, k.zero), shuffle);  // u0 u0 u1 u1 v0 v0 v1 v1
            const __m128i thi = _mm_shuffle_epi32(_mm_unpackhi_epi8(dup, k.zero), shuffle);  // u2 u2 u3 u3 v2 v2 v3 v3
            const __m128i d = _mm_sub_epi16(_mm_unpacklo_epi64(tlo, thi), k.d128);
            const __m128i e = _mm_sub_epi16(_mm_unpackhi_epi64(tlo, thi), k.d128);
            inv8(k, cc, d, e, out + (size_t)x * 4);
        }
        for (; x < w; ++x) pixelToBgrx(yp[x], uvp[x & ~1], uvp[(x & ~1) + 1], out + (size_t)x * 4, c);
    }
}

void i420ToBgrxImpl(const unsigned char* yPlane, int ys, const unsigned char* uPlane, int us,
                    const unsigned char* vPlane, int vs, unsigned char* bgrx, int bstride, int w, int h,
                    const Coef& c) {
    const InvK k = makeInvK(c);
    for (int y = 0; y < h; ++y) {
        const unsigned char* yp = yPlane + (size_t)y * ys;
        const unsigned char* up = uPlane + (size_t)(y / 2) * us;
        const unsigned char* vp = vPlane + (size_t)(y / 2) * vs;
        unsigned char* out = bgrx + (size_t)y * bstride;
        int x = 0;
        for (; x + 8 <= w; x += 8) {
            const __m128i cc = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)(yp + x)), k.zero), k.c16);
            const __m128i u4 = load4(up + (x >> 1)), v4 = load4(vp + (x >> 1));
            const __m128i d = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_unpacklo_epi8(u4, u4), k.zero), k.d128);
            const __m128i e = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_unpacklo_epi8(v4, v4), k.zero), k.d128);
            inv8(k, cc, d, e, out + (size_t)x * 4);
        }
        for (; x < w; ++x) pixelToBgrx(yp[x], up[x >> 1], vp[x >> 1], out + (size_t)x * 4, c);
    }
}

}  // namespace

Matrix matrixForSize(int width, int height) {
    return (width >= 1280 || height >= 720) ? Matrix::Bt709 : Matrix::Bt601;
}

bool bgrxToNv12(const unsigned char* bgrx, int bgrxStride, int width, int height, unsigned char* yPlane,
                int yStride, unsigned char* uvPlane, int uvStride, Matrix matrix) {
    if (!validSize(width, height) || !bgrx || !yPlane || !uvPlane || bgrxStride < width * 4 ||
        yStride < width || uvStride < width) {
        return false;
    }
    bgrxToNv12Impl(bgrx, bgrxStride, yPlane, yStride, uvPlane, uvStride, width, height, coef(matrix));
    return true;
}

bool nv12ToBgrx(const unsigned char* yPlane, int yStride, const unsigned char* uvPlane, int uvStride,
                int width, int height, unsigned char* bgrx, int bgrxStride, Matrix matrix) {
    if (!validSize(width, height) || !yPlane || !uvPlane || !bgrx || yStride < width || uvStride < width ||
        bgrxStride < width * 4) {
        return false;
    }
    nv12ToBgrxImpl(yPlane, yStride, uvPlane, uvStride, bgrx, bgrxStride, width, height, coef(matrix));
    return true;
}

bool i420ToBgrx(const unsigned char* yPlane, int yStride, const unsigned char* uPlane, int uStride,
                const unsigned char* vPlane, int vStride, int width, int height, unsigned char* bgrx,
                int bgrxStride, Matrix matrix) {
    const int half = width / 2;
    if (!validSize(width, height) || !yPlane || !uPlane || !vPlane || !bgrx || yStride < width || uStride < half ||
        vStride < half || bgrxStride < width * 4) {
        return false;
    }
    i420ToBgrxImpl(yPlane, yStride, uPlane, uStride, vPlane, vStride, bgrx, bgrxStride, width, height, coef(matrix));
    return true;
}

}  // namespace yuv
