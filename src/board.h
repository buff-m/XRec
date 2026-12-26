#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// 白板的笔画和几何：不碰窗口、不碰 Direct2D，
// 单元测试直接测。画布（whiteboard.cpp）只拿这里的东西拼。
// 坐标是屏幕坐标（物理像素）。画布是一张预乘的 32 位位图（BGRX，自上而下），底是 kBottom。

namespace board {

// 工具条上的顺序，也是设置里 board_tool 的值。Stroke 里没有 Eraser
enum class Tool { Freehand, Line, Arrow, Rect, Ellipse, Highlighter, Text, Eraser, Mosaic };

// 五种颜色（设计文档 6.3，board_color 的顺序）。第一次是红色
constexpr COLORREF kColors[5] = {RGB(229, 72, 77), RGB(240, 140, 0), RGB(47, 168, 79),
                                 RGB(62, 99, 221), RGB(214, 64, 159)};
// 马赛克块边长（96 DPI 的像素）
constexpr int kMosaicBlock = 10;
// 荧光笔：40% 不透明（粗细在档位表里，默认 24）
constexpr unsigned char kHighlighterAlpha = 102;
// 线的抗锯齿边伸出线宽半个像素之外：外接矩形再多留这么多
constexpr int kAntialiasMargin = 2;
// 橡皮：离笔画这么近（96 DPI 的像素）就算划过
constexpr int kEraserReach = 6;
// 直线、箭头、矩形、圆形拖出去不到这么大（96 DPI 的像素）不算一笔
constexpr int kShakePixels = 4;
// 箭头的三角：长是线宽的这么多倍、最少这么多（96 DPI 的像素）
constexpr int kArrowHeadWidths = 3;
constexpr int kArrowHeadMin = 12;
// 画布的底：预乘的白，不透明度 1 / 255。屏幕上看着是透明的，抓屏里也是（设计文档 3.2）。
// 分层窗口上 alpha 为 0 的像素系统直接让鼠标穿过去，所以底不能是 0
constexpr unsigned char kBottom = 1;

// ---- 粗细的档位（滚轮设计文档 4.2）----
// 四类粗细，各记各的值。橡皮没有粗细，不在这里
enum class WidthKind { Line, Highlighter, Text, Mosaic };
constexpr int kWidthKindCount = 4;
// 三张档位表（96 DPI 的像素），滚一格走一档；原来的三档都在表上。荧光笔用线的那张
constexpr int kLineSteps[] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 40};
constexpr int kTextSteps[] = {12, 14, 16, 18, 20, 24, 28, 32, 36, 40, 48, 56, 64};
constexpr int kMosaicSteps[] = {10, 14, 18, 24, 36, 48, 64};

// 四类各记一个值（WidthKind 的顺序），设置里存的也是它。第一次是 6 / 24 / 24 / 24
struct Widths {
    int value[kWidthKindCount] = {6, 24, 24, 24};
};

// 96 DPI 的像素换算到 dpi（四舍五入）。dpi 是 0 按 96 算
int scaleFor(UINT dpi, int value);

// 这一类是哪张档位表（张数写进 countOut）
const int* stepsOf(WidthKind kind, int* countOut);
// 工具属于哪一类。橡皮不属于任何一类，返回 false（kindOut 不动）
bool kindOf(Tool tool, WidthKind* kindOut);
// 从 current 出发走 notches 格（正的变粗），夹在两头。current 不在表上就先取最接近的一档（一样近取小的）；
// notches 是 0 就是「取最近的一档」
int stepWidth(WidthKind kind, int current, int notches);
// 四类一起取到最近的档上
Widths snapWidths(const Widths& widths);
// 滚轮的余数攒在 *carry 里，返回这一下走几格（带正负）。高分辨率滚轮一次只报几十格，攒够一格（WHEEL_DELTA）才算
int wheelSteps(int* carry, short delta);
// 「线宽 8 像素」这种提示文字
void describeWidth(WidthKind kind, int value, wchar_t* out, size_t cap);
// 四个值各占一个字节打进 LPARAM（给窗口消息带值用），再解回来
LPARAM packWidths(const Widths& widths);
Widths unpackWidths(LPARAM packed);

struct MosaicCell {
    int gx;
    int gy;
    COLORREF color;
};

struct Stroke {
    Tool tool = Tool::Freehand;
    COLORREF color = 0;
    int width96 = 0;             // 96 DPI 下的线宽；文字是字号；马赛克是笔刷直径
    UINT dpi = 96;               // 开始画时鼠标所在那块屏的 DPI（设计文档第 12 节）
    POINT* points = nullptr;     // 折点，屏幕坐标。随手画、荧光笔是折线；直线、箭头、矩形、圆形是起点、终点
    int pointCount = 0;
    int pointCapacity = 0;       // points 的容量（按两倍长）
    RECT bounds = {0, 0, 0, 0};  // 连线宽和抗锯齿的边的外接矩形（屏幕坐标）；空的笔画是空矩形
    bool alive = true;           // 橡皮删了、撤销了、清空了都是假；不从表里拿掉
    // 文字工具使用的字段，其他类型的笔画留空。
    wchar_t* text = nullptr;
    RECT textBounds = {0, 0, 0, 0};
    unsigned char* coverage = nullptr;
    // 马赛克工具（按格子存均色块；别的一笔都是空）
    MosaicCell* cells = nullptr;
    int cellCount = 0;
    int cellCapacity = 0;
    int mosaicBlock = 0;
};

struct Op {  // 撤销栈里的一步
    enum Kind { Add, Remove, Clear } kind;
    int* strokes;   // 表里的序号。Add 一个；Remove 是一次拖动删掉的那几个；Clear 是清空时活着的全部
    int count;
};

// 这一笔的线宽（物理像素）：按 width96 和这一笔的 DPI 放大（荧光笔也是）
int widthOf(const Stroke& stroke);
// 外接矩形离线多远：线宽的一半加抗锯齿的边
int reachOf(const Stroke& stroke);
// 折线的外接矩形：每个顶点往外伸 reach，右和下多算一个像素。没有点是空矩形
void polylineBounds(const POINT* points, int count, int reach, RECT* out);
// 矩形 / 椭圆那一笔的框（两个角摆正）
RECT frameOf(const Stroke& stroke);
// 按这一笔的点重算 bounds。矩形、圆形是框的两个角；箭头连终点的三角一起算
void strokeBounds(const Stroke& stroke, RECT* out);
// 橡皮划到 p：离这一笔不到「6 像素加线宽的一半」（都按这一笔的 DPI 放大）就是。
// 折线按点到每一段的距离，矩形按四条边，圆形按归一化以后的椭圆近似（设计文档 6.2）
bool strokeHit(const Stroke& stroke, POINT p);
// 截图中拖最后一笔：直线和箭头分两端与中段，其余可编辑的笔画只分命中与否。
enum class DragPart { None, Body, Start, End };
DragPart dragPartAt(const Stroke& stroke, POINT p);
// 把一行字按字号排成覆盖率（每行 *widthOut 字节，紧凑）。和落字同一个办法：GDI 把字画在底上，coverageOf 逐像素解；
// 这里的底是按字色现挑的一块纯色（每个通道都和字色差得最远），不靠截屏。
// 成功返回 true，*coverageOut 是调用方要用 util::detail::freeObject 放掉的一块；失败时三个出参都归零
bool rasterizeText(const wchar_t* text, int length, COLORREF color, int size96, UINT dpi, int* widthOut,
                   int* heightOut, unsigned char** coverageOut);
// 实心箭头的三个顶点：out[0] 是终点尖角，out[1]、out[2] 是底边两角。三角的长是 3 倍线宽、最少 12（按 DPI 放大），
// 线比它短就取线的长，底边半宽是长的一半。起点和终点重合返回 false
bool arrowHead(POINT from, POINT to, int width, UINT dpi, POINT out[3]);
// 橡皮筋图形的终点在约束键按着时吸附到哪：
// 矩形、圆形是正方形的另一个角（边长取横向、纵向拖动距离里大的那个，方向照拖动的方向；正好横着、竖着拖时
// 往右、往下展开），直线、箭头落在最近的 45 度倍数的方向上、长度不变。别的工具原样返回 to。
// 坐标是物理像素（不在 96 DPI 的尺度上算）。纯函数
POINT constrainPoint(Tool tool, POINT from, POINT to);
// 从「画出来的」和「底图」（都是 32 位 BGRA，行步长 stride 字节）逐像素解出覆盖率（0–255），
// 写进 out（每行 width 字节，紧凑排列）。设计文档 7.5：按颜色和底差得最多的通道解，差都不到 16 时同底算 0、不同算 255
void coverageOf(const unsigned char* drawn, const unsigned char* backdrop, int stride, int width, int height,
                COLORREF color, unsigned char* out);
// 把一块覆盖率叠到位图上（预乘的 over）：a = 覆盖率 × 不透明度 / 255，新的 = 颜色 × a + 原来的 × (1 − a)，
// alpha 同样叠。bits 每行 stride 字节；这块在位图上的 (left, top)
void blendMask(unsigned char* bits, int stride, const unsigned char* coverage, int coverageStride, int width,
               int height, int left, int top, COLORREF color, int opacity);
// 把位图上 area 这一块（位图坐标，越界的按位图裁）铺成底
void fillBottom(unsigned char* bits, int stride, int width, int height, const RECT& area);
// 把 rect（保持大小）挪进 bounds 里：右边、下边超出的往回收，再贴左、上；rect 比 bounds 还大就贴左上（右、下照旧
// 露在外面）。本来就在里面、或者是空矩形就不动。工具条的位置用它钳（设计文档 21.1）
void clampRectInto(RECT* rect, const RECT& bounds);
// 对 32 位 BGRX 图像里 box 区域的像素求均色（四舍五入）；box 夹到 [0, width) × [0, height)，空矩形返回黑色
COLORREF averageBlock(const unsigned char* bgrx, int stride, int width, int height, const RECT& box);

// 笔画表连撤销栈。只增长；撤销、橡皮、清空都只改 alive。折点和序号的缓冲都从进程堆上拿
class Table {
public:
    Table() = default;
    ~Table();
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;
    // 可以搬走（偷指针），搬走以后原来那份是空的。画布归零时 `g = Board()` 要用它
    Table(Table&& other) noexcept;
    Table& operator=(Table&& other) noexcept;

    // 加一笔空的（没有点、活着、不在撤销栈里），返回它的序号。内存不够返回 -1
    int add(Tool tool, COLORREF color, int width96, UINT dpi);
    // 加一笔文字（text 与 coverage 会各拷一份进表）。bounds 为空或 text / coverage 为空返回 -1
    int addText(COLORREF color, int size96, UINT dpi, RECT bounds, const wchar_t* text,
                const unsigned char* coverage);
    // 加一笔马赛克（记录块边长像素）。内存不够返回 -1
    int addMosaic(int width96, UINT dpi, int blockPx);
    // 给马赛克笔画追加一个均色块；同 (gx, gy) 去重，追加后更新 bounds
    bool appendMosaicCell(int index, MosaicCell cell);
    // 从 from 扫到 to，单击时两点相同。pixels 是 image 的紧排 BGRX，clip 限制取样范围。
    // 点、网格、image、clip 和 dirty 都用同一坐标系（屏幕或贴图原图）。
    void paintMosaic(int index, POINT from, POINT to, const unsigned char* pixels, const RECT& image,
                     const RECT& clip, RECT* dirty);
    // 画布上的最后一笔：最新的、进过撤销栈（Add）、还活着的那一笔。没有返回 -1
    int lastOnCanvas() const;
    // 和改粗细一样，改色、平移直接改原笔画，不另记撤销步骤。马赛克保留原地采样的色块。
    bool setColor(int index, COLORREF color);
    // start 是按下时的 bounds，delta 是从按下到现在的位移。限制在 area 内，dirty 收下新旧外接矩形的并集。
    bool moveStroke(int index, const RECT& start, POINT delta, const RECT& area, RECT* dirty);
    // 只改直线或箭头的一端，保留另一端和箭头朝向。两端不能重合。
    bool moveEndpoint(int index, DragPart part, POINT point, RECT* dirty);
    // 改线（随手画、直线、箭头、矩形、圆形、荧光笔）的粗细，重算 bounds。旧的外接矩形放进 *oldBounds。
    // 不是线、或者已经不在了，返回 false
    bool setWidth(int index, int width96, RECT* oldBounds);
    // 文字换字号：换一份覆盖率（拷贝进表，调用方照旧放自己那份）和 textBounds / bounds。
    // 不是文字、bounds 为空、内存不够，返回 false
    bool setTextSize(int index, int size96, RECT bounds, const unsigned char* coverage);
    // 给 index 这一笔的末尾加一个折点，顺手重算外接矩形。内存不够返回 false（这一点丢掉）
    bool appendPoint(int index, POINT point);
    // 橡皮筋的那几种：终点跟着鼠标走（还没有第二个点就添一个）；没有起点（0 点）时返回 false
    bool moveLastPoint(int index, POINT point);
    // 这一笔不要了（手抖的那种），不进撤销栈
    void discard(int index);
    void setAlive(int index, bool alive);
    // 画完一笔：进撤销栈（Add）
    void pushAdd(int index);
    // 橡皮一次拖动删掉了几笔（调用方先 setAlive 成假）：进撤销栈（Remove）
    void pushRemove(const int* indices, int count);
    // 清空：活着的全部改成不在，算撤销栈的一步。dirty 收下它们外接矩形的并集。
    // 没有活着的笔画时什么都不做、返回 false
    bool clear(RECT* dirty);
    // 撤销一步。栈是空的返回 false；dirty 收下要重画的那一块
    bool undo(RECT* dirty);
    // 重做一步（撤销掉的那一步照原样再做一遍）。没有能重做的返回 false；dirty 收下要重画的那一块
    bool redo(RECT* dirty);
    // 放掉全部（收白板的时候）
    void wipe();

    const Stroke& at(int index) const { return strokes_[index]; }
    int count() const { return count_; }
    int undoCount() const { return opCount_; }
    // 撤销掉了、还能重做的步数
    int redoCount() const { return redoCount_; }
    bool hasAlive() const;

private:
    bool reserve(int wanted);
    bool reserveOps(int wanted);
    void push(Op::Kind kind, const int* indices, int count);
    // 撤销掉、还能重做的那一段放掉（新的一步进来之前调）
    void discardUndone();

    Stroke* strokes_ = nullptr;
    int count_ = 0;
    int capacity_ = 0;
    Op* ops_ = nullptr;
    int opCount_ = 0;
    int opCapacity_ = 0;
    int redoCount_ = 0;  // 撤销掉了、还能重做的步数：那一段还留在 ops_ 里（opCount_ .. opCount_ + redoCount_）
};

// 最后一笔是用 tool 画的、而且能改（线、荧光笔、文字）：返回它的序号，否则 -1。马赛克不能改，橡皮没有粗细
int widthTarget(const Table& table, Tool tool);
// 把 target 这一笔改成 value：线改 width96，文字按 value 重排（左上角不动）。旧、新外接矩形的并集放进 *dirty。
// 这一笔不能改、重排失败、内存不够：返回 false，这一笔不变，*dirty 是空矩形
bool applyToStroke(Table& table, int target, int value, RECT* dirty);

}  // namespace board
