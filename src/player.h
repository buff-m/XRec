// 播放器窗口：放刚录好的 MP4。画面按比例缩小显示；下面是播放控件（播放 / 暂停、前后跳 5 秒、进度条、静音）、
// 元信息、文件路径和三个按钮（复制 / 重录 / 打开文件夹，和 GIF 预览窗一样转发给主窗口，命令 ID 见 app.h）。
// 播放控件只关这个窗口自己，在这里处理。解码在一条工作线程上（viddec 的函数只能在一条线程上调用，
// 打开要几十到几百毫秒）：解出来的帧放进就绪队列，界面线程每 10 毫秒的定时器看哪些帧到了该显示的时刻。
// 文件带声音时出声（audioout）：设备由解码线程开，画面时钟跟着听到的位置走（「录视频的声音」设计文档 6.3）；
// 倍速暂时不显示，时钟恒为 1×。
// 主窗口不直接用它：preview::show 按扩展名分派到这里。设计文档 7.2、7.3。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "preview.h"

namespace player {

struct Player;

// 打开 path（MP4），停在第一帧。region 是这次录制的区域：窗口在它所在的显示器上居中。
// copy 是「复制」按钮最初的样子（自动复制模式下已经不是「复制」）。
// note 是录的时候声音出的事（可以为空），写在信息行上（「录视频的声音」设计文档 6.4）。
// 窗口在第一帧解出来之后才显示：画面的尺寸要到那时才知道，不先出一个空窗口再跳大小。
// 文件解不开时窗口照样显示，画面处写「无法播放」，播放控件不能点，复制和打开文件夹照常。
// 失败（窗口建不出来）返回 nullptr。
Player* show(HWND owner, const wchar_t* path, RECT region, preview::CopyState copy, const wchar_t* note);
// 收掉窗口。传空指针什么也不做；不会通知 owner。
// 不等解码线程：它可能正在打开解码器。窗口收掉之后没人再碰这个对象，线程退出时自己把它释放
void destroy(Player* player);
// 等所有还在跑的解码线程退出，最多 timeoutMs 毫秒。返回真：都退出了（它们开的播放器也都放掉了）。
// 退出程序之前要用（app 的 quit）：destroy() 不等线程，可进程退出时别的线程是被直接终止的，之后 DLL 收尾，
// 线程要是正拿着显卡驱动里的锁，进程就可能卡在退出那一步。平时只要几十毫秒（关解码器）；线程正在打开
// 解码器的时候最久，所以给个上限
bool waitForDecoder(DWORD timeoutMs);
// 同 preview::setCopied：按钮变成「已复制」的样子（淡底的对勾）；byUser 为真（用户点的「复制」）时约 0.6 秒后自动关窗并通知 owner
void setCopied(Player* player, bool byUser);
// 同 preview::setCopyFailed：按钮不变，原因写在信息行上（红字），不关窗
void setCopyFailed(Player* player);
// 语言切换后按当前语言刷新窗口：标题、播放条与工具条按钮的文字和悬停提示、元信息、音轨断开的提示，
// 再整窗重画。note 同 show 的 note：非空换成它（空串表示没有这回事），空指针保留原样。
// 只碰界面线程上的字段，不碰解码器（viddec 只能在解码线程上）。传空指针或者窗口已经收掉无事
void refreshLanguage(Player* player, const wchar_t* note = nullptr);

}  // namespace player
