#include "audioout.h"

#include <windows.h>
#include <mmsystem.h>
#include <string.h>

#include "util.h"

namespace audioout {

namespace {

constexpr int kBlockMs = 10;  // 一块 10 毫秒
constexpr int kBlocks = 32;   // 最多排 32 块（320 毫秒）

}  // namespace

class Output {
public:
    ~Output() {
        if (handle) {
            waveOutReset(handle);  // 排着的都标成放完，下面才解得开
            for (int i = 0; i < kBlocks; ++i) {
                if (headers[i].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(handle, &headers[i], sizeof(WAVEHDR));
            }
            waveOutClose(handle);
        }
        util::detail::freeObject(samples);
    }

    HWAVEOUT handle = nullptr;
    WAVEHDR headers[kBlocks] = {};
    short* samples = nullptr;  // 第 i 块的样本：samples + i * blockFrames * channels
    int blockFrames = 0;       // 一块的帧数
    int rate = 0;              // 采样率
    int channels = 0;
    int head = 0;    // 排在设备里的最早一块
    int count = 0;   // 排在设备里的块数（正在放的那块算第一个）
    int pendingFrames = 0;  // 还没交给设备的那一块里攒了几帧：不满一块先不交，下次接着填
    int framesInBlock[kBlocks] = {};  // 每一块里真有声音的帧数（不满一块的后面补的是静音）
    long long written = 0;  // 收下的帧数（含还没交给设备的那一块）
    long long played = 0;   // 放完的帧数
};

namespace {

// 把攒着的不满的一块交给设备，后面补静音。返回没收下的帧数（成功返回 0）
int queuePending(Output* o) {
    if (o->pendingFrames <= 0) return 0;
    const int index = (o->head + o->count) % kBlocks;
    short* block = o->samples + (size_t)index * o->blockFrames * o->channels;
    memset(block + (size_t)o->pendingFrames * o->channels, 0,
           (size_t)(o->blockFrames - o->pendingFrames) * o->channels * sizeof(short));
    const int frames = o->pendingFrames;
    o->framesInBlock[index] = frames;
    o->pendingFrames = 0;
    if (waveOutWrite(o->handle, &o->headers[index], sizeof(WAVEHDR)) == MMSYSERR_NOERROR) {
        ++o->count;
        return 0;
    }
    o->written -= frames;  // 交不出去的这一块就算没收到过
    return frames;
}

// 把已经放完的块销账：从 head 起一块一块看，WHDR_DONE 的才是放完了
void reap(Output* o) {
    while (o->count > 0 && (o->headers[o->head].dwFlags & WHDR_DONE)) {
        o->played += o->framesInBlock[o->head];
        o->head = (o->head + 1) % kBlocks;
        --o->count;
    }
}

}  // namespace

Output* open(int rate, int channels) {
    if (rate <= 0 || channels <= 0 || channels > 2 || rate * kBlockMs / 1000 <= 0) return nullptr;
    Output* o = util::construct<Output>();
    if (!o) return nullptr;
    WAVEFORMATEX format = {};
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = (WORD)channels;
    format.nSamplesPerSec = rate;
    format.wBitsPerSample = 16;
    format.nBlockAlign = (WORD)(channels * 2);
    format.nAvgBytesPerSec = rate * format.nBlockAlign;
    HWAVEOUT handle = nullptr;
    if (waveOutOpen(&handle, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !handle) {
        util::destroy(o);
        return nullptr;
    }
    o->handle = handle;
    o->channels = channels;
    o->rate = rate;
    o->blockFrames = rate * kBlockMs / 1000;
    o->samples = (short*)util::detail::allocObject((size_t)kBlocks * o->blockFrames * channels * sizeof(short));
    bool ok = o->samples != nullptr;
    for (int i = 0; i < kBlocks && ok; ++i) {
        o->headers[i].lpData = (LPSTR)(o->samples + (size_t)i * o->blockFrames * channels);
        o->headers[i].dwBufferLength = o->blockFrames * channels * 2;
        ok = waveOutPrepareHeader(handle, &o->headers[i], sizeof(WAVEHDR)) == MMSYSERR_NOERROR;
    }
    if (!ok) {
        o->handle = nullptr;  // 头都没准备好，~Output 里就不要去解它们了；这里关掉
        for (int i = 0; i < kBlocks; ++i) {
            if (o->headers[i].dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(handle, &o->headers[i], sizeof(WAVEHDR));
            }
        }
        waveOutClose(handle);
        util::destroy(o);
        return nullptr;
    }
    return o;
}

int write(Output* o, const short* pcm, int frames) {
    if (!o || !pcm || frames <= 0) return 0;
    reap(o);
    int offset = 0;
    // 攒着的那一块（或者接在排着的后面的第一块空槽）在第几个：排满 kBlocks 块（此时 pendingFrames 必为 0）就不再收。
    // 和 space() 的 (kBlocks - count) * blockFrames - pendingFrames 严格一致
    while (offset < frames && o->count < kBlocks) {
        const int index = (o->head + o->count) % kBlocks;
        const int room = o->blockFrames - o->pendingFrames;
        const int count = frames - offset < room ? frames - offset : room;
        short* block = o->samples + ((size_t)index * o->blockFrames + o->pendingFrames) * o->channels;
        memcpy(block, pcm + (size_t)offset * o->channels, (size_t)count * o->channels * sizeof(short));
        o->pendingFrames += count;
        offset += count;
        o->written += count;
        if (o->pendingFrames == o->blockFrames) {
            const int lost = queuePending(o);
            if (lost > 0) {
                offset = offset > lost ? offset - lost : 0;
                break;
            }
        }
    }
    return offset;
}

long long queued(Output* o) {
    if (!o) return 0;
    reap(o);
    // 设备里一块都不剩了、手里还攒着不满的一块（声音到头了）：交出去，尾巴才放得完
    if (o->count == 0) queuePending(o);
    return o->written - o->played;
}

int space(Output* o) {
    if (!o) return 0;
    reap(o);
    return (kBlocks - o->count) * o->blockFrames - o->pendingFrames;
}

long long heard(Output* o) {
    if (!o) return 0;
    return o->written - queued(o) - (long long)o->rate * kLatencyMs / 1000;
}

void reset(Output* o) {
    if (!o) return;
    waveOutReset(o->handle);  // 排着的全部回来（标成放完）
    o->head = 0;
    o->count = 0;
    o->pendingFrames = 0;
    o->written = 0;
    o->played = 0;
}

void pause(Output* o) {
    if (!o) return;
    waveOutPause(o->handle);
}

void resume(Output* o) {
    if (!o) return;
    waveOutRestart(o->handle);
}

void close(Output* o) {
    util::destroy(o);
}

}  // namespace audioout
