// 出声：waveOut 的外壳（「录视频的声音」设计文档 6.2）。16 位 PCM 按 10 毫秒一块排着交给设备；
// 「放到了哪儿」靠数放完的块（设计文档 3.5）。
// 线程约定：open 在解码线程上调（慢）；原子交接之后只有界面线程拿着它，其余函数都在界面线程上调；
// 开完发现窗口已经收掉时，解码线程自己调 close。
#pragma once

namespace audioout {

// 从设备取走一块到它真的响起来，中间这么久。开发机上用环回收回来的声音量过四处（响一点、回到原来的响度、停、
// 再响），跑了两遍：都是取走之后 40–50 毫秒才到。别的机器上不知道是多少；按 40 补，实际的延迟在 0–80 毫秒之间时
// 误差都不超过 ±40 毫秒（人耳刚开始察觉得到的量级）
constexpr int kLatencyMs = 40;

class Output;  // 不透明

// 16 位 PCM，按文件自己的采样率和声道数。打不开（没有输出设备、格式不支持、内存不足）返回空指针。
// **慢**：开发机上 waveOutOpen 要 150–1300 毫秒，不能在界面线程上调
Output* open(int rate, int channels);
// 排进去：交错的 16 位样本，frames 帧。内部按 10 毫秒一块排队，最多 32 块；放不下的不排，
// 返回排进去的帧数
int write(Output* output, const short* pcm, int frames);
// 排着还没放完的帧数。正在放的那一块也算在里面，所以「设备取到了哪儿」最多晚 10 毫秒
long long queued(Output* output);
// 现在还能收几帧（把已经放完的块销账之后，空槽的帧数，连手里攒着的不满那一块剩下的也算）。
// 调用方先问它再取声音，取多少交多少，不会出现取出来交不下、丢了半块的事
int space(Output* output);
// 此刻听得到的是这一次排进去的第几帧：设备取到的位置再往前 kLatencyMs。可以是负数（开头还没响）
long long heard(Output* output);
// 丢掉排着的（跳转、静音）。之后 queued 是 0，heard 从头数
void reset(Output* output);
// 停住，排着的都留着；resume 之后从停住的地方接着放。暂停用这个，不用 reset：排着的是画面这一刻往后的
// 声音，丢了继续时就接不上了。停着时 queued 不变
void pause(Output* output);
void resume(Output* output);
// 关掉。传空指针什么也不做
void close(Output* output);

}  // namespace audioout
