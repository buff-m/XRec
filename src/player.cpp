#include "player.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "app.h"
#include "audioout.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"
#include "viddec.h"

namespace player {

namespace {

constexpr wchar_t kPlayerClass[] = L"xrec_Player";
// 快退、快进和「静音」按钮的窗口文字按当前语言查 i18n（PlayerBack5s / PlayerForward5s / PlayerMute）。
// 清新风格的画法里只画图标、不画字；文字是给 Direct2D 用不了时的系统按钮看的（读屏软件读的也是它）
// 「播放 / 暂停」按钮的窗口文字：Direct2D 用不了、按钮保持系统样式时显示的就是它；画清新风格时按它决定画三角还是竖条
constexpr wchar_t kPlayLabel[] = L"▶";
constexpr wchar_t kPauseLabel[] = L"❚❚";
// 声音（「录视频的声音」设计文档 6.3）：一拍取一块 50 毫秒（按文件自己的采样率算）；设备的队列最多存 320 毫秒，
// 刚接上那一拍最多交到「位置 + 300」（几块 50 的加上不满的那一块），稳态下排着的不超过「位置 + 250 + 50 − 延迟」；
// 取之前先问设备还收得下几帧；等设备放到听得见的地方，最多等 kSoundStartTimeoutMs
constexpr int kSoundBlockMs = 50;
constexpr int kSoundAheadMs = 250;
constexpr int kSoundStartTimeoutMs = 500;
// 解码线程 → 窗口：文件解开了（lParam 是 1）或者解不开（0）。wParam 是播放器的编号（见 announce）
constexpr UINT kMsgOpened = WM_APP + 22;
constexpr UINT_PTR kTimerTick = 1;       // 出画面、刷时间和进度条
constexpr UINT_PTR kTimerAutoClose = 2;  // 复制成功后自动关窗
constexpr int kTickMs = 10;
constexpr int kAutoCloseMs = 600;

enum { kQueuedMax = 4, kSlots = kQueuedMax + 1 };  // 就绪队列最多 4 帧，另有 1 个槽放画面上那一帧

}  // namespace

// 播放条上图标按钮的画法（paintTransport）要的上下文：哪个播放器、画的是哪一个按钮（命令 ID）
struct TransportIcon {
    Player* player = nullptr;
    int command = 0;
};

struct Slot {
    unsigned char* pixels = nullptr;  // 一帧（BGRX，sourceWidth × sourceHeight）。空：还没分
    double time = 0;  // 这一帧在文件里的时刻（秒）
    LONG serial = 0;  // 解它的时候跳转的编号是几（Player::seekSerial_）。界面线程请求了新的跳转之后，
                      // 旧编号的帧还没显示过的都不要了：它们是别的位置的，不能顶替目标那一帧显示出来
};

// 一个槽现在归谁：Free 谁都能拿；Filling 解码线程正在往里写；Queued 排在就绪队列里；Showing 画面上那一帧
enum SlotUse { Free = 0, Filling = 1, Queued = 2, Showing = 3 };

struct Player {
    HWND window = nullptr;
    HWND owner = nullptr;
    HWND timeLabel = nullptr;  // 播放条右边的「已播放 / 总时长」
    HWND meta = nullptr;       // 信息行：「宽 × 高 · 帧率 · 时长 · 文件大小」；有要说的（解不开、复制失败的原因）就写它
    HWND pathLabel = nullptr;  // 文件路径（过长时控件自己在中间加 …，文件名留到最后）
    HWND backButton = nullptr;
    HWND playButton = nullptr;
    HWND forwardButton = nullptr;
    HWND muteButton = nullptr;  // 「静音」（文件带声音时才有），在播放条的右端、时间的右边
    HWND copyButton = nullptr;
    HWND reRecordButton = nullptr;
    HWND folderButton = nullptr;
    preview::CopyState copy = preview::CopyState::Normal;
    RECT region = {};     // 这次录制的区域：决定窗口在哪块显示器上
    RECT imageRect = {};  // 画面在客户区里的位置
    RECT barRect = {};    // 进度条的轨道
    int toolsTop = 0;     // 工具条那一行的上沿
    int sourceWidth = 0;  // 画面的尺寸（像素）。0：还没解出来，或者解不开
    int sourceHeight = 0;
    int showWidth = 0;    // 画面显示出来的大小（刚打开、放得下时等于画面的尺寸；窗口拉开、最大化之后跟着画面区变）
    int showHeight = 0;
    double duration = 0;  // 文件的时长（秒）。没写的是 0
    double fps = 0;       // 文件的帧率。没写的是 0
    unsigned long long fileBytes = 0;
    LONG id = 0;  // 这个播放器的编号：解码线程投来的消息带着它，别的播放器的旧消息对不上号
    util::Playback clock;  // 播放 / 暂停、位置、倍速
    bool ready = false;            // 窗口已经显示出来了（第一帧解出来了，或者知道解不开）
    bool broken = false;           // 解不开、或者解到一半出错：画面处写「无法播放」，播放控件不能点
    bool dragging = false;         // 正拖着进度条
    bool resumeAfterDrag = false;  // 拖动之前在播放：松开后接着放
    bool pendingSeek = false;      // 请了解码线程跳转，目标那一帧还没显示出来（停着时靠它把那一帧显示出来）
    bool seekOwed = false;         // 拖动时有一次跳转被节流掉了：到了能跳的时候补上（鼠标停住就不再有移动的消息）
    long long lastSeekMs = 0;      // 上一次请解码线程跳转的时刻（拖动时节流）
    wchar_t timeText[32] = {};     // 时间那一行现在显示的文字（变了才去改控件）
    int thumbX = -1;               // 进度条上的圆点现在在哪儿（变了才重画）
    wchar_t path[MAX_PATH] = {};
    wchar_t note[200] = {};  // 解不开的原因（ffmpeg 的报错、内存不足）
    wchar_t lostNote[200] = {};  // 录的时候声音出的事（麦克风中途断开……），写在信息行上；空：没有
    // ---- 声音（「录视频的声音」设计文档 6.3）。前三个由解码线程在报告「解开了」之前定好，界面线程之后只读 ----
    bool hasSound = false;  // 文件里有能解的声音
    int soundRate = 0;      // 采样率、声道数
    int soundChannels = 0;
    viddec::Reader* reader = nullptr;  // 解码线程手里的解码器，界面线程只拿它取声音。两边都在 lock 里碰；解码线程退出时先在锁里清掉它再关
    volatile LONG seekDone_ = 0;       // 解码线程做完的那一次跳转的编号（Interlocked）。界面线程等它对上 seekSerial_ 才接声音
    audioout::Output* sound_ = nullptr;  // 出声设备：解码线程开好了放进来。两边都原子地把它换走，谁换到谁关，只关一次
    bool soundTried = false;    // 解码线程：出声设备试过一次了（开不出来不再重试）。只有解码线程碰
    short* soundBuffer = nullptr;  // 取声音用的一块（50 毫秒 × 声道数），opened 时分、最后收尾时放
    // 下面这些只有界面线程碰
    int soundBlockFrames = 0;     // 一块 50 毫秒的帧数（按文件自己的采样率算，opened 时定）
    bool muted = false;           // 「静音」按下了：声音照样取走丢掉，画面时钟自己走
    bool soundJoined = false;     // 接上了：解码器那边的声音从 soundStart 起都交给了设备
    bool soundStarting = false;   // 接上了，在等设备放到听得见的地方再起画面时钟
    double soundStart = 0;        // 交给设备的第一帧在文件里的时刻（秒）
    long long soundSent = 0;      // 接上之后交给了设备几帧
    long long soundStartTick = 0; // soundStarting 是从哪一刻（GetTickCount64）等起的
    wchar_t metaText[160] = {};  // 信息行的元信息
    wchar_t noteLine[260] = {};   // 写在信息行上的说明：「…，无法播放。」；空串：没有
    bool noteIsError = false;     // 信息行上现在写的是出错的原因（红字）
    TransportIcon icons[4] = {};  // 播放条上三个图标按钮和「静音」的画法要的：哪个播放器、哪个按钮
    preview::detail::ToolIcon toolIcons[3] = {};  // 工具条上三个图标按钮的画法要的：哪个按钮、复制的结果
    HWND tips = nullptr;  // 悬停提示控件（归窗口所有）
    // ---- 下面是两条线程共用的。带 lock 的字段要在临界区里碰；名字带下划线的：写用 Interlocked，读是 volatile 读 ----
    CRITICAL_SECTION lock = {};
    HANDLE wake = nullptr;  // 自动复位的事件：队列空出位置了、有新的跳转、要停了
    HANDLE thread = nullptr;
    volatile LONG stop_ = 0;  // 该退出了（destroy() 立的）。线程靠它知道窗口还在不在
    volatile LONG refs_ = 2;  // 这个对象还被几方拿着：解码线程一方、窗口（destroy()）一方。谁最后放掉谁释放
                              // （decodeThread 的末尾、destroy()）。放引用是各自最后一次碰这个对象
    volatile LONG seekSerial_ = 0;  // 界面线程每请求一次跳转加 1
    double seekTarget = 0;          // 最近一次跳转的目标（秒）。先写它，再让 seekSerial_ 加 1
    HWND notify_ = nullptr;         // 解码线程往这个窗口投消息。窗口收掉之前先把它清空（在临界区里）
    Slot slot[kSlots];
    unsigned char use[kSlots] = {};
    int queue[kQueuedMax] = {};  // 排着队的槽的编号：从 head 起共 queued 个
    int queued = 0;
    int head = 0;
    int showing = -1;  // 画面上那一帧在哪个槽里（-1：还没有）。解码线程不碰这个槽
    bool eof = false;    // 解到结尾了
    LONG eofSerial = 0;  // 是在哪一次跳转之后解到的：对不上现在的编号就不算数（那是上一个位置的结尾）
};

Player* g_player = nullptr;  // 同一时刻最多只有一个播放器（preview::show 开新的之前先关掉旧的）
LONG g_lastId = 0;           // 开过的播放器的个数，给每一个编号
volatile LONG g_decoders = 0;  // 还在跑的解码线程的个数（waitForDecoder 等它到 0）

namespace {

LRESULT CALLBACK playerProc(HWND, UINT, WPARAM, LPARAM);
void layout(Player* p, bool center);
void arrange(Player* p);
void opened(Player* p, bool ok);
void setCopyState(Player* p, preview::CopyState copy);
void refreshInfo(Player* p);

// ---- 解码线程 ----

// 把出声设备从 sound_ 里换走（换走之后别人就拿不到了）。可能返回空：还没开好，或者已经被另一边取走了
audioout::Output* takeSoundDevice(Player* p) {
    return (audioout::Output*)InterlockedExchangePointer((void* volatile*)&p->sound_, nullptr);
}

// 出声设备：解码线程第一次闲下来（就绪队列满了）时开。慢（开发机上 150–1300 毫秒），不能在界面线程上开；窗口
// 这时已经开出来了。开好了交给窗口（sound_）；开完发现窗口已经收掉了（destroy 可能已经来取过、也可能还没有）
// 就自己取回来关掉。两边都是原子地「换走」，谁换到谁关，只关一次。开不出来记一条日志，当没有声音，不再重试
void openSound(Player* p) {
    p->soundTried = true;
    if (!p->hasSound || p->stop_) return;
    audioout::Output* output = audioout::open(p->soundRate, p->soundChannels);
    if (!output) {
        util::logPrint("player: cannot open the sound output, playing without sound");
        return;
    }
    InterlockedExchangePointer((void* volatile*)&p->sound_, output);
    if (p->stop_) audioout::close(takeSoundDevice(p));
}

// 解码线程问「还继续吗」时带着的：哪个播放器、正在做的是哪一次跳转
struct SeekContext {
    Player* player;
    LONG serial;
};

// 跳转做到一半又来了新的目标（编号变了），或者该退出了：半路停下，回去处理最新的
bool stillSeeking(void* context) {
    SeekContext* seek = (SeekContext*)context;
    return seek->player->stop_ == 0 &&
           InterlockedCompareExchange(&seek->player->seekSerial_, 0, 0) == seek->serial;
}

// 解码线程告诉窗口「文件解开了」（ok）或者「解不开」。窗口已经收掉了就什么也不发。
// wParam 带着播放器的编号：窗口销毁之后它的句柄可能被紧接着新开的播放器原样接着用，
// 这条消息要是在那之后才被取到，编号对不上就不算
void announce(Player* p, bool ok) {
    HWND window = nullptr;
    EnterCriticalSection(&p->lock);
    window = p->notify_;
    LeaveCriticalSection(&p->lock);
    if (window) PostMessageW(window, kMsgOpened, (WPARAM)p->id, ok ? 1 : 0);
}

// 排着队的帧都不要了（画面上那一帧留着：新的来之前还显示它），「到结尾了」也作废（要重新解到才知道）。
// 调用方拿着 lock
void dropQueuedLocked(Player* p) {
    while (p->queued > 0) {
        p->use[p->queue[p->head]] = Free;
        p->head = (p->head + 1) % kQueuedMax;
        --p->queued;
    }
    p->eof = false;
}

// 两条线程最后收尾的那一方调用（线程自己退出了，或者 destroy()）：帧、临界区、事件
void releaseShared(Player* p) {
    for (int i = 0; i < kSlots; ++i) {
        if (p->slot[i].pixels) util::detail::freeObject(p->slot[i].pixels);
        p->slot[i].pixels = nullptr;
    }
    util::detail::freeObject(p->soundBuffer);  // 取声音的那一块（可能没分过）
    p->soundBuffer = nullptr;
    DeleteCriticalSection(&p->lock);
    if (p->wake) CloseHandle(p->wake);
    p->wake = nullptr;
}

// 解码线程：打开文件，然后一直往前解，把帧填进就绪队列；界面线程请求跳转时就跳。
// 退出的收尾见 destroy()：窗口先被收掉的话，这个对象由这里释放
DWORD WINAPI decodeThread(LPVOID parameter) {
    Player* p = (Player*)parameter;
    viddec::Info info;
    viddec::Backend backend = viddec::Backend::None;
    char error[512] = {};
    viddec::Reader* reader = nullptr;
    const bool started = p->stop_ == 0;  // 窗口在这个线程跑起来之前就被收掉了：什么都不做
    bool ok = started;
    bool decoding = false;  // 进了解码的循环：之后出的错，原因在 error 里
    bool reported = false;  // 向窗口报告过「解开了」：第一帧排进队列之后才报告（见循环里）
    if (ok) reader = viddec::open(p->path, false, &backend, &info, error, sizeof(error));
    ok = ok && reader != nullptr;
    if (ok) {  // 界面线程取声音要用它：在锁里放进去（报告「解开了」之前，界面线程这时还不会来取）
        EnterCriticalSection(&p->lock);
        p->reader = reader;
        LeaveCriticalSection(&p->lock);
    }
    if (ok) {  // 帧的缓冲按画面的尺寸分。内存不够也按「解不开」处理
        const size_t bytes = (size_t)info.width * info.height * 4;
        for (int i = 0; i < kSlots && ok; ++i) {
            p->slot[i].pixels = (unsigned char*)util::detail::allocObject(bytes);
            ok = p->slot[i].pixels != nullptr;
        }
        if (ok) {  // 分配失败时按「解不开」处理：画面的尺寸、时长不留下来（同解不开的文件），占位块和元信息（只有文件大小）才对得上
            p->sourceWidth = info.width;
            p->sourceHeight = info.height;
            p->duration = info.duration > 0 ? info.duration : 0;
            p->fps = info.fps;
            p->hasSound = info.audio;
            p->soundRate = info.audioRate;
            p->soundChannels = info.audioChannels;
        }
    }
    if (!ok && started) {  // 没开始跑就收掉的不记：没有原因可记
        char log[MAX_PATH * 3 + 96] = {};
        snprintf(log, sizeof(log), "player: cannot open the file (%s)", reader ? "out of memory" : error);
        util::logPrint(log);
        if (reader) {
            wcsncpy_s(p->note, i18n::tr(i18n::Id::PlayerOutOfMemory), _TRUNCATE);
        } else {
            util::utf8ToWide(error, p->note, 200);
        }
    }
    // 「解开了」不在这里报告：等第一帧排进队列之后（循环里）才报告。界面线程收到报告就开窗，
    // 开窗之前要把第一帧放上去（opened）；报告来早了第一帧还没解出来，窗口会先出一块空的
    LONG handled = InterlockedCompareExchange(&p->seekSerial_, 0, 0);
    while (ok && !p->stop_) {
        decoding = true;
        SeekContext context{p, InterlockedCompareExchange(&p->seekSerial_, 0, 0)};
        if (context.serial != handled) {  // 新的一次跳转
            EnterCriticalSection(&p->lock);
            dropQueuedLocked(p);
            LeaveCriticalSection(&p->lock);
            const double target = p->seekTarget;  // 编号已经变了，目标一定写好了（requestSeek 先写目标再加编号）
            const int result = viddec::seek(reader, target, &stillSeeking, &context, error, sizeof(error));
            handled = context.serial;  // 半路被更新的目标顶掉时返回 0：这个编号已经不是最新的了，回到开头重新看
            if (result > 0) InterlockedExchange(&p->seekDone_, context.serial);  // 这一次跳转做完了：界面线程等的就是它
            if (result < 0) {
                ok = false;
                break;
            }
            continue;
        }
        int index = -1;
        EnterCriticalSection(&p->lock);
        if (!p->eof && p->queued < kQueuedMax) {
            for (int i = 0; i < kSlots && index < 0; ++i) {
                if (p->use[i] == Free) {
                    p->use[i] = Filling;
                    index = i;
                }
            }
        }
        LeaveCriticalSection(&p->lock);
        if (index < 0) {  // 队列满了，或者到结尾了：等界面线程取走一帧、请求跳转，或者要停了
            if (!p->soundTried) openSound(p);  // 第一次闲下来：开出声设备（慢；窗口已经开出来了，解码线程这时本来就没事做）
            WaitForSingleObject(p->wake, 50);
            continue;
        }
        double time = 0;
        const int got = viddec::nextFrame(reader, p->slot[index].pixels, &time, error, sizeof(error));
        EnterCriticalSection(&p->lock);
        if (got == 1) {  // 解出来了：排进队列，记下它的时刻和它属于哪一次跳转
            p->slot[index].time = time;
            p->slot[index].serial = context.serial;
            p->use[index] = Queued;
            p->queue[(p->head + p->queued) % kQueuedMax] = index;
            ++p->queued;
        } else {  // 到结尾了（0），或者出错（-1）：这个槽空出来
            p->use[index] = Free;
            p->eof = got == 0;
            p->eofSerial = context.serial;
        }
        LeaveCriticalSection(&p->lock);
        if (!reported && got >= 0) {
            // 第一帧排进队列了才报告「解开了」：界面线程收到时第一帧一定在，窗口显示出来之前就把它放上去。
            // 一帧都没有的文件（got 是 0）也照样开窗
            reported = true;
            announce(p, true);
        }
        if (got < 0) {
            ok = false;
            break;
        }
    }
    // 界面线程从此取不到它了：先在锁里清掉，再关（关要几十毫秒，所以不放在界面线程上）
    EnterCriticalSection(&p->lock);
    p->reader = nullptr;
    LeaveCriticalSection(&p->lock);
    if (reader) viddec::close(reader);
    if (!ok && p->stop_ == 0) {
        if (decoding) {  // 进了解码的循环才出错的（第一帧就解不出来，或者解到一半）：原因在 error 里。
            // 没进过循环的（解不开、内存不足）原因在线程开头记下了，这里 error 是空的，不能拿它把原因盖掉
            char log[640] = {};
            snprintf(log, sizeof(log), "player: decoding failed (%s)", error);
            util::logPrint(log);
            util::utf8ToWide(error, p->note, 200);
        }
        announce(p, false);
    }
    // 放掉这条线程的那一份引用。窗口已经收掉了的话这边就是最后一份，由这里收尾（帧、临界区、事件、对象）；
    // 放引用是这条线程最后一次碰这个对象，所以最后放的那一方动它的时候另一边已经不碰了。
    // （原来是两边各立一面旗、再看对方的旗，见到就释放：两边都见到对方的旗时会释放两次。）
    if (InterlockedDecrement(&p->refs_) == 0) {
        HANDLE self = p->thread;
        releaseShared(p);
        util::destroy(p);
        CloseHandle(self);
    }
    InterlockedDecrement(&g_decoders);  // 最后一句：waitForDecoder 见到 0，线程的事就都做完了
    return 0;
}

// ---- 界面线程 ----

int scaled(const Player* p, int value) { return preview::detail::scaled(p->window, value); }

// 把画面上那一帧画到 dc 上。(originX, originY) 是 dc 的原点在客户区里的位置（往一块内存位图上画时它不是 0）。
// 显示的大小和画面一样时是原样拷贝：哪一档都一样，用最快的 COLORONCOLOR。要缩小时一律 HALFTONE，播放和暂停
// 一个样——预览是给用户看录出来的真实效果的，丢行丢列的那一档（快二十倍）会让字和细线发毛。它贵：1080p 的
// 画面十来毫秒，算在界面线程上（为什么不挪到解码线程上去，见设计文档第 18 节）
void drawFrame(const Player* p, HDC dc, int originX, int originY) {
    if (p->showing < 0) return;
    BITMAPINFO source = {};
    source.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    source.bmiHeader.biWidth = p->sourceWidth;
    source.bmiHeader.biHeight = -p->sourceHeight;  // 负数：自上而下
    source.bmiHeader.biPlanes = 1;
    source.bmiHeader.biBitCount = 32;
    const bool sameSize = p->showWidth == p->sourceWidth && p->showHeight == p->sourceHeight;
    SetStretchBltMode(dc, sameSize ? COLORONCOLOR : HALFTONE);
    if (!sameSize) SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, p->imageRect.left - originX, p->imageRect.top - originY, p->showWidth, p->showHeight, 0, 0,
                  p->sourceWidth, p->sourceHeight, p->slot[p->showing].pixels, &source, DIB_RGB_COLORS, SRCCOPY);
}

// 进度条上的圆点的半径
int thumbRadius(const Player* p) { return scaled(p, 6); }

// 进度条：track 色的圆角轨道，走过的一段是 accent 色，圆点在现在的位置上
void drawBar(theme::Canvas& canvas, const Player* p) {
    const theme::Palette& palette = theme::colors();
    const int radius = (p->barRect.bottom - p->barRect.top) / 2;
    canvas.fillRound(p->barRect, radius, palette.track);
    if (p->broken || p->thumbX < 0) return;
    canvas.clipTo(p->barRect);  // 填的那一段两头是齐的，被轨道的圆角裁掉
    canvas.fillRect(RECT{p->barRect.left, p->barRect.top, p->thumbX, p->barRect.bottom}, palette.accent);
    canvas.unclip();
    const int middle = (p->barRect.top + p->barRect.bottom) / 2;
    const int r = thumbRadius(p);
    canvas.fillEllipse(RECT{p->thumbX - r, middle - r, p->thumbX + r, middle + r}, palette.accent);
}

// 同上，Direct2D 用不了时：直角的轨道
void drawBarGdi(const Player* p, HDC dc) {
    const theme::Palette& palette = theme::colors();
    FillRect(dc, &p->barRect, theme::solidBrush(palette.track));
    if (p->broken || p->thumbX < 0) return;
    RECT filled = p->barRect;
    filled.right = p->thumbX;
    FillRect(dc, &filled, theme::solidBrush(palette.accent));
    const int middle = (p->barRect.top + p->barRect.bottom) / 2;
    const int r = thumbRadius(p);
    HGDIOBJ oldBrush = SelectObject(dc, theme::solidBrush(palette.accent));
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, p->thumbX - r, middle - r, p->thumbX + r + 1, middle + r + 1);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
}

// 把客户区的 update 这一块（客户区坐标）画到 dc 上
void paintPlayer(Player* p, HDC dc, const RECT& update) {
    RECT client = {};
    GetClientRect(p->window, &client);
    const UINT dpi = GetDpiForWindow(p->window);
    const theme::Palette& palette = theme::colors();
    if (!p->ready) {  // 还没解开文件：窗口这时没显示，只会是 WM_PRINTCLIENT 之类来要
        if (!theme::paint(dc, update, dpi, [&](theme::Canvas& canvas) {
                canvas.setOrigin(update.left, update.top);
                canvas.fillRect(update, palette.window);
            })) {
            FillRect(dc, &update, theme::solidBrush(palette.window));  // Direct2D 用不了：平涂
        }
        return;
    }
    // 画面区：客户区最上面的一整条（通到窗口两边），到播放条的上面为止。底是黑的，画面在里面居中
    const RECT stage{client.left, client.top, client.right,
                     client.bottom - preview::detail::belowHeight(p->window, true)};
    if (p->broken) {
        preview::detail::drawPlaceholder(dc, update, stage, p->imageRect, dpi, i18n::tr(i18n::Id::PlayerCannotPlay),
                                         palette.window);
        return;
    }
    // 翻帧时要重画的只有画面：直接贴上去，一次 StretchDIBits，不经内存位图
    if (p->showing >= 0 && update.left >= p->imageRect.left && update.right <= p->imageRect.right &&
        update.top >= p->imageRect.top && update.bottom <= p->imageRect.bottom) {
        drawFrame(p, dc, 0, 0);
        return;
    }
    // 画面区里画面以外是黑的、画面区以下是窗口色、进度条、画面：先在内存里画成一张图，再一次性贴回窗口
    // （不闪，同 GIF 预览窗的 paintPreview；铺黑只铺画面以外）
    const RECT below{client.left, stage.bottom, client.right, client.bottom};
    const bool painted = theme::paint(
        dc, update, dpi,
        [&](theme::Canvas& canvas) {
            canvas.setOrigin(update.left, update.top);
            preview::detail::fillAround(canvas, stage, p->imageRect, preview::detail::kStageColor);
            canvas.fillRect(below, palette.window);
            drawBar(canvas, p);
        },
        [&](HDC memory) { drawFrame(p, memory, update.left, update.top); });
    if (painted) return;
    // Direct2D 用不了：直角的进度条
    preview::detail::fillAround(dc, stage, p->imageRect, theme::solidBrush(preview::detail::kStageColor));
    FillRect(dc, &below, theme::solidBrush(palette.window));
    drawFrame(p, dc, 0, 0);
    drawBarGdi(p, dc);
}

// 播放条上的三个图标按钮和右端的「静音」：面是幽灵按钮的样子（平常没有底、没有边，悬停、按下才有），中间是强调色的图形——
// 「播放 / 暂停」按窗口文字定（▶ 一个朝右的三角，❚❚ 两条竖条，「现在是不是在播放」问的是按钮自己的文字），
// 快退、快进按命令 ID 定（两个朝左 / 朝右的小三角）；「静音」是一个喇叭，按下了加一道斜线。变灰时是 ink3。图形的尺寸是 96 DPI 下的像素
void paintTransport(theme::Canvas& canvas, const RECT& client, const theme::ButtonState& state, void* context) {
    const TransportIcon* icon = (const TransportIcon*)context;
    const theme::Palette& palette = theme::colors();
    const UINT dpi = canvas.dpi();
    const theme::Look look = theme::lookFor(palette, theme::Kind::Ghost, state.hover, state.pressed, state.enabled, false);
    const int radius = theme::scale(dpi, 8);
    // 平常自己没有底：先把窗口的底铺回去（同 theme 里幽灵按钮的那一步），不然上一次画的悬停色一直留着
    canvas.fillRound(client, radius, palette.window);
    canvas.face(client, look, radius);
    const COLORREF color = state.enabled ? palette.accentDeep : palette.ink3;
    const int box = icon->command == app::CmdPlayerBack || icon->command == app::CmdPlayerForward ? 12 : 14;
    const int size = theme::scale(dpi, box);
    const int left = client.left + (client.right - client.left - size) / 2;
    const int top = client.top + (client.bottom - client.top - size) / 2;
    const auto x = [&](int value96) { return left + theme::scale(dpi, value96); };
    const auto y = [&](int value96) { return top + theme::scale(dpi, value96); };
    wchar_t text[8] = {};
    if (icon->command == app::CmdPlayerToggle && GetWindowTextW(icon->player->playButton, text, 8) > 0 &&
        wcscmp(text, kPauseLabel) == 0) {
        // 播放中：两条竖条，各 2 宽 10 高，圆角 1，隔 4，并排居中
        const int radius1 = theme::scale(dpi, 1);
        canvas.fillRound(RECT{x(3), y(2), x(5), y(12)}, radius1, color);
        canvas.fillRound(RECT{x(9), y(2), x(11), y(12)}, radius1, color);
    } else if (icon->command == app::CmdPlayerBack) {
        canvas.fillTriangle(POINT{x(6), y(2)}, POINT{x(1), y(6)}, POINT{x(6), y(10)}, color);
        canvas.fillTriangle(POINT{x(11), y(2)}, POINT{x(6), y(6)}, POINT{x(11), y(10)}, color);
    } else if (icon->command == app::CmdPlayerForward) {
        canvas.fillTriangle(POINT{x(1), y(2)}, POINT{x(6), y(6)}, POINT{x(1), y(10)}, color);
        canvas.fillTriangle(POINT{x(6), y(2)}, POINT{x(11), y(6)}, POINT{x(6), y(10)}, color);
    } else if (icon->command == app::CmdPlayerMute) {
        // 喇叭：左边一个方块是喇叭口，右边一个张开的梯形（两个三角形拼齐上下缘）；静音时加一道从左下到右上的斜线
        canvas.fillRect(RECT{x(3), y(5), x(7), y(9)}, color);
        canvas.fillTriangle(POINT{x(7), y(5)}, POINT{x(11), y(2)}, POINT{x(11), y(12)}, color);
        canvas.fillTriangle(POINT{x(7), y(5)}, POINT{x(11), y(12)}, POINT{x(7), y(9)}, color);
        if (icon->player->muted) {
            canvas.fillTriangle(POINT{x(2), y(11)}, POINT{x(4), y(13)}, POINT{x(13), y(4)}, color);
            canvas.fillTriangle(POINT{x(2), y(11)}, POINT{x(13), y(4)}, POINT{x(11), y(2)}, color);
        }
    } else {
        // 停着：一个朝右的三角（在 14 的框里偏右一点，看着才是居中的）
        canvas.fillTriangle(POINT{x(4), y(2)}, POINT{x(4), y(12)}, POINT{x(12), y(7)}, color);
    }
    if (state.focused) theme::drawFocusRing(canvas, client);
}

// 元信息那一行：宽 × 高 · 帧率 · 时长 · 大小。解不开时没有元信息（那时信息行上写的是原因，见 refreshInfo）
void writeMeta(Player* p) {
    p->metaText[0] = 0;
    if (p->broken) return;
    wchar_t sizeText[32] = {};
    util::formatSize(p->fileBytes, sizeText, 32);
    wchar_t duration[16] = {};
    util::formatDuration((long long)(p->duration * 1000), duration, 16);
    wchar_t dims[32] = {};
    _snwprintf_s(dims, 32, _TRUNCATE, L"%d × %d", p->sourceWidth, p->sourceHeight);
    // 帧率取整了显示：程序自己录的都是整数，别的文件的 29.97 之类显示成 30
    i18n::format(p->metaText, 160, i18n::Id::PreviewMeta, dims, (int)(p->fps + 0.5), duration, sizeText);
}

// 信息行：解不开的原因（红字）在前，其次复制失败的原因（红字），都没有就写元信息
void refreshInfo(Player* p) {
    const wchar_t* label = nullptr;
    const wchar_t* copyNote = nullptr;
    preview::detail::copyText(p->copy, &label, &copyNote);
    bool error = false;
    const wchar_t* text = p->metaText;
    if (p->noteLine[0]) {
        text = p->noteLine;
        error = true;
    } else if (copyNote[0]) {
        text = copyNote;
        error = true;
    }
    SetWindowTextW(p->meta, text);
    InvalidateRect(p->meta, nullptr, TRUE);  // 字色跟着变
    p->noteIsError = error;
}

// 建各个控件。文件解开之后才建：元信息要到那时才齐。有一个建不出来返回假
bool buildControls(Player* p) {
    using preview::detail::addChild;
    const HWND window = p->window;
    const HFONT font = util::messageFont(GetDpiForWindow(window));
    p->timeLabel = addChild(window, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE, preview::InfoTime, font);
    p->meta = addChild(window, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, preview::InfoMeta, font);
    // 同 GIF 预览窗：完整的路径交给控件，过长时由它自己在中间加省略号
    p->pathLabel = addChild(window, L"STATIC", p->path, SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, preview::InfoPath, font);
    p->backButton = addChild(window, L"BUTTON", i18n::tr(i18n::Id::PlayerBack5s),
                             WS_TABSTOP | WS_GROUP | BS_PUSHBUTTON, app::CmdPlayerBack, font);
    p->playButton = addChild(window, L"BUTTON", kPlayLabel, WS_TABSTOP | BS_PUSHBUTTON, app::CmdPlayerToggle, font);
    p->forwardButton = addChild(window, L"BUTTON", i18n::tr(i18n::Id::PlayerForward5s),
                                WS_TABSTOP | BS_PUSHBUTTON, app::CmdPlayerForward, font);
    if (p->hasSound) {  // 「静音」只在文件带声音时才有（设计文档 6.4）
        p->muteButton = addChild(window, L"BUTTON", i18n::tr(i18n::Id::PlayerMute), WS_TABSTOP | BS_PUSHBUTTON,
                                 app::CmdPlayerMute, font);
    }
    p->copyButton = addChild(window, L"BUTTON", i18n::tr(i18n::Id::PreviewCopy),
                             WS_TABSTOP | WS_GROUP | BS_PUSHBUTTON, app::CmdPreviewCopy, font);
    p->reRecordButton = addChild(window, L"BUTTON", i18n::tr(i18n::Id::PreviewReRecord),
                                 WS_TABSTOP | BS_PUSHBUTTON, app::CmdPreviewReRecord, font);
    p->folderButton = addChild(window, L"BUTTON", i18n::tr(i18n::Id::PreviewOpenFolder),
                               WS_TABSTOP | BS_PUSHBUTTON, app::CmdPreviewOpenFolder, font);
    if (!p->timeLabel || !p->meta || !p->pathLabel || !p->backButton || !p->playButton || !p->forwardButton ||
        !p->copyButton || !p->reRecordButton || !p->folderButton || (p->hasSound && !p->muteButton)) {
        return false;
    }
    writeMeta(p);
    // 清新风格的按钮：播放条上三个和「静音」是图标按钮，工具条左端三个也是图标按钮（「复制」在复制成功之后是对勾）。
    // Direct2D 用不了时 styleButton 返回 false，按钮保持系统自己的样子（窗口文字留着就是给它的）
    if (theme::available()) {
        const HWND transport[3] = {p->backButton, p->playButton, p->forwardButton};
        const int commands[3] = {app::CmdPlayerBack, app::CmdPlayerToggle, app::CmdPlayerForward};
        for (int i = 0; i < 3; ++i) {
            p->icons[i].player = p;
            p->icons[i].command = commands[i];
            theme::styleButton(transport[i], theme::Kind::Ghost, &paintTransport, &p->icons[i]);
        }
        if (p->muteButton) {
            p->icons[3].player = p;
            p->icons[3].command = app::CmdPlayerMute;
            theme::styleButton(p->muteButton, theme::Kind::Ghost, &paintTransport, &p->icons[3]);
        }
        p->toolIcons[0] = preview::detail::ToolIcon{app::CmdPreviewCopy, &p->copy};
        p->toolIcons[1] = preview::detail::ToolIcon{app::CmdPreviewReRecord, nullptr};
        p->toolIcons[2] = preview::detail::ToolIcon{app::CmdPreviewOpenFolder, nullptr};
        theme::styleButton(p->copyButton, theme::Kind::Ghost, &preview::detail::paintToolButton, &p->toolIcons[0]);
        theme::styleButton(p->reRecordButton, theme::Kind::Ghost, &preview::detail::paintToolButton, &p->toolIcons[1]);
        theme::styleButton(p->folderButton, theme::Kind::Ghost, &preview::detail::paintToolButton, &p->toolIcons[2]);
    }
    // 鼠标停上去的小提示：「复制」「重录」「打开文件夹」
    const HWND tools[3] = {p->copyButton, p->reRecordButton, p->folderButton};
    p->tips = preview::detail::createToolTips(window, tools, 3);
    return true;
}

// 解不开时播放控件不能点，复制和打开文件夹照常
void enableTransport(Player* p) {
    const HWND transport[4] = {p->backButton, p->playButton, p->forwardButton, p->muteButton};
    for (HWND button : transport) {
        if (button) EnableWindow(button, !p->broken);
    }
}

// 刚打开、换了显示器时定窗口大小：画面放得下就 1:1，放不下等比缩到显示器工作区的 80%（高的那份扣掉画面下面那些）；
// 窗口 = 画面 + 下面那些，不到最窄就取最窄（画面居中，左右是黑的）。之后窗口被拉开、最大化时不再走这里，由 arrange
// 按客户区重算。center 为真（刚打开）时在 region 所在显示器的工作区居中；为假（换了一块缩放比例不同的显示器）时
// 左上角保持不动（见 preview::detail::placeWindow）
void layout(Player* p, bool center) {
    if (!center && IsZoomed(p->window)) {  // 最大化着的换了显示器：大小不归我们定，只重排
        arrange(p);
        return;
    }
    RECT window = {};
    GetWindowRect(p->window, &window);
    MONITORINFO monitor = {};
    util::monitorFromRect(center ? p->region : window, &monitor);
    const int workWidth = monitor.rcWork.right - monitor.rcWork.left;
    const int workHeight = monitor.rcWork.bottom - monitor.rcWork.top;
    // 放不下就等比缩到显示器工作区的 80%（高的那份扣掉画面下面那些）
    const int maxWidth = workWidth * 4 / 5;
    const int maxHeight = workHeight * 4 / 5 - preview::detail::belowHeight(p->window, true);
    const int sourceWidth = p->sourceWidth ? p->sourceWidth : scaled(p, preview::detail::kPlaceholderWidth96);
    const int sourceHeight = p->sourceHeight ? p->sourceHeight : scaled(p, preview::detail::kPlaceholderHeight96);
    util::fitInside(sourceWidth, sourceHeight, maxWidth, maxHeight, &p->showWidth, &p->showHeight);
    const int minimum = scaled(p, preview::detail::kMinimumWidth96);
    const int clientWidth = p->showWidth > minimum ? p->showWidth : minimum;  // 宽：就是画面的宽，不到最窄取最窄
    // 高：画面、画面下面那些（里面的最后一项就是下边距）。arrange 里画面区的高度也是这么算的，
    // 两边一致，刚打开时画面才正好 1:1、画面区正好是画面那么大
    const int clientHeight = p->showHeight + preview::detail::belowHeight(p->window, true);
    preview::detail::placeWindow(p->window, p->region, clientWidth, clientHeight, center);
    arrange(p);
}

// 按现在的客户区排（刚打开、每一次 WM_SIZE 都走这里）。从上到下：画面区（客户区最上面的一整条，顶边到播放条的上面——
// 画面下面那些里已经含了底边距，别再扣一次；左右通到窗口两边，底是黑的；画面等比缩放到刚好放进去——比原来小就缩小、
// 大就放大，居中；解不开时「无法播放」所在的那一块（320 × 200）只在画面区放不下时缩小）；播放条 30；工具条 30；信息 18；
// 路径 18。下面几行从底边往上排，底边距一定是 12
void arrange(Player* p) {
    RECT client = {};
    GetClientRect(p->window, &client);
    const int margin = scaled(p, preview::detail::kMargin96);
    const int lineHeight = scaled(p, preview::detail::kLineHeight96);
    const int rowHeight = scaled(p, preview::detail::kRowHeight96);
    const int buttonHeight = scaled(p, preview::detail::kButtonHeight96);
    const int innerWidth = client.right - client.left;  // 画面区通到窗口两边
    const int areaHeight = client.bottom - preview::detail::belowHeight(p->window, true);
    const int sourceWidth = p->sourceWidth ? p->sourceWidth : scaled(p, preview::detail::kPlaceholderWidth96);
    const int sourceHeight = p->sourceHeight ? p->sourceHeight : scaled(p, preview::detail::kPlaceholderHeight96);
    if (p->sourceWidth) {
        util::fitArea(sourceWidth, sourceHeight, innerWidth, areaHeight, &p->showWidth, &p->showHeight);
    } else {
        util::fitInside(sourceWidth, sourceHeight, innerWidth, areaHeight, &p->showWidth, &p->showHeight);
    }
    const int imageLeft = client.left + (innerWidth - p->showWidth) / 2;
    const int imageTop = client.top + (areaHeight - p->showHeight) / 2;
    p->imageRect = RECT{imageLeft, imageTop, imageLeft + p->showWidth, imageTop + p->showHeight};

    int y = client.bottom - margin;
    y -= lineHeight;
    MoveWindow(p->pathLabel, margin, y, innerWidth - margin * 2, lineHeight, TRUE);
    y -= lineHeight + scaled(p, 2);
    MoveWindow(p->meta, margin, y, innerWidth - margin * 2, lineHeight, TRUE);
    y -= rowHeight + scaled(p, 6);
    p->toolsTop = y;
    HWND row[3] = {p->copyButton, p->reRecordButton, p->folderButton};
    preview::detail::layoutButtonRow(p->window, row, margin, y);
    y -= rowHeight + scaled(p, 4);

    // 播放条：三个图标按钮挨着在左（隔 4，26 高，在 30 高的一行里上下居中），进度条的轨道在中间、两边各留 14，
    // 然后是时间；文件带声音时最右边是「静音」
    const int gap = scaled(p, 4);
    const int backWidth = scaled(p, 28);
    const int playWidth = scaled(p, 32);
    const int forwardWidth = scaled(p, 28);
    const int iconTop = y + (rowHeight - buttonHeight) / 2;
    MoveWindow(p->backButton, margin, iconTop, backWidth, buttonHeight, TRUE);
    MoveWindow(p->playButton, margin + backWidth + gap, iconTop, playWidth, buttonHeight, TRUE);
    const int forwardLeft = margin + backWidth + gap + playWidth + gap;
    MoveWindow(p->forwardButton, forwardLeft, iconTop, forwardWidth, buttonHeight, TRUE);
    // 「静音」（文件带声音时才有）在播放条的右端、时间的右边：32 宽、26 高的图标按钮，贴右边距，和快退它们同一行
    const int muteWidth = scaled(p, preview::detail::kIconButtonWidth96);
    const int muteLeft = client.right - margin - muteWidth;
    if (p->muteButton) MoveWindow(p->muteButton, muteLeft, iconTop, muteWidth, buttonHeight, TRUE);
    // 时间的宽度放得下「00:00 / 00:00」（总时长到了一小时是「0:00:00 / 0:00:00」）。有「静音」时它的右边离「静音」4，
    // 没有时贴右边距
    const bool hours = p->duration >= 3600;
    const int timeWidth =
        theme::measure(hours ? L"0:00:00 / 0:00:00" : L"00:00 / 00:00", -1, theme::Font::Body,
                       GetDpiForWindow(p->window)).width + scaled(p, 6);
    const int timeRight = p->muteButton ? muteLeft - gap : client.right - margin;
    MoveWindow(p->timeLabel, timeRight - timeWidth, y, timeWidth, rowHeight, TRUE);
    const int trackGap = scaled(p, 14);
    const int rowMiddle = y + rowHeight / 2;
    p->barRect = RECT{forwardLeft + forwardWidth + trackGap, rowMiddle - scaled(p, 2),
                      timeRight - timeWidth - trackGap, rowMiddle + scaled(p, 2)};
    p->thumbX = -1;  // 轨道挪了位置：进度条整条重画
    InvalidateRect(p->window, nullptr, FALSE);  // 画面挪了地方、变了大小：旧位置上的那一块要重画
}

void updatePlayButton(Player* p) {
    SetWindowTextW(p->playButton, p->clock.playing ? kPauseLabel : kPlayLabel);
}

// 时间那一行和进度条跟着位置走。文字、圆点的位置变了才动控件、重画
void updateReadout(Player* p, long long nowMs) {
    const double position = util::playbackPosition(&p->clock, nowMs);
    wchar_t elapsed[16] = {};
    wchar_t total[16] = {};
    wchar_t text[40] = {};
    util::formatDuration((long long)(position * 1000), elapsed, 16);
    util::formatDuration((long long)(p->clock.duration * 1000), total, 16);
    _snwprintf_s(text, 40, _TRUNCATE, L"%ls / %ls", elapsed, total);
    if (wcscmp(text, p->timeText) != 0) {
        wcscpy_s(p->timeText, text);
        SetWindowTextW(p->timeLabel, text);
    }
    int thumb = p->barRect.left;
    if (p->clock.duration > 0) {
        thumb += (int)(position / p->clock.duration * (p->barRect.right - p->barRect.left));
    }
    if (thumb == p->thumbX) return;
    // 圆点从 before 挪到了 thumb：连它扫过的那一段轨道一起重画。刚排过版时（before 是 -1）只重画圆点
    const int before = p->thumbX < 0 ? thumb : p->thumbX;
    p->thumbX = thumb;
    const int reach = thumbRadius(p) + 1;
    const RECT dirty{(before < thumb ? before : thumb) - reach, p->barRect.top - reach,
                     (before < thumb ? thumb : before) + reach, p->barRect.bottom + reach};
    InvalidateRect(p->window, &dirty, FALSE);
}

// 队头那一帧是不是现在这个位置的（跳转的编号对得上）。对不上的是上一次跳转留下的：扔掉，直到队头对得上
// 或者队列空了。返回队列里还有没有帧。调用方拿着 lock
bool headIsCurrent(Player* p) {
    const LONG serial = p->seekSerial_;  // 只有界面线程改它
    while (p->queued > 0 && p->slot[p->queue[p->head]].serial != serial) {
        p->use[p->queue[p->head]] = Free;
        p->head = (p->head + 1) % kQueuedMax;
        --p->queued;
    }
    return p->queued > 0;
}

// 播放中：把到了时刻的帧都取出来。前面的过期了，直接放掉；最后（最新的）一个显示出来。返回有没有显示出新的画面
bool showDue(Player* p, long long nowMs) {
    int shown = -1;
    double time = 0;
    EnterCriticalSection(&p->lock);
    while (headIsCurrent(p)) {
        const int index = p->queue[p->head];
        if (util::playbackDueMs(&p->clock, p->slot[index].time) > nowMs) break;
        p->head = (p->head + 1) % kQueuedMax;
        --p->queued;
        if (shown >= 0) p->use[shown] = Free;
        shown = index;
        time = p->slot[index].time;
    }
    if (shown >= 0) {
        if (p->showing >= 0) p->use[p->showing] = Free;
        p->use[shown] = Showing;
        p->showing = shown;
    }
    LeaveCriticalSection(&p->lock);
    if (shown < 0) return false;
    util::playbackShown(&p->clock, nowMs, time);
    if (p->wake) SetEvent(p->wake);  // 队列空出位置了
    return true;
}

// 停着的时候跳转：队列里来的第一帧（就是目标那一帧）显示出来。返回有没有
bool showNext(Player* p, long long nowMs) {
    int index = -1;
    double time = 0;
    EnterCriticalSection(&p->lock);
    if (headIsCurrent(p)) {  // 等的就是跳转之后解出来的那一帧，旧位置的不能算
        index = p->queue[p->head];
        p->head = (p->head + 1) % kQueuedMax;
        --p->queued;
        if (p->showing >= 0) p->use[p->showing] = Free;
        p->use[index] = Showing;
        p->showing = index;
        time = p->slot[index].time;
    }
    LeaveCriticalSection(&p->lock);
    if (index < 0) return false;
    util::playbackShown(&p->clock, nowMs, time);
    if (p->wake) SetEvent(p->wake);
    return true;
}

// 解码器是不是交不出帧了（队列空了、也到结尾了）
bool noMoreFrames(Player* p) {
    EnterCriticalSection(&p->lock);
    const bool done = p->queued == 0 && p->eof && p->eofSerial == p->seekSerial_;
    LeaveCriticalSection(&p->lock);
    return done;
}

// ---- 声音（「录视频的声音」设计文档 6.3）。设备由解码线程开（慢），开好了放在 sound_ 里；下面这些都在界面线程上 ----

// 现在的出声设备。空：还没开好（或者开不出来、已经被收走）
audioout::Output* soundOf(Player* p) {
    return (audioout::Output*)InterlockedCompareExchangePointer((void* volatile*)&p->sound_, nullptr, nullptr);
}

// 把画面时钟按在 position 上（从 nowMs 起从它往下走）。等设备响的那一小会儿用；不走 playbackSeek——那个连
// 「画面上是哪一帧」也一起改
void holdClock(Player* p, double position, long long nowMs) {
    p->clock.position = position;
    p->clock.clockMs = nowMs;
}

// 从解码器取一块声音（最多 maxFrames 帧，不超过 soundBlockFrames）进 soundBuffer，*time 是第一帧在文件里的时刻（秒）。
// 现在没有、或者解码器已经关了，返回 0
int takeSound(Player* p, double* time, int maxFrames) {
    if (!p->soundBuffer || maxFrames <= 0) return 0;
    if (maxFrames > p->soundBlockFrames) maxFrames = p->soundBlockFrames;
    int got = 0;
    EnterCriticalSection(&p->lock);
    if (p->reader) got = viddec::takeAudio(p->reader, p->soundBuffer, maxFrames, time);
    LeaveCriticalSection(&p->lock);
    return got;
}

// 交一块给设备，记下交了几帧（设备排满了就少）
int sendSound(Player* p, audioout::Output* output, const short* pcm, int frames) {
    const int wrote = audioout::write(output, pcm, frames);
    p->soundSent += wrote;
    return wrote;
}

// 设备没开好、或者静音：解码器那边的声音照样取走丢掉，它那边的队列才不会满（满了它会丢、记日志）
void discardSound(Player* p) {
    double time = 0;
    for (int block = 0; block < 64 && takeSound(p, &time, p->soundBlockFrames) > 0; ++block) {
    }
}

// 没接上：接。要等解码线程做完了最近的一次跳转（它那边的声音队列才是这个位置的）。整块都早于画面位置的丢掉；
// 取到一块里有比画面新的声音时，早于画面的前半截丢掉，剩下的交出去，它的时刻记成 soundStart。之后取到的都挨着它
void joinSound(Player* p, audioout::Output* output, long long nowMs) {
    // seekSerial_ 只有界面线程改，这里读它是安全的
    if (InterlockedCompareExchange(&p->seekDone_, 0, 0) != p->seekSerial_) return;  // 解码线程还在跳
    const double position = util::playbackPosition(&p->clock, nowMs);
    for (int block = 0; block < 64; ++block) {
        double time = 0;
        const int frames = takeSound(p, &time, p->soundBlockFrames);
        if (frames <= 0) return;  // 现在没有：下一拍再接
        if (time + (double)frames / p->soundRate <= position) continue;  // 整块都在画面之前
        int skip = 0;
        if (time < position) skip = (int)((position - time) * p->soundRate) + 1;  // 重叠的前半截丢掉
        if (skip >= frames) continue;
        // 刚 reset 过设备是空的，320 毫秒收得下 50 毫秒；这一句是防御，避免设备满时丢半块
        if (audioout::space(output) < frames - skip) return;
        if (sendSound(p, output, p->soundBuffer + (size_t)skip * p->soundChannels, frames - skip) <= 0) return;
        p->soundStart = time + (double)skip / p->soundRate;
        p->soundStarting = true;
        p->soundStartTick = nowMs;
        p->soundJoined = true;
        return;
    }
}

// 交：从交到哪儿了起，交到「画面的位置 + kSoundAheadMs」为止，一拍最多 64 块。取之前先问设备还收得下几帧，
// 取多少交多少（不丢半块）；解码器一时没解出来、设备排满了就停
void feedSoundAhead(Player* p, audioout::Output* output, long long nowMs) {
    for (int block = 0; block < 64; ++block) {
        const double position = util::playbackPosition(&p->clock, nowMs);
        if (p->soundStart + (double)p->soundSent / p->soundRate > position + kSoundAheadMs / 1000.0) break;
        const int room = audioout::space(output);
        if (room <= 0) break;
        const int want = p->soundBlockFrames < room ? p->soundBlockFrames : room;
        double time = 0;
        const int frames = takeSound(p, &time, want);
        if (frames <= 0) break;
        if (sendSound(p, output, p->soundBuffer, frames) < frames) break;
    }
}

// 播放中每一拍（tick 里紧接着就是 showDue：先按声音对时钟，再按对过的时钟出画面）
void feedSound(Player* p, long long nowMs) {
    audioout::Output* output = soundOf(p);
    if (!output || p->muted) {
        discardSound(p);
        return;
    }
    if (!p->soundJoined) {
        joinSound(p, output, nowMs);
        return;
    }
    if (p->soundStarting) {
        // 设备里攒够一个延迟之前什么都听不到：画面按在 soundStart 上等它。开头、跳转、取消静音、设备开好之后接上，都经过这一步
        holdClock(p, p->soundStart, nowMs);
        feedSoundAhead(p, output, nowMs);
        const long long heard = audioout::heard(output);
        if (heard >= 0) {
            holdClock(p, p->soundStart + (double)heard / p->soundRate, nowMs);
            p->soundStarting = false;
        } else if (audioout::queued(output) == 0 || nowMs - p->soundStartTick > kSoundStartTimeoutMs) {
            // 交进去的不到一个延迟就放完了（文件的声音很短），或者等得太久：按 soundStart 起走
            p->soundStarting = false;
        }
        return;
    }
    feedSoundAhead(p, output, nowMs);
    // 设备空了（声音到头了、解码器一时没跟上）就没有声音可对：画面时钟自己走。少了这一条，文件播到结尾时声音比
    // 画面早完几十毫秒，时钟停在最后一帧之前，到不了结尾
    if (audioout::queued(output) == 0) return;
    util::playbackFollow(&p->clock, nowMs, p->soundStart + (double)audioout::heard(output) / p->soundRate);
}

// 跳转、静音：排着的不要了，声音要重新接
void resetSound(Player* p) {
    audioout::Output* output = soundOf(p);
    if (output) audioout::reset(output);
    p->soundJoined = false;
    p->soundStarting = false;
    p->soundSent = 0;
}

// 播放 / 暂停变了之后调：设备跟着走。暂停用 pause（排着的留着，继续时接着放）；播放中一律 resume——停着的时候跳转过、
// 或者暂停着的设备刚开好，设备是停在暂停上的，这时不能因为「还没接上」就不去恢复它。停着、并且接上了（设备里排着
// 声音）才 pause。播到结尾不走这里：排着的尾巴自己放完
void soundPlayingChanged(Player* p) {
    audioout::Output* output = soundOf(p);
    if (!output) return;
    if (p->clock.playing) {
        audioout::resume(output);
    } else if (p->soundJoined) {
        audioout::pause(output);
    }
}

// 「静音」按钮：声音照样取走丢掉，画面时钟自己走。取消静音时从画面的位置重新接
void toggleMute(Player* p) {
    p->muted = !p->muted;
    InvalidateRect(p->muteButton, nullptr, FALSE);  // 画法按 muted 画不画斜线
    resetSound(p);
}

// 请解码线程跳到 target。throttled 为真（拖着进度条）时 100 毫秒内只跳一次，位置照样每次都跟着走
void requestSeek(Player* p, double target, long long nowMs, bool throttled) {
    target = util::playbackSeek(&p->clock, target, nowMs);
    if (throttled && !util::playbackSeekDue(p->lastSeekMs, nowMs)) {
        p->seekOwed = true;  // 位置照样跟手了（上面的 playbackSeek），解码线程这一下等定时器补
        return;
    }
    p->lastSeekMs = nowMs;
    p->pendingSeek = true;
    p->seekOwed = false;
    resetSound(p);  // 排着的声音是别的位置的：丢掉，声音重新接
    EnterCriticalSection(&p->lock);
    dropQueuedLocked(p);  // 排着队的都是别的位置的，当场就不要了（解码线程那边还会再做一次）
    LeaveCriticalSection(&p->lock);
    p->seekTarget = target;                // 先写目标
    InterlockedIncrement(&p->seekSerial_);  // 再让编号加 1：解码线程见到编号变了才去读它
    if (p->wake) SetEvent(p->wake);
}

void toggle(Player* p) {
    if (p->broken) return;
    const long long now = GetTickCount64();
    if (util::playbackToggle(&p->clock, now)) requestSeek(p, 0, now, false);  // 停在结尾：从头放
    updatePlayButton(p);
    soundPlayingChanged(p);
}

void skip(Player* p, double seconds) {
    if (p->broken) return;
    const long long now = GetTickCount64();
    requestSeek(p, util::playbackPosition(&p->clock, now) + seconds, now, false);
}

// 定时器：出画面、看是不是到结尾了、刷时间和进度条
void tick(Player* p) {
    if (!p->ready || p->broken) return;
    const long long now = GetTickCount64();
    bool changed = false;
    if (p->seekOwed && util::playbackSeekDue(p->lastSeekMs, now)) {  // 拖动时被节流掉的那一次
        requestSeek(p, util::playbackPosition(&p->clock, now), now, true);
    }
    if (p->clock.playing) {
        if (p->hasSound) feedSound(p, now);  // 声音：先按声音对时钟，再按对过的时钟出画面
        changed = showDue(p, now);
    } else if (p->pendingSeek && showNext(p, now)) {
        p->pendingSeek = false;
        changed = true;
    }
    // 到结尾：解码器交不出帧了，画面上这一帧停够了它该停的时间
    if (p->clock.playing && util::playbackPastEnd(&p->clock, now, noMoreFrames(p))) {
        util::playbackFinish(&p->clock);
        updatePlayButton(p);
    }
    if (changed) InvalidateRect(p->window, &p->imageRect, FALSE);
    updateReadout(p, now);
}

// 进度条上 x 处是什么时刻
double timeAt(const Player* p, int x) {
    const int width = p->barRect.right - p->barRect.left;
    if (width <= 0 || p->clock.duration <= 0) return 0;
    double time = (double)(x - p->barRect.left) * p->clock.duration / width;
    if (time < 0) time = 0;
    if (time > p->clock.duration) time = p->clock.duration;
    return time;
}

// 松开进度条：跳到最后指着的位置；拖动之前在播放的接着放
void endDrag(Player* p) {
    p->dragging = false;
    if (GetCapture() == p->window) ReleaseCapture();
    const long long now = GetTickCount64();
    requestSeek(p, util::playbackPosition(&p->clock, now), now, false);
    if (p->resumeAfterDrag) {
        p->resumeAfterDrag = false;
        p->clock.playing = true;  // 位置和时钟在 requestSeek 里已经对准了：从这儿接着放
        updatePlayButton(p);
    }
    soundPlayingChanged(p);  // 拖动前在播放的：设备接着走
}

void setCopyState(Player* p, preview::CopyState copy) {
    p->copy = copy;
    const wchar_t* label = nullptr;
    const wchar_t* note = nullptr;
    preview::detail::copyText(copy, &label, &note);
    // 平常是墨色的图标；复制成功后是淡底的对勾（Done）；失败按钮不变，原因写在信息行
    theme::setButtonKind(p->copyButton, copy == preview::CopyState::Copied ? theme::Kind::Done : theme::Kind::Ghost);
    SetWindowTextW(p->copyButton, label);  // 画法按复制的结果定画对勾还是图标
    InvalidateRect(p->copyButton, nullptr, FALSE);
    preview::detail::updateToolTip(p->tips, p->copyButton);
    refreshInfo(p);
}

// 关掉播放器并通知主窗口（同 GIF 预览窗：通知必须是同步的，主窗口靠它清掉手里的指针）
void close(Player* p) {
    const HWND owner = p->owner;
    destroy(p);
    SendMessageW(owner, app::kMsgPreviewClosed, 0, 0);
}

// 解码线程的报告（show() 里线程起不来时也直接调用它）：文件解开了（ok）或者解不开。
// 第一次报告时窗口才显示：画面的尺寸到这时才知道。开着之后解到一半出错，窗口改成「无法播放」的样子
void opened(Player* p, bool ok) {
    const bool first = !p->ready;
    if (p->hasSound && !p->soundBuffer) {  // 取声音的那一块（50 毫秒，按文件的采样率算）。内存不足时留成空指针：takeSound 一块也取不出来，画面照常走（「静音」按钮照常有，按下也只是丢），不改写解码线程也在读的 hasSound
        int blockFrames = p->soundRate * kSoundBlockMs / 1000;
        if (blockFrames < 1) blockFrames = 1;
        p->soundBlockFrames = blockFrames;
        p->soundBuffer =
            (short*)util::detail::allocObject((size_t)blockFrames * p->soundChannels * sizeof(short));
    }
    if (first && !buildControls(p)) {
        util::logPrint("player: cannot create the controls");
        close(p);
        return;
    }
    p->broken = !ok;
    p->noteLine[0] = 0;
    if (!ok) i18n::format(p->noteLine, 260, i18n::Id::PlayerCannotPlayReason, p->note);  // 写在信息行上，红字
    else if (p->lostNote[0]) wcsncpy_s(p->noteLine, p->lostNote, _TRUNCATE);  // 录的时候设备中途断开了：红字，不显示元信息
    writeMeta(p);  // 解不开时只有文件大小，所以要先定下 broken
    if (ok && first) {
        util::playbackOpen(&p->clock, p->duration);
        p->pendingSeek = true;  // 解码线程交出来的第一帧显示出来
    }
    p->ready = true;
    enableTransport(p);
    if (first) {
        layout(p, true);  // 定窗口大小，窗口这时才第一次有了大小
    } else {
        arrange(p);  // 开着之后才知道解不开的：窗口大小是用户定下的，不动，只重排
    }
    if (first) {
        setCopyState(p, p->copy);  // 「复制」的文字和样子（自动复制模式下已经不是「复制」）。它也写信息行
        // 窗口显示出来之前先把第一帧放上去，窗口一出来就是画面。解码线程是第一帧排进队列之后才报告的，
        // 所以这里取得到（一帧都没有的文件取不到，那就空着）。等定时器来了再放的话，中间这 10 毫秒
        // 窗口是显示着的、画面那一块还没画过；时间和进度条上的圆点也在显示之前填好
        const long long now = GetTickCount64();
        if (p->pendingSeek && showNext(p, now)) p->pendingSeek = false;
        if (ok) updateReadout(p, now);
        ShowWindow(p->window, SW_SHOW);
        SetTimer(p->window, kTimerTick, kTickMs, nullptr);
        // 尽量放到前台；系统不让的话闪烁标题提醒
        if (!SetForegroundWindow(p->window)) FlashWindow(p->window, TRUE);
    }
    refreshInfo(p);
}

LRESULT CALLBACK playerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Player* p = (Player*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;  // 整个窗口在 WM_PAINT 里一次画完，翻帧时不闪
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            if (p) paintPlayer(p, dc, paint.rcPaint);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT: {  // 调用方给了 DC（PrintWindow、图元文件都行）：把客户区画到它上面
            RECT client = {};
            GetClientRect(hwnd, &client);
            if (p) paintPlayer(p, (HDC)wParam, client);
            return 0;
        }
        case kMsgOpened:  // 解码线程的报告。编号对不上的是别的（已经收掉的）播放器留下的，不算
            if (p && (WPARAM)p->id == wParam) opened(p, lParam != 0);
            return 0;
        case WM_CTLCOLORSTATIC: {  // 时间和信息是 ink2（信息写着出错的原因时是 recText），路径是 ink3，同 GIF 预览窗
            const HWND control = (HWND)lParam;
            const theme::Palette& palette = theme::colors();
            COLORREF color = palette.ink2;
            if (p && control == p->pathLabel) color = palette.ink3;
            if (p && control == p->meta && p->noteIsError) color = palette.recText;
            SetBkMode((HDC)wParam, TRANSPARENT);
            SetTextColor((HDC)wParam, color);
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_SIZE:  // 拉伸、最大化、还原：按现在的客户区重排（最小化时客户区是 0 × 0；控件是文件解开之后才建的）
            if (p && wParam != SIZE_MINIMIZED && p->ready) arrange(p);
            return 0;
        case WM_GETMINMAXINFO: {  // 拉伸的下限。最大化时的大小、位置先让系统按窗口所在的显示器算好
            const LRESULT result = DefWindowProcW(hwnd, msg, wParam, lParam);
            preview::detail::minimumTrackSize(hwnd, true, &((MINMAXINFO*)lParam)->ptMinTrackSize);
            return result;
        }
        case WM_COMMAND: {
            if (!p) return 0;
            // 播放控件只关这个窗口，在这里处理；复制、重录、打开文件夹转发给主窗口。
            // 处理完把键盘焦点收回窗口：按钮拿着焦点时空格是「点它自己」、方向键在按钮之间移动，
            // 键盘的播放 / 暂停、前后跳就都不灵了
            switch (LOWORD(wParam)) {
                case app::CmdPlayerToggle: toggle(p); break;
                case app::CmdPlayerBack: skip(p, -5); break;
                case app::CmdPlayerForward: skip(p, 5); break;
                case app::CmdPlayerMute: toggleMute(p); break;
                default:
                    PostMessageW(p->owner, WM_COMMAND, MAKEWPARAM(LOWORD(wParam), BN_CLICKED), lParam);
                    return 0;
            }
            SetFocus(hwnd);
            return 0;
        }
        case WM_TIMER:
            if (wParam == kTimerAutoClose) {
                KillTimer(hwnd, kTimerAutoClose);
                if (p) close(p);  // 复制成功之后自动关窗
                return 0;
            }
            if (wParam == kTimerTick && p) tick(p);
            return 0;
        case WM_KEYDOWN:
            if (!p) return 0;
            if (wParam == VK_ESCAPE) {
                close(p);  // Esc 关窗，文件保留
            } else if (wParam == VK_SPACE) {
                if (!(lParam & (LPARAM)(1 << 30))) toggle(p);  // 按住不放（自动重复）不连着切换
            } else if (wParam == VK_LEFT) {
                skip(p, -5);
            } else if (wParam == VK_RIGHT) {
                skip(p, 5);
            }
            return 0;
        case WM_LBUTTONDOWN: {  // 按在进度条上：开始拖。播放中先暂停，松开了再接着放
            if (!p) return 0;
            const POINT point{(short)LOWORD(lParam), (short)HIWORD(lParam)};
            RECT hit = p->barRect;
            InflateRect(&hit, scaled(p, 6), scaled(p, 6));  // 轨道只有 4 像素高：上下各放宽 6 像素才点得中
            if (p->ready && !p->broken && !p->dragging && PtInRect(&hit, point)) {
                SetFocus(hwnd);
                SetCapture(hwnd);
                p->dragging = true;
                p->resumeAfterDrag = p->clock.playing;
                const long long now = GetTickCount64();
                util::playbackPause(&p->clock, now);
                updatePlayButton(p);
                requestSeek(p, timeAt(p, point.x), now, false);
                soundPlayingChanged(p);  // 上面 requestSeek 发出跳转时已 resetSound（soundJoined 为假，这里无事）；未发出时才停住设备、留着排着的
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (p && p->dragging) requestSeek(p, timeAt(p, (short)LOWORD(lParam)), GetTickCount64(), true);
            return 0;
        case WM_LBUTTONUP:
            if (p && p->dragging) endDrag(p);
            return 0;
        case WM_CAPTURECHANGED:  // 鼠标捕获被别人拿走了：按松开处理
            if (p && p->dragging) endDrag(p);
            return 0;
        case WM_CLOSE:
            if (p) close(p);
            return 0;
        case WM_DPICHANGED:  // 挪到了缩放比例不同的显示器上：按新的 DPI 重排，位置不动
            if (p) {
                if (IsZoomed(hwnd)) {  // 最大化着的：大小由系统按新的显示器定（它给了新的矩形），只重排
                    const RECT* suggested = (const RECT*)lParam;
                    SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                                 suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                    arrange(p);
                } else {
                    layout(p, false);
                }
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

}  // namespace

Player* show(HWND owner, const wchar_t* path, RECT region, preview::CopyState copy, const wchar_t* note) {
    destroy(g_player);  // 同一时刻只开一个播放器
    if (!path || !path[0] || wcslen(path) >= MAX_PATH) return nullptr;
    MONITORINFO monitor = {};
    if (!util::monitorFromRect(region, &monitor)) return nullptr;
    Player* p = util::construct<Player>();
    if (!p) return nullptr;
    InitializeCriticalSection(&p->lock);
    p->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // 自动复位
    if (!p->wake) {
        DeleteCriticalSection(&p->lock);
        util::destroy(p);
        return nullptr;
    }
    p->owner = owner;
    p->region = region;
    p->copy = copy;
    wcsncpy_s(p->path, path, _TRUNCATE);
    if (note) wcsncpy_s(p->lostNote, note, _TRUNCATE);
    p->id = InterlockedIncrement(&g_lastId);
    WIN32_FILE_ATTRIBUTE_DATA attributes = {};
    p->fileBytes = GetFileAttributesExW(path, GetFileExInfoStandard, &attributes)
                       ? (((unsigned long long)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow)
                       : 0;
    WNDCLASSEXW cls = {};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = &playerProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = nullptr;  // 自己画
    cls.lpszClassName = kPlayerClass;
    preview::detail::setProgramIcon(&cls);  // 以前没设，标题栏左上角、任务栏上都没有程序的图标
    RegisterClassExW(&cls);  // 已经注册过会失败，无所谓

    wchar_t title[MAX_PATH + 32] = {};
    {
        const wchar_t* name = wcsrchr(path, L'\\');
        i18n::format(title, MAX_PATH + 32, i18n::Id::PreviewTitlePrefix, name ? name + 1 : path);
    }
    // 先在这块显示器上建一个空窗口（不显示）：之后才知道该按多大的 DPI 排版
    p->window = CreateWindowExW(preview::detail::kWindowExStyle, kPlayerClass, title, preview::detail::kWindowStyle,
                                monitor.rcWork.left, monitor.rcWork.top, 0, 0, owner, nullptr, cls.hInstance, nullptr);
    if (!p->window) {
        CloseHandle(p->wake);
        DeleteCriticalSection(&p->lock);
        util::destroy(p);
        return nullptr;
    }
    SetWindowLongPtrW(p->window, GWLP_USERDATA, (LONG_PTR)p);
    g_player = p;
    EnterCriticalSection(&p->lock);
    p->notify_ = p->window;
    LeaveCriticalSection(&p->lock);
    InterlockedIncrement(&g_decoders);  // 先记上再起线程：它可能比 CreateThread 返回得还早
    p->thread = CreateThread(nullptr, 0, &decodeThread, p, 0, nullptr);
    if (!p->thread) {  // 线程起不来：按「解不开」显示（窗口建不出控件的话 opened 已经把它关了）
        InterlockedDecrement(&g_decoders);
        util::logPrint("player: cannot start the decoder thread");
        InterlockedDecrement(&p->refs_);  // 没有线程会替它放这一份引用：这里替它放，窗口收掉时 destroy() 放的就是最后一份
        wcsncpy_s(p->note, i18n::tr(i18n::Id::PlayerOutOfMemory), _TRUNCATE);
        opened(p, false);
        if (g_player != p) return nullptr;
    }
    return p;
}

void destroy(Player* p) {
    // 同一个播放器收两次是无事（主窗口把自己手里的指针清掉之前，热键、托盘菜单可能再收它一次）：
    // 第一次收掉之后 g_player 就不是它了，不碰它就认得出来。引用只能放一次，放两次对象会被提前释放
    if (!p || g_player != p) return;
    g_player = nullptr;
    preview::detail::videoClosed(p);  // preview::show 给主窗口的那个把手里不再留着这个播放器
    EnterCriticalSection(&p->lock);
    p->notify_ = nullptr;  // 线程不再往窗口投消息
    LeaveCriticalSection(&p->lock);
    if (p->window && IsWindow(p->window)) DestroyWindow(p->window);
    InterlockedExchange(&p->stop_, 1);
    // 出声设备：解码线程开好了放在 sound_ 里。两边都把它换走（谁换到谁关），只关一次；它要是正在开，开完会看到 stop_
    audioout::close(takeSoundDevice(p));
    if (p->wake) SetEvent(p->wake);
    // 放掉窗口这一份引用。线程还在的话（多半正在打开解码器，不等它）它最后放掉自己那一份时替这边收尾；
    // 线程已经退出了的话这边就是最后一份。见 decodeThread 的末尾
    if (InterlockedDecrement(&p->refs_) != 0) return;
    if (p->thread) CloseHandle(p->thread);
    releaseShared(p);
    util::destroy(p);
}

bool waitForDecoder(DWORD timeoutMs) {
    const ULONGLONG until = GetTickCount64() + timeoutMs;
    while (InterlockedCompareExchange(&g_decoders, 0, 0) != 0) {
        if (GetTickCount64() >= until) return false;
        Sleep(10);
    }
    return true;
}

void setCopied(Player* p, bool byUser) {
    if (!p) return;
    setCopyState(p, preview::CopyState::Copied);
    // 用户自己点的「复制」：成功就关窗，省一步操作。自动复制模式不算，窗口照常留着
    if (byUser) SetTimer(p->window, kTimerAutoClose, kAutoCloseMs, nullptr);
}

void setCopyFailed(Player* p) {
    if (p) setCopyState(p, preview::CopyState::Failed);
}

// 语言切换后按当前语言刷新播放器窗口。只碰界面线程上的字段，不碰解码器（viddec 只能在解码线程上）。
// note 同 show 的 note：非空换成它（空串表示没有这回事），空指针保留原样
void refreshLanguage(Player* p, const wchar_t* note) {
    if (!p || p != g_player || !p->window || !IsWindow(p->window)) return;
    // 标题：「预览 – 文件名」
    const wchar_t* name = wcsrchr(p->path, L'\\');
    wchar_t title[MAX_PATH + 32] = {};
    i18n::format(title, MAX_PATH + 32, i18n::Id::PreviewTitlePrefix, name ? name + 1 : p->path);
    SetWindowTextW(p->window, title);
    if (note) wcsncpy_s(p->lostNote, note, _TRUNCATE);  // 录的时候声音出的事（空串 = 没有这回事）
    if (!p->ready) return;  // 控件还没建（窗口没显示）：等 opened() 时自然用新语言建
    // 信息行重算：解不开的走「…，无法播放。」，其次音轨断开的提示，都没有就写元信息
    p->noteLine[0] = 0;
    if (p->broken) {
        i18n::format(p->noteLine, 260, i18n::Id::PlayerCannotPlayReason, p->note);
    } else if (p->lostNote[0]) {
        wcsncpy_s(p->noteLine, p->lostNote, _TRUNCATE);
    }
    writeMeta(p);
    setCopyState(p, p->copy);  // 「复制」的文字、样子和信息行（含它的悬停提示）
    // 其余按钮的文字按当前语言换
    SetWindowTextW(p->backButton, i18n::tr(i18n::Id::PlayerBack5s));
    SetWindowTextW(p->forwardButton, i18n::tr(i18n::Id::PlayerForward5s));
    if (p->muteButton) SetWindowTextW(p->muteButton, i18n::tr(i18n::Id::PlayerMute));
    SetWindowTextW(p->reRecordButton, i18n::tr(i18n::Id::PreviewReRecord));
    SetWindowTextW(p->folderButton, i18n::tr(i18n::Id::PreviewOpenFolder));
    // 「复制」的悬停提示已经随上面的 setCopyState 换过了，这里只换剩下两个，免得重复刷一遍
    const HWND tools[2] = {p->reRecordButton, p->folderButton};
    for (int i = 0; i < 2; ++i) preview::detail::updateToolTip(p->tips, tools[i]);
    refreshInfo(p);  // 按钮文字换完之后再算一次信息行（copyNote 也随语言变）
    InvalidateRect(p->window, nullptr, TRUE);  // 解不开时黑底正中那行「无法播放」也要换成新语言的字
}

}  // namespace player
