// 纯函数工具：时间轴、选区、缩放、状态机规则、输出文件名等。不依赖界面，不依赖 ffmpeg，便于单元测试。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <new>  // 放置形式的 new：只在给定地址上构造对象，不分配内存

namespace util {

// GIF 的时间单位是 1/100 秒（厘秒）。
struct FrameTime {
    int pts;    // 该帧开始出现的时刻
    int delay;  // 该帧停留的时长
};

// 把「第 tick 个节拍」换算成厘秒（四舍五入）。
int tickToCentiseconds(long long tick, int fps);

// 根据「每帧持续的节拍数」算出每帧的时间戳和延迟，最后一帧也取到准确时长。
// fps 必须大于 0，count 必须大于 0，否则返回 false。
bool buildTimeline(const unsigned* repeats, int count, int fps, FrameTime* out);

// 把一次拖拽的起止点规范化成矩形，并夹取在 bounds 内。
// 规范化后宽和高都不小于 minSize 才算有效。
bool normalizeRegion(int x0, int y0, int x1, int y1, RECT bounds, int minSize, RECT* out);

// 按百分比缩放尺寸，结果至少 1 像素。
void scaledSize(int width, int height, int percent, int* outWidth, int* outHeight);

// ---- 界面逻辑（纯计算，方便测试） ----

constexpr unsigned char kOverlayAlpha = 112;  // 选区外黑色遮罩的不透明度（约 44%）
constexpr unsigned char kOverlayClear = 1;    // 遮罩上「透明」处实际留的不透明度，见 clearOverlay
constexpr int kOverlayBorder = 2;             // 已确认选区的实线边框宽度（像素）

// 把整张遮罩位图铺成半透明黑（masked 为真）或「透明」（masked 为假：选区器刚打开、鼠标还没动时）。
// 「透明」不是 0 而是 1/255：分层窗口里 alpha 为 0 的像素会让鼠标消息穿透下去，
// 而选区器要靠在透明处单击来确认选区。1/255 的黑肉眼看不出来。
void clearOverlay(unsigned char* bgra, int width, int height, bool masked);

// 重绘遮罩位图的一块 32 位预乘 BGRA 位图（每行 width*4 字节），矩形都是位图坐标：
//   1. 把 previous（上一次高亮的矩形，可为空）连同它的边框恢复成遮罩底色——向外恢复 restore 像素。
//      默认是边框的宽度；previous 上还画着取景框的话，要给 kViewfinderWidth 按 DPI 放大之后的值，
//      不然选区挪走之后留着旧角标的残影；
//   2. 画出 current（可为空）：内部挖成透明，四周画边框——dashed 为真是 1 像素虚线（预选），
//      否则是 2 像素实线（已确认）。边框是 line 这个颜色。
// masked 是遮罩当前的底色：真为半透明黑，假为透明。
void paintOverlay(unsigned char* bgra, int width, int height, bool masked, const RECT* previous,
                  const RECT* current, bool dashed, COLORREF line, int restore = kOverlayBorder);

// 取景框（选区确认后盖在边线上的四个 L 形角标，画法是 theme 的 Canvas::bracket）。尺寸都是 96 DPI 下的像素
constexpr int kViewfinderArm = 22;    // 每个角的臂长
constexpr int kViewfinderWidth = 4;   // 线宽。角标的内边和选区的边界重合，外边离选区边界这么远
constexpr int kViewfinderRadius = 9;  // 外侧拐角的半径

// 取景框四个角各占一个边长为 arm 的正方形：左上、右上、右下、左下，按这个顺序写进 out[4]。角标盖在
// selection 的角上（内边和选区边界重合，所以外框向选区外伸出 width、向选区里伸进 arm - width）。
// selection 有一条边短于 arm 的 3 倍时放不下：返回 0，一个也不写。纯函数
int viewfinderCorners(RECT selection, int arm, int width, RECT out[4]);

// 录制条上「暂停」的小图标：方框里并排的两条竖条，写进 *first、*second。两条等宽、左右对称，方框宽 2 像素以上都成立
// （调用方给的按 DPI 放大，最小 9 像素；宽 1 像素算出来两条都是零宽的）——
// 按 1/3 切的话，宽不是 3 的倍数时右条比左条宽（120 DPI 下是 3 像素对 5 像素）。Direct2D 和 GDI 两条画法共用。纯函数
void pauseBars(RECT box, RECT* first, RECT* second);

// ---- 拖着选区的边、角调整大小 ----

// 边的位，可以合起来用（角是两条边的位）。不限定名的枚举：用的时候写 kEdgeLeft，不带作用域
enum Edge { kEdgeLeft = 1, kEdgeTop = 2, kEdgeRight = 4, kEdgeBottom = 8 };

// 光标落在选区的哪条边或哪个角上（可以拖着调整）。返回 Edge 的位，0 表示都不在。
// tolerance 是判定范围：光标到某条边的距离（里外都算）不超过它、并且沿着这条边落在两端
// 各外伸 tolerance 的范围之内，才算靠近这条边。角是横竖两条边都靠近。
// 选区窄（或矮）得两条边分不开时只算离得近的那一条——两条一起动就成了整体移动。纯函数
int edgesUnderCursor(RECT selection, POINT cursor, int tolerance);

// 拖着选区的边或角调整：edges 同 edgesUnderCursor 的返回值，delta 是光标相对按下时挪了多少。
// 被拖的边跟着光标走，其余的边不动；夹在 bounds 里，宽和高都不小于 minSize。纯函数
RECT resizeRegion(RECT selection, int edges, POINT delta, RECT bounds, int minSize);

// 拖着 edges 调整的时候光标该是哪一个：IDC_SIZEWE（左右）、IDC_SIZENS（上下）、
// IDC_SIZENWSE（左上、右下两个角）、IDC_SIZENESW（另外两个角）。纯函数
const wchar_t* resizeCursor(int edges);

// ---- 状态机 ----

// 状态机多一个 Paused：录视频时点了「暂停」。只有视频会进
enum class State { Idle, Selecting, Countdown, Recording, Paused, Saving, Encoding, Preview, Failed };
enum class Action { SelectAndRecord, Stop, Discard, Retry, CopyLast, PreviewLast };
// 某个状态下某个操作是否可用。「复制 / 预览上一次」还要另外有上一次的文件。
bool actionEnabled(State state, Action action);

// 按下热键时该做什么。
enum class HotkeyAction { None, OpenSelector, CancelSelector, CancelCountdown, StopRecording };
HotkeyAction hotkeyAction(State state);

// 选「退出」时：直接退出 / 先确认再丢弃录制 / 拒绝。
enum class ExitRule { Allowed, ConfirmDiscard, Refused };
ExitRule exitRule(State state);

// ---- 视频 ----

// 这次流程录的是 GIF 还是视频：从打开选区器那一刻就定下（热键、大按钮、托盘菜单各自对应一种），
// 到「开始录制」那一步才分叉
enum class Kind { Gif, Video };

// 「暂停 / 继续」：录制中、已暂停时为真（GIF 和视频都能暂停，录制辅助设计文档 5.2），其余都是假。
// kind 只是让调用处读起来是「哪一种流程能不能暂停」，两种同一套状态。纯函数
bool canPause(State state, Kind kind);

// 暂停热键在各状态下做什么：录制中按下是暂停，暂停中按下是继续，其余状态什么都不做。纯函数
enum class PauseHotkeyAction { None, Pause, Resume };
constexpr PauseHotkeyAction pauseHotkeyAction(State state) {
    return state == State::Recording ? PauseHotkeyAction::Pause
                                     : state == State::Paused ? PauseHotkeyAction::Resume : PauseHotkeyAction::None;
}

// 录制的已录时长：墙钟减去一共暂停了多久。pausedSince 非零表示现在正暂停着，算到那一刻为止。
// now 不大于 started（时钟回拨之类）按 0 算；暂停开始得比 started 还早的那一段不计。纯函数
ULONGLONG elapsedExcludingPauses(ULONGLONG started, ULONGLONG pausedTotal, ULONGLONG pausedSince, ULONGLONG now);

// ---- 主窗口的三个标签页 ----

// 主窗口里设置的三个页：视频、GIF、通用（保存到、两个复选框、截图热键、白板热键、贴图热键、暂停、
// 画图按键、启动、鼠标、按键、截图（放大镜））。
// 顺序就是标签从左到右的顺序
enum class Page { Video, Gif, Common };
// 录哪一种就显示哪一种的页；通用没有对应的 Kind
constexpr Page pageFor(Kind kind) { return kind == Kind::Gif ? Page::Gif : Page::Video; }

// 下面都是 96 DPI 下的像素，按窗口的 DPI 换算是调用方的事
constexpr int kMainPageTop96 = 170;   // 每一页第一行的 y：三页的行都从这里起，行号就是它在页里的序号
constexpr int kMainRowHeight96 = 40;
constexpr int kMainStatusLine96 = 18;  // 状态行一行的高。状态行的话折出来几行（显式的换行和自己折的都算），窗口就留几行
// 每页几行：视频（帧率、缩放、画质、声音、热键）、GIF（帧率、缩放、热键）、
// 通用（保存到、复选框、截图热键、白板热键、贴图热键、暂停、画图按键、启动、鼠标、按键、截图、语言）
constexpr int pageRowCount(Page page) { return page == Page::Gif ? 3 : page == Page::Common ? 12 : 5; }
// 每页的客户区高（宽固定 560）：页的最后一行下面 10 是分隔线，再 10 起是状态行（statusLines 行），再 20 到底边
constexpr int pageClientHeight(Page page, int statusLines) {
    const int pageBottom = kMainPageTop96 + pageRowCount(page) * kMainRowHeight96;
    return pageBottom + 10 + 10 + statusLines * kMainStatusLine96 + 20;
}
// 老写法：真是两行、假是一行（测试和 ui_smoke 里量页面高的地方在用）
constexpr int pageClientHeight(Page page, bool statusTwoLines) {
    return pageClientHeight(page, statusTwoLines ? 2 : 1);
}
// 一段文字在 width 像素宽里按静态控件（SS_LEFT）的规矩折行之后占几行：显式的换行各算一行，一句太长自己折出来的
// 也算；空文字算一行；量不了（DC 不对、宽度不是正数）返回 1。和控件用的是同一个 GDI 调用，字体由调用方选进 dc
int wrappedLineCount(HDC dc, const wchar_t* text, int width);
// 页里第 row 行的 y。三页的行都从同一个 y 起，所以和是哪一页无关（参数留着，调用处读起来是「哪一页的第几行」）
constexpr int pageRowTop96(Page, int row) { return kMainPageTop96 + row * kMainRowHeight96; }
// 标签能不能点：能开始录制的时候才能（倒计时、录制、另存为、生成、失败里都变灰）
inline bool pageSwitchable(State state) { return actionEnabled(state, Action::SelectAndRecord); }

// 画质的四档预设，也就是设置文件里 video_quality 的取值；0 是「自定义」
constexpr int kQualityCustom = 0;
constexpr int kQualitySmall = 1;     // 体积小
constexpr int kQualityBalanced = 2;  // 平衡
constexpr int kQualityHigh = 3;      // 画质高
constexpr int kQualityUltra = 4;     // 极高

// 和预设有关的三个编码参数
struct VideoRate {
    int bitrate = 0;     // 目标平均码率，bit/s
    int maxBitrate = 0;  // 码率上限，bit/s
    int gopSeconds = 2;  // 关键帧间隔，秒
};

// 输出画面的尺寸：选区按百分比缩放（同 scaledSize），再向下取偶（H.264 的 4:2:0 采样要求每边是偶数）。纯函数
void videoSize(int width, int height, int percent, int* outWidth, int* outHeight);

// 一档预设换算出的三个值（设计文档第 5 节）。纯函数
VideoRate presetRate(int quality, int width, int height, int fps);

// 「自定义」的三个值（「高级…」里填的数，码率的单位是 kbit/s）。纯函数
VideoRate customRate(int width, int height, int fps, int bitrateKbps, int maxBitrateKbps, int gopSeconds);

// 补帧规则（设计文档 4.2）。纯函数
long long framesToFill(long long previousTick, long long tick, int fps);

// 卡片投影的不透明度（0–255）。distance16 是离卡片边缘的距离，单位 1/16 像素，负数（在卡片里面）按 0 算。
// 投影是 18% 不透明的 #0A121A：贴着边缘盖住一半（23），向外按 (1 - d/10)² 变淡，10 像素以外是 0。
// 纯函数，theme 的投影小图按它算
int shadowAlpha(int distance16);

void formatSize(unsigned long long bytes, wchar_t* text, size_t textChars);   // 如 5.3 MB
// 如 01:02；到了一小时是 1:02:03（播放器的时间那一行）。四舍五入到秒
void formatDuration(long long milliseconds, wchar_t* text, size_t textChars);

// ---- 播放器的状态机（设计文档 7.2、7.3）。纯逻辑：不解码、不开窗口 ----

// 位置、时长是秒；时刻（now）是毫秒（GetTickCount64 那样只往上走的数）。
// 播放中 position 是 clockMs 那一刻的位置，之后按倍速走；停着时 position 就是停住的位置
struct Playback {
    bool playing = false;   // 正在播放
    bool ended = false;     // 停在结尾：再播放是从头
    double duration = 0;    // 总时长。文件里没写的是 0
    double speed = 1;       // 倍速：1、2、4
    double position = 0;
    long long clockMs = 0;
    double shown = 0;       // 画面上那一帧的时刻
    double step = 0;        // 画面上那一帧在文件里停多久（按最近相邻的两帧估的）；0 是还不知道
};

// 打开时的样子：停在第一帧，不自动播放。duration 是文件的时长，负数、NaN 按 0 算
void playbackOpen(Playback* playback, double duration);
// 现在的位置。播放中按时钟算，但不超过画面上那一帧的末尾——下一帧还没解出来时，时间不跑到画面前面去
double playbackPosition(const Playback* playback, long long nowMs);
// 一帧（时刻是 frame）该显示的时刻。只在播放中有意义；已经是过去的时刻说明它晚了
long long playbackDueMs(const Playback* playback, double frame);
// 显示了一帧。它比该显示的时刻晚 40 毫秒以上（解码跟不上时钟）时把起点挪到它上面、从它往下走，
// 时间始终和画面一致。相邻的两帧（相差不超过半秒）拿来估一帧停多久
void playbackShown(Playback* playback, long long nowMs, double frame);
// 播放 / 暂停。停在结尾时再播放是从头：返回真，调用方要让解码器跳到开头
bool playbackToggle(Playback* playback, long long nowMs);
// 暂停，位置停在现在
void playbackPause(Playback* playback, long long nowMs);
// 跳到 target：夹在开头和结尾之间（NaN、负数按开头）。播放或暂停不变。返回实际的目标
double playbackSeek(Playback* playback, double target, long long nowMs);
// 换倍速（1、2、4）：现在的位置不变
void playbackSetSpeed(Playback* playback, double speed, long long nowMs);
// 到结尾了：正在播放，解码器交不出帧了（noMoreFrames），画面上这一帧停够了它该停的时间
bool playbackPastEnd(const Playback* playback, long long nowMs, bool noMoreFrames);
// 停在结尾：不再播放，位置是时长（文件里没写时长的就是最后一帧的时刻）
void playbackFinish(Playback* playback);
// 拖进度条时的节流：距上一次跳转满了 100 毫秒才再跳一次
bool playbackSeekDue(long long lastSeekMs, long long nowMs);
// 有声音时的同步（「录视频的声音」设计文档 6.3）。播放中，画面时钟（nowMs 这一刻在 playbackPosition）和
// 声音对不上：声音已经走到了 audioSeconds（秒）。两者差 40 毫秒以上就把时钟挪到声音上——从 nowMs 起从
// audioSeconds 往下走，返回真；不到 40 毫秒不动。没有声音可对（audioSeconds 是 NaN、负数）、不是播放中
// 都不动，返回假
bool playbackFollow(Playback* playback, long long nowMs, double audioSeconds);

// ---- 声音的时间轴（「录视频的声音」设计文档 4.3）。纯逻辑：不碰设备 ----

// 一个采到的包放到时间轴上的哪儿（帧）。measured 是按包上的时刻算出来的位置（帧，带小数）；end 是这一路上
// 一个包在时间轴上的末尾，seen 为假表示这一路还没来过包。
// 包上的时刻有零点几毫秒的抖动（开发机上量到麦克风 ±7 帧、环回 −38 到 +43 帧），每个包都按自己的时刻放，
// 包和包之间就会隔三差五地插进或丢掉几十个样本。所以和上一个包的末尾差不到 kAudioSnapFrames 就算连着的，
// 接着上一个包放；差得更多才是真的空了一段（环回没放音）或者时间轴重新对齐了（卡顿之后），按量到的放。
// 第一个包按量到的放
constexpr long long kAudioSnapFrames = 256;
long long audioPacketStart(bool seen, long long end, double measured);

// 把一个采到的声音包放到时间轴上。时间轴的单位是帧（48 kHz 下就是一个样本）；包有 frames 帧、channels 路
// （交错的浮点，正常在 ±1 以内），第一个样本在时间轴的 start。现在轮到时间轴上的 [pos, to)：
//   包的开头在 pos 后面：中间那一段是静音，填 0 往后走；
//   包的开头在 pos 前面：重叠的那一段丢掉，从 pos 接上；
//   写到 to 为止，包里剩下的留到下一次；
//   整包都在 pos 前面：全丢。
// out 指向时间轴上 pos 那一帧（交错的浮点，channels 路）。返回时间轴往前走了几帧；*used 是包里用掉的帧数
// （含丢掉的重叠），可以为空。pos >= to、frames <= 0 时什么都不做
int placeAudio(float* out, int channels, const float* packet, long long start, int frames, long long pos,
               long long to, int* used);

// 时间轴上的一个声音包（见 placeAudio）：记着它还剩什么——data 是剩下的头一个样本（交错的浮点），start 是它
// 在时间轴上的位置（帧），frames 是还剩几帧
struct SoundPacket {
    const float* data = nullptr;
    long long start = 0;
    int frames = 0;
};

// placeAudio 的另一种用法：放完这一段，包用掉的部分从 packet 上扣掉（data、start、frames 一起往前挪），剩下的
// 下一次接着放。放了一半的包不能又从头放（audiocap 的 produceTrack 出过：窗口切在包中间，下一段把这个包的
// 前半截重放了一遍）。out、channels、pos、to 和 placeAudio 相同；返回时间轴往前走了几帧
int placeSoundPacket(float* out, int channels, SoundPacket& packet, long long pos, long long to);

// 混音：trackCount 条时间轴上的样本（交错的浮点，每条 frames 帧、channels 路）同一时刻相加，超出 ±1 的
// 夹住，乘 32767 四舍五入成 16 位写进 out（交错）。一条都没有（trackCount 是 0）out 全是 0
void mixAudio(short* out, const float* const* tracks, int trackCount, int channels, int frames);

// 把一幅 width × height 的画面放进 maxWidth × maxHeight 的框里：放得下就原样，否则等比缩小到刚好放得下
// （千分比，整数运算），两条边都不会缩到 0。预览窗和播放器定画面显示多大用。宽、高、框的宽、高不是正数的按 1 算。纯函数
void fitInside(int width, int height, int maxWidth, int maxHeight, int* outWidth, int* outHeight);
// 把一幅 width × height 的画面等比缩放到刚好放进 boxWidth × boxHeight 的框里：比原来小就缩小，大就放大
// （预览窗、播放器拉开、最大化之后画面怎么显示）。框只比画面差一两个像素时不缩放——那是刚打开、换了 DPI 之后
// 客户区算出来的零头，为它缩一下反而把 1:1 的画面弄糊了。两条边都不会缩到 0，不是正数的按 1 算。纯函数
void fitArea(int width, int height, int boxWidth, int boxHeight, int* outWidth, int* outHeight);

// ---- 选区器的纯逻辑 ----

// 窗口点选：candidates 是光标下按 z 顺序（从上到下）排好的候选窗口矩形，screen 是虚拟屏幕，
// monitor 是光标所在显示器的整屏矩形。onDesktop 为真表示光标落在了桌面或任务栏上。
// 取第一个包含光标、并且夹到屏幕内后不小于 minSize 的候选（太小的跳过，看下一个）；
// 是桌面 / 任务栏、或者没有合适的候选时选整个显示器。
bool pickRegion(const RECT* candidates, int count, POINT cursor, bool onDesktop, RECT screen,
                RECT monitor, int minSize, RECT* out);

// 控制块（宽 blockW、高 blockH）的位置：贴在选区右下角内侧、留出 margin；超出 bounds 就往里挪，
// 保证整个控制块落在 bounds 内。
POINT placeControlBlock(RECT selection, int blockW, int blockH, int margin, RECT bounds);

// 光标落在这些类名的窗口上时当作点在了桌面或任务栏上：预选区是整个显示器。
bool isDesktopClass(const wchar_t* className);
// 提示、阴影这类附属窗口不算可选的窗口。
bool isAuxiliaryClass(const wchar_t* className);

// ---- 输出文件 ----

// 生成不重名的输出路径 <directory>\<prefix>_YYYYMMDD_HHMMSS.<扩展名>；同一秒已经有同名文件时追加 _2 … _999。
// extension 是不带点的扩展名（L"gif"、L"mp4"、L"png"），prefix 默认 L"rec"（截图传 L"shot"）。
// directory 可以带也可以不带结尾的反斜杠，目录可以还不存在。extension 或 prefix 为空、到 _999 仍重名或路径超长时返回 false。
bool buildOutputPath(const wchar_t* directory, const SYSTEMTIME& now, const wchar_t* extension,
                     wchar_t* path, size_t pathChars, const wchar_t* prefix = L"rec");

// 目录不存在就创建（只建最后一级）。它是目录（已有的或刚建的）返回 true；
// 同名的是个文件、或者建不出来，返回 false。
bool ensureDirectory(const wchar_t* directory);

// 试探能不能在 path 新建文件：能就立刻删掉试探出来的空文件并返回 true。
bool canCreateFile(const wchar_t* path);

// ---- 系统相关的小工具 ----

// 日志文件：%LOCALAPPDATA%\XRec\log.txt。启动时超过 1 MB 就清空重来。
void logOpen();
void logPrint(const char* line);  // 追加一行（UTF-8，自动补换行）
const wchar_t* logPath();

// 主显示器在虚拟屏幕坐标里的矩形（左上角恒为 0,0）。
bool primaryMonitorRect(RECT* rect);

// rect 所在（或离它最近）的显示器的信息。
bool monitorFromRect(RECT rect, MONITORINFO* info);
// 点所在（或离它最近）的显示器的整屏矩形。
bool monitorRectAt(POINT point, RECT* rect);

// 动态切换窗口是否出现在屏幕抓取结果里（Win10 2004 及以上）。返回是否设置成功。
// 只对显示在屏幕上的窗口调：对藏着的窗口调过之后（哪怕设回普通），归它所有的窗口一显示，系统会把这个藏着的
// 窗口画成一个只有标题栏的空框（开发机的 Windows 11 26300 上复现过，见 app.cpp 的 setMainCaptureExcluded）
bool setCaptureExcluded(HWND window, bool excluded);
// 让窗口不出现在屏幕抓取结果里（Win10 2004 及以上）。返回是否设置成功。
bool excludeFromCapture(HWND window);
// 这台系统支不支持把窗口排除出抓屏：拿一个一次性的小窗口去试，不动调用方的窗口。
bool captureExclusionSupported();
// 切换抓屏排除属性或显隐后等待 DWM 完成合成，避免紧随其后的抓屏拍到旧画面。
void waitCaptureAffinityApplied();

// UTF-8 转宽字符（ffmpeg 的错误信息、日志都是 UTF-8）。
void utf8ToWide(const char* utf8, wchar_t* text, size_t textChars);

// ---- 判断「另存为」是不是用户关的 ----

// 系统最近一次键盘 / 鼠标输入的时刻（与 GetTickCount64 同一口径）。取不到时返回 0。
long long lastInputTick();

// 「另存为」返回了取消。openedInput 是它打开那一刻的 lastInputTick()。
// 到它关闭时这个值都没有变化，说明期间用户没有碰过键盘和鼠标——那它就不是用户关的，
// 而是被别的程序关掉的（例如弹窗拦截软件按程序名关它的对话框）。
bool closedWithoutUserInput(long long openedInput, long long closedInput);

// 某个 DPI 下的界面字体（系统消息字体按 DPI 放大）。字体由 util 统一保管，不需要也不应该销毁。
// 取不到时返回 nullptr。
HFONT messageFont(UINT dpi);
// 同上，只是字号换成 pixels（96 DPI 下的像素数），粗细由 bold 决定；grayscale 为真时用灰度抗锯齿
// （ANTIALIASED_QUALITY，白板文字框用，设计文档 6.4）。给兜底的 GDI 画法和测试对照用：
// theme 里的字就是用这份字体由 GDI 画的，量宽度也按它量
HFONT messageFont(UINT dpi, int pixels, bool bold, bool grayscale = false);
// 系统界面字体（消息字体）的逻辑字体描述，字号是系统 DPI 下的。取不到返回 false
bool messageFontLogic(LOGFONTW* logic);

// ---- 堆上的对象 ----

namespace detail {
void* allocObject(size_t size);
void freeObject(void* memory) noexcept;
}

// 在堆上构造一个对象并转发构造参数，内存不够时返回 nullptr。
// 不走全局 operator new：那样会把 C++ 运行库（msvcp140.dll）拉进程序。
// 构造出来的对象必须用 destroy() 销毁，不能 delete——两边用的堆不同。
template <typename T, typename... Args>
T* construct(Args&&... args) {
    void* memory = detail::allocObject(sizeof(T));
    return memory ? new (memory) T(static_cast<Args&&>(args)...) : nullptr;
}

template <typename T>
void destroy(T* object) noexcept {
    if (object) {
        object->~T();
        detail::freeObject(object);
    }
}

}  // namespace util
