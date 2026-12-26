// 「清新风格」的画法：色板、圆角和投影（Direct2D）、文字（GDI）、系统按钮的外壳。
// Direct2D 只在 theme.cpp 里出现，别的模块只跟这个文件打交道。
// 用法：theme::paint(窗口的 DC, 要画的那块矩形, DPI, [](theme::Canvas& c) { c.fillRound(...); })。
// 画不了（Direct2D 没建起来、DC 是图元文件）时返回 false，什么都没动，调用方自己用 GDI 兜底。
// 高对比度模式下使用系统颜色，保留圆角并关闭投影。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

struct ID2D1RenderTarget;  // Direct2D 的渲染目标。这里只前置声明，别的模块不用包含 d2d1.h

namespace theme {

class Canvas;
// 带小数的点：图标那种线落在像素中间、线宽 1.5 的画法用。坐标是设备像素，同别的画法
struct PointF {
    float x;
    float y;
};

// ---- 色板（设计文档第 3 节） ----

struct Palette {
    COLORREF window;      // 主窗口的底
    COLORREF card;        // 卡片、按钮的底
    COLORREF line;        // 分隔线、次要按钮的边框
    COLORREF floatLine;   // 浮在屏幕上的窗口（录制条、提示条、控制块）的边框
    COLORREF fieldLine;   // 输入框、复选框、键帽的边框
    COLORREF track;       // 分段按钮的底、占位块
    COLORREF ink;         // 主要文字
    COLORREF ink2;        // 次要文字
    COLORREF ink3;        // 禁用的文字、单位、占位
    COLORREF rec;         // 录制红点、「确认放弃」（录制框改用 accent 了）
    COLORREF recText;     // 红色的文字
    COLORREF accent;      // 选区边线、取景框、进度
    COLORREF accentDeep;  // 主要按钮的底
    COLORREF accentSoft;  // 「已复制」的底、描边大按钮的悬停/按下底、主要按钮的禁用底
    COLORREF accentText;  // 淡底上的文字
    COLORREF onAccent;    // 实心的强调色、红色上面的白字
    // 悬停、按下时的底色（设计文档「按钮的交互状态」表）
    COLORREF hover;            // 次要按钮、幽灵按钮、没选中的分段选项：悬停
    COLORREF pressed;          // 同上：按下（次要按钮按下用的是 track）
    COLORREF accentHover;      // 主要按钮
    COLORREF accentPressed;
    COLORREF recHover;         // 危险按钮
    COLORREF recPressed;
};

// 现在是不是开着系统的高对比度。colors() 每次都会重新问一遍系统，所以切换主题后立刻生效
bool highContrast();

// 系统的高对比度是开或关的时候该用的色板。纯函数，方便测试
Palette paletteFor(bool highContrast);
// 现在该用的色板（每次都问一次系统，所以切换主题后立刻生效）
const Palette& colors();

// ---- 96 DPI 下的尺寸换算 ----
int scale(UINT dpi, int value);

// 把一张直角矩形卡片的投影画进一张 32 位预乘的位图（每行 stride 字节，自上而下，width × height）：
// 只动卡片（card，位图坐标）四周，卡片自己那一块不碰，够不着的像素写全透明。样子同 Canvas::shadow。
// 给贴图用：它整张图是 UpdateLayeredWindow 交上去的，而且可以比 shadowFor 的投影图（上限 2048 × 512）大。
// 不用 Direct2D，哪条线程上都能调；高对比度下要不要画由调用方定
void paintShadowRing(unsigned char* bits, int stride, int width, int height, const RECT& card, UINT dpi);

// 投影在卡片四周要留多少地方（按 DPI 换算好的像素）：side 是左、上、右各多少，bottom 是下面多少（投影向下错开，
// 下面比别的方向多）。贴图的窗口比图画大一圈就是按它来的——paintShadowRing 画的那一圈正好落在这一圈里
void shadowMargins(UINT dpi, int* side, int* bottom);

// 纯色的刷子：系统控件要用刷子回答底色（WM_CTLCOLORSTATIC 之类）。同一种颜色共用一把，shutdown() 时
// 统一释放。不依赖 Direct2D
HBRUSH solidBrush(COLORREF color);

// Direct2D 能不能用。没 startup() 过的话先去建
bool available();
// 建 Direct2D。程序启动时调一次；建不起来记一条日志，之后 paint 都返回 false
bool startup();
// 退出前释放全部资源
void shutdown();

// ---- 文字 ----

enum class Font {
    Body,       // 12 像素常规
    BodyBold,   // 12 像素粗体
    Large,      // 14 像素常规
    LargeBold,  // 14 像素粗体
    Display,    // 36 像素粗体（倒计时圆上的数字）
    HeroLabel,  // 13 像素粗体：「录制视频」「录制 GIF」两个大按钮上的字
    Caption     // 11 像素常规：大按钮上热键那一行、图标按钮之外的小字
};
struct Extent {
    int width;
    int height;  // 一行的高度
};
// 这行字有多宽、一行多高。字是 GDI 按系统界面字体画的，这就是它实际占的地方
Extent measure(const wchar_t* text, int length, Font font, UINT dpi);

enum class Align { Left, Center, Right };

// L 形角标的拐角在方框的哪一侧
enum class Corner { TopLeft, TopRight, BottomRight, BottomLeft };

// ---- 按钮 ----

// 按钮种类决定普通、悬停和按下状态的画法。
// Outline 用于描边的大按钮，白底配一圈强调色的细边。
enum class Kind { Primary, Secondary, Ghost, Danger, Done, Segment, Checkbox, Outline };
struct Look {
    COLORREF fill;    // 底色
    COLORREF border;  // 边框色
    COLORREF text;    // 文字色
    bool hasFill;
    bool hasBorder;
};
// 某个种类在某个状态下长什么样。纯函数。selected 只对分段按钮的选项和复选框有意义
Look lookFor(const Palette& palette, Kind kind, bool hover, bool pressed, bool enabled, bool selected);
// 按钮高度对应的圆角半径：40 像素及以上的（大按钮）是 10，28 及以上是 8，再矮是 7
int buttonRadius(int height, UINT dpi);
// 键盘焦点的样子：贴着 client 的里侧画一圈 1 像素的 ink 色细线，圆角跟着按钮。自己写 painter 时照这个画
void drawFocusRing(Canvas& canvas, const RECT& client);

// 一次绘制时按钮的状态
struct ButtonState {
    bool hover;
    bool pressed;   // 鼠标或空格正按着
    bool enabled;
    bool focused;   // 有键盘焦点
    bool selected;  // 分段按钮的选项被选中 / 复选框被勾上
};
typedef void (*ButtonPainter)(Canvas& canvas, const RECT& client, const ButtonState& state, void* context);

// 给系统的 BUTTON 换外观：接管它的重画，追踪悬停。painter 为空时按种类画一个圆角按钮
// （文字取按钮自己的窗口文字）；要自己画内容（大按钮上的键帽、时间）就给一个。
// 返回 false：Direct2D 用不了，按钮保持系统样式
bool styleButton(HWND button, Kind kind, ButtonPainter painter = nullptr, void* context = nullptr);
// 改种类（预览窗里「复制」在复制成功之后从 Ghost 变成 Done：淡底）
void setButtonKind(HWND button, Kind kind);
// 一个控件是不是要套复选框画法的复选框：窗口类是 BUTTON、样式是 BS_AUTOCHECKBOX 的才是（只比样式位不行：
// 下拉框的 CBS_DROPDOWNLIST 和 BS_AUTOCHECKBOX 同是 3）。纯函数
bool isAutoCheckbox(const wchar_t* className, DWORD style);
// 标准按钮的画法：底 + 居中的一行字（复选框是方框 + 左边对齐的一行字）。给自定义的 painter 复用
void drawStandardButton(Canvas& canvas, const RECT& client, Kind kind, const wchar_t* text, int length,
                        const ButtonState& state, UINT dpi);

// ---- 一次绘制 ----

namespace detail {

enum class Base { Opaque, Alpha, Transparent };

bool beginPaint(HDC target, const RECT& rect, UINT dpi, Base base, Canvas& canvas);
bool endPaint(HDC target, const RECT& rect, Canvas& canvas);
// at 非空时把窗口挪到这个屏幕坐标：位置、尺寸、画面在 UpdateLayeredWindow 的一次调用里交齐
bool endLayered(HWND window, int width, int height, Canvas& canvas, const POINT* at = nullptr);
// 直接在内存 DC 上选着的 32 位 DIB 段上画 rect 这一块（坐标以 rect 的左上角为原点，和 beginPaint 一样），
// 不经过公用的内存位图、不拷贝、不清底：位图上原有的像素原样留着，画布（whiteboard）用它。位图要是预乘的 BGRA
bool beginDib(HDC dc, const RECT& rect, UINT dpi, Canvas& canvas);
bool endDib(Canvas& canvas);

}  // namespace detail

// 一块内存位图上的画布：坐标以被画区域的左上角为原点，单位是物理像素。由 paint() 给出，不能自己建。
// 每次 paint 都是「先在内存里画完、再一次贴回窗口」，所以重画时不会露出底色
class Canvas {
public:
    int width() const { return width_; }
    int height() const { return height_; }
    UINT dpi() const { return dpi_; }
    // 之后画的东西都以 (x, y) 为原点。只重画某一块（比如 WM_PAINT 的 rcPaint）时，坐标照样按整个客户区算
    void setOrigin(int x, int y);

    void fillRect(const RECT& rect, COLORREF color, unsigned char alpha = 255);
    void fillRound(const RECT& rect, int radius, COLORREF color, unsigned char alpha = 255);
    void strokeRect(const RECT& rect, int width, COLORREF color, unsigned char alpha = 255);
    // 描边画在 rect 的里侧，宽度是 width
    void strokeRound(const RECT& rect, int radius, int width, COLORREF color, unsigned char alpha = 255);
    void fillEllipse(const RECT& bounds, COLORREF color);
    void fillTriangle(POINT a, POINT b, POINT c, COLORREF color);
    void line(POINT from, POINT to, int width, COLORREF color);
    // 折线描边，圆头、圆角。count 是 1 时画一个圆点（随手画点了一下）。alpha 小于 255 时整条线是一个整体：
    // 自己交叉的地方不会叠深（画布上画着的那一笔每一次都整条重画，靠的是这个）
    void strokePath(const POINT* points, int count, int width, COLORREF color, unsigned char alpha = 255);
    // 椭圆的描边，画在 bounds 的里侧：外沿正好落在 bounds 上（和 strokeRound 一样）。bounds 比线宽还扁时退化成填满
    void strokeEllipse(const RECT& bounds, int width, COLORREF color);
    // ---- 带小数坐标的画法（工具条上的图标用）：线宽可以是 1.5，线可以落在像素中间 ----
    // 折线描边，圆头、圆角连接，同 strokePath；closed 为真时首尾连上。最多 16 个点（图标够用）
    void strokePathF(const PointF* points, int count, bool closed, float width, COLORREF color);
    // 圆角方框的描边，骑在 (a, b) 这个矩形的轮廓上（strokeRound 是画在里侧的）；radius 是圆角的半径
    void strokeRoundF(PointF a, PointF b, float radius, float width, COLORREF color);
    // 圆弧：圆心 center、半径 radius，从 startDeg 度起顺时针扫 sweepDeg 度（负数是逆时针）。0 度在 3 点钟方向。
    // 两头是圆头
    void strokeArcF(PointF center, float radius, float startDeg, float sweepDeg, float width, COLORREF color);
    // 实心的圆、三角
    void fillCircleF(PointF center, float radius, COLORREF color);
    void fillTriangleF(PointF a, PointF b, PointF c, COLORREF color);
    // 一行字，在 box 里垂直居中；左右按 align。字先排着队，等 Direct2D 这一段画完才用 GDI 画上去；
    // 这中间留一份副本，所以 text 指向的缓冲区不用活过这次调用（调用方的函数可以马上返回）。
    // 副本一共放得下 512 个字符，一次绘制里超出的只记指针：那种时候缓冲区要到 paint() 返回都还在。
    // 字只能画在不透明的底上（ClearType 的要求）：分层窗口、遮罩上用的时候，字底下那块会被当成不透明的
    void text(const wchar_t* text, int length, const RECT& box, Font font, COLORREF color,
              Align align = Align::Left);
    // 卡片的投影：向下 3 像素、向外 10 像素。先画投影、再画卡片。radius 是卡片的圆角半径
    void shadow(const RECT& card, int radius);
    // 裁剪：之后画的都只落在 rect 里（可以嵌套，取交集）。字也遵守
    void clipTo(const RECT& rect);
    void unclip();
    // 按钮的底：圆角矩形加可选的边框
    void face(const RECT& rect, const Look& look, int radius);
    // 白色对勾（复选框用），画在 box 正中
    void tick(const RECT& box);
    // L 形的角标（取景框的四个角）：占满 box 靠 corner 的那一个角，线宽 width；外侧的拐角是圆的
    // （半径 radius，里侧跟着圆），臂的末端是齐的
    void bracket(const RECT& box, int width, int radius, Corner corner, COLORREF color);

    // Direct2D 这一部分画完了。之后不能再调上面的画法，但可以用 dc() 走 GDI 往上贴图
    void finish();
    // 那块内存位图的 DC。Direct2D 画的时候不能用（要等 finish()）
    HDC dc() const { return dc_; }
    // 这里的画法不够用时直接用渲染目标（坐标已经是物理像素）。同样要等 finish() 之前用
    ID2D1RenderTarget* target() const { return target_; }

private:
    struct TextOp {  // 排着队、等 Direct2D 这一段画完再画的一行字
        const wchar_t* text;
        int length;
        int x;
        int top;
        int width;   // 量出来的宽和高
        int height;
        Font font;
        COLORREF color;
        bool clipped;
        RECT clip;
    };
    enum { kTextOps = 16, kTextChars = 512, kClips = 4 };

    friend bool detail::beginPaint(HDC target, const RECT& rect, UINT dpi, detail::Base base, Canvas& canvas);
    friend bool detail::endPaint(HDC target, const RECT& rect, Canvas& canvas);
    friend bool detail::endLayered(HWND window, int width, int height, Canvas& canvas, const POINT* at);
    friend bool detail::beginDib(HDC dc, const RECT& rect, UINT dpi, Canvas& canvas);
    friend bool detail::endDib(Canvas& canvas);

    void endDrawing();      // 结束 Direct2D 的这一段
    void beginDrawing();    // 再开一段（排队的字画完以后接着画形状）
    void drawQueuedText();  // 把排队的字用 GDI 画上去

    ID2D1RenderTarget* target_ = nullptr;
    HDC dc_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    UINT dpi_ = 96;
    bool active_ = false;   // 这次 paint 还没结束
    bool drawing_ = false;  // 正处在 BeginDraw 和 EndDraw 之间
    bool fixAlpha_ = false; // 目标带 alpha：字画完要把那块的 alpha 改回不透明
    bool ok_ = true;        // Direct2D 中途没出错
    TextOp ops_[kTextOps];
    int opCount_ = 0;
    wchar_t text_[kTextChars];  // 排队的字的副本，一段接一段，每段以 0 结尾
    int textUsed_ = 0;          // text_ 里已经用了多少个字符（连结尾的 0）
    RECT clips_[kClips];    // 嵌套的裁剪区，第 i 层是前 i 层的交集（超过 kClips 层的并进最后一层）
    int clipDepth_ = 0;     // 还没 unclip() 的层数（不封顶）
    int pushed_ = 0;        // 这一段里推给 Direct2D、还没弹掉的裁剪区个数
    POINT origin_ = {0, 0}; // 调用方给的坐标原点，相对被画区域的左上角
};

// 把 target 上 rect 这一块画好再贴回去。draw 负责画；overlay 在 Direct2D 画完之后被调用，
// 拿到的是内存位图的 DC，可以用 GDI 往上贴图（预览画面）。
// 返回 false：这块画不了，target 没有被改动
template <typename Draw, typename Overlay>
bool paint(HDC target, const RECT& rect, UINT dpi, Draw draw, Overlay overlay) {
    Canvas canvas;
    if (!detail::beginPaint(target, rect, dpi, detail::Base::Opaque, canvas)) return false;
    draw(canvas);
    canvas.finish();
    overlay(canvas.dc());
    return detail::endPaint(target, rect, canvas);
}

template <typename Draw>
bool paint(HDC target, const RECT& rect, UINT dpi, Draw draw) {
    return paint(target, rect, dpi, draw, [](HDC) {});
}

// 同 paint，但 target 上原有的 alpha 要原样保留（遮罩位图）：不清成不透明
template <typename Draw>
bool paintOver(HDC target, const RECT& rect, UINT dpi, Draw draw) {
    Canvas canvas;
    if (!detail::beginPaint(target, rect, dpi, detail::Base::Alpha, canvas)) return false;
    draw(canvas);
    return detail::endPaint(target, rect, canvas);
}

// 直接在内存 DC 上画 rect 这一块（看 detail::beginDib）：坐标以 rect 的左上角为原点，和 paint 一样。
// 上面不能画字（字是 GDI 写的，写进预乘的位图 alpha 就错了）。
// 返回 false：这块画不了（不是内存 DC、位图不是 32 位的 DIB 段、Direct2D 用不了、画到一半出错）——调用方走
// GDI 的兜底画法。画到一半出错时 rect 里可能已经画上了一些，兜底之前先把这一块恢复成原来的样子。
// 回调里 finish() 之后再调 dc() 拿到的是 theme 公用的内存 DC（Canvas::finish 的规矩），不是调用方传进来的那个
template <typename Draw>
bool paintDib(HDC dc, const RECT& rect, UINT dpi, Draw draw) {
    Canvas canvas;
    if (!detail::beginDib(dc, rect, dpi, canvas)) return false;
    draw(canvas);
    return detail::endDib(canvas);
}

// 给分层窗口（WS_EX_LAYERED）画一张 宽 × 高 的图并直接贴上去：先清成全透明，画完 UpdateLayeredWindow
template <typename Draw>
bool paintLayered(HWND window, int width, int height, UINT dpi, Draw draw) {
    Canvas canvas;
    const RECT all = {0, 0, width, height};
    if (!detail::beginPaint(nullptr, all, dpi, detail::Base::Transparent, canvas)) return false;
    draw(canvas);
    return detail::endLayered(window, width, height, canvas);
}

// 同上，并把窗口挪到屏幕上的 at：位置、尺寸、画面在 UpdateLayeredWindow 的一次调用里交齐。跟着光标走的
// 小窗每帧都这样交——先 SetWindowPos 挪、再贴画面是两步走，中间会有一帧旧画面摆在新位置上
template <typename Draw>
bool paintLayered(HWND window, int width, int height, UINT dpi, POINT at, Draw draw) {
    Canvas canvas;
    const RECT all = {0, 0, width, height};
    if (!detail::beginPaint(nullptr, all, dpi, detail::Base::Transparent, canvas)) return false;
    draw(canvas);
    return detail::endLayered(window, width, height, canvas, &at);
}

}  // namespace theme
