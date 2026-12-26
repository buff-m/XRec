#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

// 点击高亮 / 涟漪参数与纯逻辑（不依赖窗口与全局钩子）
constexpr ULONGLONG kRippleDurationMs = 350;
constexpr int kMaxRipples = 4;
constexpr COLORREF kLeftRippleColor = RGB(240, 140, 0);   // 左键暖橙
constexpr COLORREF kRightRippleColor = RGB(62, 99, 221);  // 右键蓝

struct ClickRipple {
    POINT screenPos = {};
    ULONGLONG startTick = 0;
    bool rightButton = false;
};

struct ClickTracker {
    ClickRipple items[kMaxRipples] = {};
    int count = 0;
    bool leftDown = false;
    bool rightDown = false;
};

// 轮询鼠标左右键状态：检测从松开到按下的上升沿追加涟漪（满 kMaxRipples 时覆盖最旧），
// 并清理已超过 kRippleDurationMs 的过期涟漪。纯函数
void pollClickTracker(ClickTracker* tracker, ULONGLONG now, bool leftDown, bool rightDown, POINT cursor);

// 将未过期的点击涟漪绘制为抗锯齿扩散圆环并 alpha 混合到自上而下的 32 位 BGRX 帧中。
// 仅遍历各圆环外接矩形与帧边界的交集。纯函数
void blendClickRipples(unsigned char* bgrx, int width, int height, RECT region, int percent,
                       const ClickRipple* ripples, int count, ULONGLONG now);

// 指针的画法（录制辅助设计文档 5.4）：指针底下画高亮圈、指针放大
struct PointerStyle {
    bool halo = false;         // 指针底下画高亮圈（黄色 #FFC800、35% 不透明，固定的）
    int scalePercent = 100;    // 指针放大：100 / 200（别的当 100）
};

// 在 at 上画一个半透明的实心圆（半径 radius、边缘 1 像素抗锯齿），按 alpha 混进 BGRX 帧。纯函数
void blendPointerHalo(unsigned char* bgrx, int width, int height, POINT at, int radius, COLORREF color,
                      double alpha);
// 把 32 位 BGRA（自上而下，行距 srcStride）按 scale 倍双线性放大，alpha 按已经预乘的处理，写进 out
//（行距 outStride）。纯函数
void scaleCursorBitmap(const unsigned char* src, int w, int h, int srcStride, int scale, unsigned char* out,
                       int outStride);
// 把一块预乘的 BGRA 叠到 BGRX 帧的 (x, y) 上，越界的裁掉。纯函数
void blendPremultiplied(unsigned char* bgrx, int width, int height, POINT at, const unsigned char* argb, int w,
                        int h);

// GDI 抓屏：把屏幕上的一个矩形抓进 32 位位图，顺带完成缩放，并把鼠标指针画上去。
// 必须在同一线程里 begin / grab / end（GDI 设备上下文归创建它的线程所有）。
class ScreenCapture {
public:
    ScreenCapture();
    ~ScreenCapture();
    ScreenCapture(const ScreenCapture&) = delete;
    ScreenCapture& operator=(const ScreenCapture&) = delete;

    // 准备抓取 region（虚拟屏幕坐标）。失败返回 false，原因写进 error。
    bool begin(RECT region, wchar_t* error, size_t errorChars);

    // 抓一帧并把输出缩小到 percent（50 / 75 / 100）。鼠标指针正显示着、热点落在 region 里时，一并画上。
    // 返回 BGRX 像素（自上而下，每行 width()*4 字节，无行填充），
    // 指针在下次 grab 或 end 之前有效。失败返回 nullptr。
    const unsigned char* grab(int percent);

    // grab() 的不画指针版：先等 DWM 合成完，从屏幕上抄 region 这一块（缩小成 percent），不画鼠标指针。
    // 白板的「复制」「保存」用它（指针正停在工具条上，不要它）。返回值和有效期同 grab()
    const unsigned char* grabWithoutPointer(int percent);

    // 抓一帧并按选项叠加高亮圈、点击涟漪与鼠标指针：先抓屏（缩放录制时这些画在原大小的那一帧上、
    // 和整帧一起缩小），最后按 drawPointer 决定是否画指针（让鼠标指针盖在涟漪圆环上方）。keyLabel 非空时
    // 在返回前把牌子画在缩放之后的最后一帧上（keydisp::drawLabel），字不会被 StretchBlt 弄糊。
    // 返回值和有效期同 grab()
    const unsigned char* grabWithOptions(int percent, bool drawPointer, const ClickRipple* ripples,
                                         int rippleCount, ULONGLONG now, const wchar_t* keyLabel = nullptr,
                                         const PointerStyle& style = PointerStyle());

    // grab() 的做法：从 sourceDc 上抓 region 这一块（虚拟屏幕坐标），缩小成 percent，按 style 画上 pointer
    //（可以为空：不画）。源可以是屏幕 DC，也可以是测试给的内存 DC——真实的指针位置测试控制不了。
    // 返回值和有效期同 grab()。要先 begin 过（输出位图建在它的内存 DC 上）
    const unsigned char* grabFrom(HDC sourceDc, const RECT& region, int percent, const CURSORINFO* pointer,
                                  const PointerStyle& style = PointerStyle());

    // 抓出来的那一帧所在的内存 DC（输出位图选在里面）：录制线程拿它给 keydisp::drawLabel 画牌子、
    // 测试拿它核对牌子。必须和 begin / grab 在同一条线程上用（DC 归创建它的线程）
    HDC drawDc() const { return memoryDc_; }

    void end();

    int width() const { return width_; }
    int height() const { return height_; }

private:
    bool prepare(int width, int height);
    bool prepareNative(int width, int height);
    const unsigned char* grabImpl(HDC sourceDc, const RECT& region, int percent, const CURSORINFO* pointer,
                                  const ClickRipple* ripples, int rippleCount, ULONGLONG now,
                                  const PointerStyle& style);
    // 读出指针的颜色位图（32 位自上而下）并按 scale 倍插值放大进复用的缓冲。失败返回假
    bool prepareScaledCursor(HBITMAP color, int iconWidth, int iconHeight, int scale);
    void release();

    HDC screenDc_ = nullptr;
    HDC memoryDc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    void* bits_ = nullptr;
    // 选区原大小的位图：只在缩放录制、而且要画指针的时候用（指针得画在原大小的帧上，再和整帧一起缩小）
    HDC nativeDc_ = nullptr;
    HBITMAP nativeBitmap_ = nullptr;
    HGDIOBJ nativeOld_ = nullptr;
    void* nativeBits_ = nullptr;
    int nativeWidth_ = 0;
    int nativeHeight_ = 0;
    unsigned char* cursorSource_ = nullptr;   // 指针颜色位图的原样（放大用，复用）
    size_t cursorSourceCap_ = 0;
    unsigned char* cursorScaled_ = nullptr;   // 放大之后（预乘）的指针位图，复用
    size_t cursorScaledCap_ = 0;
    int cursorScaledW_ = 0;
    int cursorScaledH_ = 0;
    RECT region_ = {};
    int width_ = 0;
    int height_ = 0;
};
