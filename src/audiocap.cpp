#include "audiocap.h"

#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "i18n.h"
#include "util.h"

namespace audiocap {

namespace {

constexpr int kRingSeconds = 1;  // 环形缓冲、每一路的临时缓冲都按 1 秒算
constexpr int kSlotFrames = 2400;  // 待处理的包一条最多这么多帧（50 毫秒），再长的拆成几条
constexpr int kSlots = 32;         // 每一路待处理的包最多这么多条
constexpr int kIdleSamples = kIdleMs * kRate / 1000;
constexpr REFERENCE_TIME kDeviceBuffer = 10000000;  // 向设备要 1 秒的缓冲
// 设备自己的采样率、声道数和要的不一样时由引擎换算
constexpr DWORD kConvert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

template <class T>
void release(T*& pointer) {
    if (pointer) {
        pointer->Release();
        pointer = nullptr;
    }
}

// 一路采集。slots 里是还没放到时间轴上的包
struct Track {
    struct Slot {
        long long start;  // 这一条的第一个样本在时间轴上（帧）
        int frames;
        const float* data = nullptr;  // 这一条的样本（放出一部分之后指向剩下的）；只读，写进槽里的是 pushTrack
    };
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;
    int deviceChannels = 0;  // 向设备要了几路
    bool isMicrophone = false;  // 这一路是麦克风（不是就是输出设备的环回）。路是紧缩着排的，序号说明不了是什么
    Slot* slots = nullptr;
    float* data = nullptr;  // 第 i 条的样本在 data + i * kSlotFrames * deviceChannels
    int head = 0;           // 最早的一条在第几个槽
    int count = 0;          // 存着几条
    long long end = 0;      // 最后一个包在时间轴上的末尾（帧）
    bool seen = false;      // 来过包
    bool lost = false;      // 设备中途没了：从那以后这一路是静音
};

void releaseTrack(Track& track) {
    release(track.capture);
    release(track.client);
    release(track.device);
}

// error 里写「说明」或者「说明（0x错误码）」
void setError(wchar_t* error, size_t errorChars, const wchar_t* what, HRESULT reason) {
    if (!error || !errorChars) return;
    if (FAILED(reason)) {
        wchar_t hex[16] = {};
        _snwprintf_s(hex, 16, _TRUNCATE, L"%08lX", (unsigned long)reason);
        i18n::format(error, errorChars, i18n::Id::CoreErrWithHex, what, hex);
    } else {
        wcsncpy_s(error, errorChars, what, _TRUNCATE);
    }
}

}  // namespace

class Capture {
public:
    ~Capture();
    Track tracks[2];       // 用着的路紧缩着排在前面（麦克风在前、系统声音在后），只勾一个时它就是第 0 路
    int trackCount = 0;    // 用着的路数：1 或 2
    int trackChannels = 0; // 混出来的声道数
    bool ownsCom = false;  // COM 是这里初始化的，close 时收掉
    bool stopped = false;  // 设备的接口已经放掉了（stop 调过），之后只剩环形缓冲和标志
    bool paused = false;
    bool microphoneGone = false;
    bool systemGone = false;

    // 环形缓冲（交错的 16 位样本）：pump 写、take 读，中间一把锁
    CRITICAL_SECTION lock = {};
    short* ring = nullptr;
    int ringFrames = 0;     // 容量（帧）
    long long writePos = 0; // 写到第几帧，只往上走
    int queued = 0;         // 存着的帧数
    bool overflowLogged = false;

    long long written = 0;   // 时间轴上已经混好放进环形缓冲到第几帧
    long long frequency = 0; // QueryPerformanceCounter 的频率
    float* scratch[2] = {};  // 每一路这一拍放到时间轴上的样本
    short* mix = nullptr;    // 混好的
};

Capture::~Capture() {
    for (int t = 0; t < trackCount; ++t) {
        releaseTrack(tracks[t]);
        util::detail::freeObject(tracks[t].slots);
        util::detail::freeObject(tracks[t].data);
        util::detail::freeObject(scratch[t]);
    }
    util::detail::freeObject(ring);
    util::detail::freeObject(mix);
    DeleteCriticalSection(&lock);
    if (ownsCom) CoUninitialize();
}

namespace {

// 打开一路（microphone 为真是麦克风，为假是输出设备的环回）。成功返回 None；失败返回是哪一种，这一路不留东西。
// id 非空时按编号找（得是接着的），空是默认设备
Problem openTrack(Capture* c, int index, bool microphone, const wchar_t* id, wchar_t* error, size_t errorChars) {
    Track& track = c->tracks[index];
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;
    Problem problem = Problem::Other;
    const wchar_t* what = i18n::tr(microphone ? i18n::Id::CoreErrOpenMic : i18n::Id::CoreErrOpenOutputDevice);
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                  (void**)&enumerator);
    bool ok = SUCCEEDED(hr) && enumerator;
    if (!ok) {
        hr = enumerator ? hr : E_NOINTERFACE;
    } else if (id && id[0]) {
        DWORD state = 0;
        hr = enumerator->GetDevice(id, &device);
        if (SUCCEEDED(hr)) hr = device->GetState(&state);
        if (SUCCEEDED(hr) && !(state & DEVICE_STATE_ACTIVE)) hr = AUDCLNT_E_DEVICE_INVALIDATED;
        ok = SUCCEEDED(hr);
        if (!ok) problem = Problem::DeviceMissing;
    } else {
        hr = enumerator->GetDefaultAudioEndpoint(microphone ? eCapture : eRender, eConsole, &device);
        ok = SUCCEEDED(hr) && device;
        if (!ok) {
            const bool none = hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || hr == AUDCLNT_E_DEVICE_INVALIDATED;
            problem = microphone ? (hr == E_ACCESSDENIED ? Problem::MicrophoneBlocked
                                                         : (none ? Problem::NoMicrophone : Problem::Other))
                                 : (none ? Problem::NoOutputDevice : Problem::Other);
        }
    }
    if (ok) {
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
        ok = SUCCEEDED(hr) && client;
        if (!ok && SUCCEEDED(hr)) hr = E_NOINTERFACE;
    }
    if (ok) {
        // 48 kHz 浮点。环回多一个 LOOPBACK
        WAVEFORMATEX format = {};
        format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        format.nChannels = (WORD)track.deviceChannels;
        format.nSamplesPerSec = kRate;
        format.wBitsPerSample = 32;
        format.nBlockAlign = (WORD)(track.deviceChannels * 4);
        format.nAvgBytesPerSec = kRate * format.nBlockAlign;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, kConvert | (microphone ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK),
                                kDeviceBuffer, 0, &format, nullptr);
        ok = SUCCEEDED(hr);
    }
    if (ok) {
        hr = client->GetService(__uuidof(IAudioCaptureClient), (void**)&capture);
        ok = SUCCEEDED(hr) && capture;
        if (!ok && SUCCEEDED(hr)) hr = E_NOINTERFACE;
    }
    if (ok) {
        track.slots = (Track::Slot*)util::detail::allocObject(sizeof(Track::Slot) * kSlots);
        track.data = (float*)util::detail::allocObject(
            (size_t)kSlots * kSlotFrames * track.deviceChannels * sizeof(float));
        ok = track.slots && track.data;
        if (!ok) hr = E_OUTOFMEMORY;
    }
    if (!ok) {
        // 这几种原因本身就是说明，不带错误码
        if (microphone && hr == E_ACCESSDENIED) problem = Problem::MicrophoneBlocked;  // 隐私设置不让用
        setError(error, errorChars, what, problem == Problem::Other ? hr : S_OK);
        release(capture);
        release(client);
        release(device);
        release(enumerator);
        util::detail::freeObject(track.slots);
        util::detail::freeObject(track.data);
        track.slots = nullptr;
        track.data = nullptr;
        return problem;
    }
    track.device = device;
    track.client = client;
    track.capture = capture;
    release(enumerator);
    return Problem::None;
}

// 设备中途没了：这一路关掉，从这以后是静音
void loseTrack(Capture* c, int index) {
    Track& track = c->tracks[index];
    if (track.lost) return;
    track.lost = true;
    track.count = 0;
    track.head = 0;
    releaseTrack(track);
    // 记到哪一路的账上看这一路是什么，不看序号：只勾系统声音时输出设备就是第 0 路。日志带着录到第几秒（设计文档 7.2）
    if (track.isMicrophone) c->microphoneGone = true;
    else c->systemGone = true;
    char line[160] = {};
    _snprintf_s(line, _TRUNCATE, "audio: the %s went away at %lld.%lld s, recording without %s from here",
                track.isMicrophone ? "microphone" : "output device", (long long)(c->written / kRate),
                (long long)(c->written * 10 / kRate % 10), track.isMicrophone ? "it" : "system sound");
    util::logPrint(line);
}

// 每秒看一眼设备还在不在（环回没放音时本来就不交包，光靠包判不出「设备没了」）
void checkDevices(Capture* c) {
    for (int t = 0; t < c->trackCount; ++t) {
        Track& track = c->tracks[t];
        if (track.lost) continue;
        DWORD state = 0;
        const HRESULT hr = track.device->GetState(&state);
        if (FAILED(hr) || !(state & DEVICE_STATE_ACTIVE)) loseTrack(c, t);
    }
}

// 把一个包记进这一路的槽里（太长的拆开；samples 是空的或者是静音包就记成 0）；槽满了丢最旧的。
// measured 是按包上的时刻算出来的时间轴位置（带小数）：放到哪儿由 util::audioPacketStart 定
void pushTrack(Track& track, double measured, const float* samples, int frames) {
    const long long start = util::audioPacketStart(track.seen, track.end, measured);
    int offset = 0;
    while (offset < frames) {
        if (track.count == kSlots) {
            track.head = (track.head + 1) % kSlots;
            --track.count;
            util::logPrint("audio: the capture thread fell behind, dropping captured sound");
        }
        const int index = (track.head + track.count) % kSlots;
        Track::Slot& slot = track.slots[index];
        const int count = frames - offset < kSlotFrames ? frames - offset : kSlotFrames;
        float* target = track.data + (size_t)index * kSlotFrames * track.deviceChannels;
        slot.data = target;
        slot.start = start + offset;
        slot.frames = count;
        if (samples) {
            memcpy(target, samples + (size_t)offset * track.deviceChannels,
                   (size_t)count * track.deviceChannels * sizeof(float));
        } else {
            memset(target, 0, (size_t)count * track.deviceChannels * sizeof(float));
        }
        ++track.count;
        offset += count;
    }
    track.end = start + frames;
    track.seen = true;
}

// 把设备里现成的包都取走。frame、fps、qpc 是这一拍的（见 pump）
void pullTrack(Capture* c, int index, long long frame, int fps, long long qpc) {
    Track& track = c->tracks[index];
    for (int packet = 0; packet < 1000; ++packet) {
        UINT bytes = 0;
        HRESULT hr = track.capture->GetNextPacketSize(&bytes);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
            loseTrack(c, index);
            return;
        }
        if (FAILED(hr) || bytes == 0) return;
        BYTE* data = nullptr;
        UINT frames = 0;
        DWORD flags = 0;
        UINT64 devicePosition = 0;
        UINT64 stamp = 0;
        hr = track.capture->GetBuffer(&data, &frames, &flags, &devicePosition, &stamp);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
            loseTrack(c, index);
            return;
        }
        if (FAILED(hr)) return;  // 这一条这一拍先不取了，下一拍再试
        // 包是 stamp 时刻采到的：换到时间轴上是「这一拍的位置 + (stamp − 抓完的时刻)」（设计文档 4.3）
        const double position =
            (double)frame * kRate / fps + (double)((long long)stamp - qpc) * kRate / (double)c->frequency;
        const float* samples = (const float*)data;
        if (!samples || (flags & AUDCLNT_BUFFERFLAGS_SILENT)) samples = nullptr;
        pushTrack(track, position, samples, (int)frames);
        track.capture->ReleaseBuffer(frames);
    }
}

// 这一路「已经确定有了」的样本到时间轴的哪一帧（设计文档 4.3）：手里有包就是最后一个包的末尾；手里没有、
// 最后一个包离这一拍不到 kIdleMs 也还是它；再久（环回没放音时不交包）就当这一段是空的，算到这一拍往前
// kIdleMs 的地方
long long knownEnd(const Track& track, long long framePosition) {
    if (track.count > 0) {
        const Track::Slot& last = track.slots[(track.head + track.count - 1) % kSlots];
        return last.start + last.frames;
    }
    const long long idle = framePosition - kIdleSamples;
    return track.seen && track.end > idle ? track.end : idle;
}

// 把这一路的包放到时间轴上 [written, written + frames) 这一段：先铺 0（没有包的地方是静音），再一个包一个包地放
void produceTrack(Capture* c, int index, int frames) {
    Track& track = c->tracks[index];
    float* out = c->scratch[index];
    memset(out, 0, (size_t)frames * c->trackChannels * sizeof(float));
    long long cursor = c->written;
    while (track.count > 0 && cursor < c->written + frames) {
        Track::Slot& slot = track.slots[track.head];
        util::SoundPacket packet = {slot.data, slot.start, slot.frames};
        const int left = slot.frames;
        const int advanced = util::placeSoundPacket(
            out + (size_t)(cursor - c->written) * c->trackChannels, c->trackChannels, packet, cursor,
            c->written + frames);
        slot.data = packet.data;
        slot.start = packet.start;
        slot.frames = packet.frames;
        if (slot.frames <= 0) {
            track.head = (track.head + 1) % kSlots;
            --track.count;
        }
        // 时间轴没往前走、包却用掉了，是包整条都在这一段前面（丢掉了）：接着放下一个——环回一启动就交出设备
        // 缓冲里早就有的两个包，在这时停下的话这一路每一拍都只丢不出声。包还在这一段后面的，placeAudio 已经
        // 补着静音把时间轴推到这一段末尾，循环自己就结束了。时间轴和包都没动只会是参数不对：停下，别转个没完
        if (advanced == 0 && slot.frames == left) break;
        cursor += advanced;
    }
}

}  // namespace

int listDevices(bool capture, Device* out, int max) {
    if (!out || max <= 0) return 0;
    // 调用方的 COM 没初始化过时临时初始化一下（界面上调用时早就初始化过了）
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool owns = SUCCEEDED(com);
    int count = 0;
    IMMDeviceEnumerator* enumerator = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   (void**)&enumerator)) &&
        enumerator) {
        IMMDeviceCollection* collection = nullptr;
        if (SUCCEEDED(enumerator->EnumAudioEndpoints(capture ? eCapture : eRender, DEVICE_STATE_ACTIVE, &collection)) &&
            collection) {
            UINT total = 0;
            collection->GetCount(&total);
            for (UINT i = 0; i < total && count < max; ++i) {
                IMMDevice* device = nullptr;
                IPropertyStore* properties = nullptr;
                LPWSTR id = nullptr;
                if (SUCCEEDED(collection->Item(i, &device)) && device && SUCCEEDED(device->GetId(&id)) && id &&
                    SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties)) && properties) {
                    PROPVARIANT name;
                    PropVariantInit(&name);
                    out[count] = Device();
                    wcsncpy_s(out[count].id, 200, id, _TRUNCATE);
                    // 名字先取设备自己的（「麦克风 (…)」带得全），没有再取接口的
                    const PROPERTYKEY keys[2] = {PKEY_Device_FriendlyName, PKEY_DeviceInterface_FriendlyName};
                    for (const PROPERTYKEY& key : keys) {
                        if (out[count].name[0] == 0 && SUCCEEDED(properties->GetValue(key, &name)) &&
                            name.vt == VT_LPWSTR && name.pwszVal) {
                            wcsncpy_s(out[count].name, 128, name.pwszVal, _TRUNCATE);
                        }
                        PropVariantClear(&name);
                    }
                    ++count;
                }
                if (id) CoTaskMemFree(id);
                release(properties);
                release(device);
            }
            release(collection);
        }
        release(enumerator);
    }
    if (owns) CoUninitialize();
    return count;
}

Capture* open(const Config& config, Problem* problem, wchar_t* error, size_t errorChars) {
    if (problem) *problem = Problem::None;
    if (error && errorChars) error[0] = 0;
    if (!config.system && !config.microphone) {
        if (problem) *problem = Problem::Other;
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrNoAudioSelected), S_OK);
        return nullptr;
    }
    Capture* c = util::construct<Capture>();
    if (!c) {
        if (problem) *problem = Problem::Other;
        setError(error, errorChars, i18n::tr(i18n::Id::CoreOutOfMemory), S_OK);
        return nullptr;
    }
    InitializeCriticalSection(&c->lock);
    // COM：抓帧线程没初始化过就按多线程套间初始化；已经初始化成单线程套间的（界面线程）也能用
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
        if (problem) *problem = Problem::Other;
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrInitCom), com);
        util::destroy(c);
        return nullptr;
    }
    // S_FALSE 说明这条线程早初始化过了：这一次调用照样把计数加了 1，当场配平，调用方那一次不动
    if (com == S_FALSE) CoUninitialize();
    // 只有 S_OK（这里亲手初始化的）才记成自己的，close 时收掉
    c->ownsCom = (com == S_OK);
    LARGE_INTEGER frequency = {};
    QueryPerformanceFrequency(&frequency);
    c->frequency = frequency.QuadPart;
    c->trackChannels = config.system ? 2 : 1;
    // 麦克风在前、系统声音跟在后面，紧缩着排：只勾一个时它就是第 0 路（哪一路是什么记在 isMicrophone 上）
    if (config.microphone) {
        c->tracks[c->trackCount].isMicrophone = true;
        c->tracks[c->trackCount++].deviceChannels = c->trackChannels;
    }
    if (config.system) c->tracks[c->trackCount++].deviceChannels = c->trackChannels;

    bool ok = true;
    for (int t = 0; t < c->trackCount && ok; ++t) {
        const bool microphone = c->tracks[t].isMicrophone;
        const Problem kind = openTrack(c, t, microphone, microphone ? config.microphoneId : config.outputId, error,
                                       errorChars);
        if (kind != Problem::None) {
            if (problem) *problem = kind;
            ok = false;
        }
    }
    if (ok) {
        const size_t shorts = (size_t)kRingSeconds * kRate * c->trackChannels;
        const size_t floats = (size_t)kRingSeconds * kRate * c->trackChannels;
        c->ring = (short*)util::detail::allocObject(shorts * sizeof(short));
        c->mix = (short*)util::detail::allocObject(shorts * sizeof(short));
        ok = c->ring && c->mix;
        for (int t = 0; t < c->trackCount && ok; ++t) {
            c->scratch[t] = (float*)util::detail::allocObject(floats * sizeof(float));
            ok = c->scratch[t] != nullptr;
        }
        if (!ok) {
            if (problem) *problem = Problem::Other;
            setError(error, errorChars, i18n::tr(i18n::Id::CoreOutOfMemory), S_OK);
        }
    }
    if (ok) {
        c->ringFrames = kRingSeconds * kRate;
        // 都打开了才启动
        for (int t = 0; t < c->trackCount && ok; ++t) {
            const HRESULT hr = c->tracks[t].client->Start();
            if (FAILED(hr)) {
                if (problem) *problem = Problem::Other;
                setError(error, errorChars,
                         i18n::tr(c->tracks[t].isMicrophone ? i18n::Id::CoreErrStartMic
                                                            : i18n::Id::CoreErrStartSystemAudio),
                         hr);
                ok = false;
            }
        }
    }
    if (!ok) {
        // 前面几路可能已经启动了：先停掉再放（设备的接口是在这条线程上建的，COM 也还开着）
        stop(c);
        util::destroy(c);
        return nullptr;
    }
    return c;
}

void pump(Capture* c, long long frame, int fps, long long qpc) {
    // 停过（设备的接口已经放掉了）再调是调用方的错：设备的指针都是空的了，不看的话会去解引用
    if (!c || c->stopped || c->paused || fps <= 0) return;
    for (int t = 0; t < c->trackCount; ++t) {
        if (!c->tracks[t].lost) pullTrack(c, t, frame, fps, qpc);
    }
    if (frame % fps == 0) checkDevices(c);
    // 能写到哪里：这一拍的位置，并且不超过任何一路已经确定有了的末尾（设计文档 4.3）
    const long long framePosition = llround((double)frame * kRate / fps);
    long long to = framePosition;
    for (int t = 0; t < c->trackCount; ++t) {
        if (c->tracks[t].lost) continue;
        const long long end = knownEnd(c->tracks[t], framePosition);
        if (end < to) to = end;
    }
    long long want = to - c->written;
    if (want <= 0) return;
    // 落后得太多（抓帧线程停了很久）：一次最多写满缓冲
    const int frames = want < kRingSeconds * kRate ? (int)want : kRingSeconds * kRate;
    const float* tracks[2] = {};
    int trackCount = 0;
    for (int t = 0; t < c->trackCount; ++t) {
        if (c->tracks[t].lost) continue;
        produceTrack(c, t, frames);
        tracks[trackCount++] = c->scratch[t];
    }
    util::mixAudio(c->mix, tracks, trackCount, c->trackChannels, frames);

    EnterCriticalSection(&c->lock);
    int room = c->ringFrames - c->queued;
    if (frames > room) {
        // 编码线程一秒多没来取：丢掉最旧的
        c->queued -= frames - room;
        if (!c->overflowLogged) {
            c->overflowLogged = true;
            util::logPrint("audio: the sound ring buffer overflowed, dropping the oldest sound");
        }
    }
    const size_t channels = (size_t)c->trackChannels;
    const int start = (int)(c->writePos % c->ringFrames);
    const int first = c->ringFrames - start < frames ? c->ringFrames - start : frames;
    memcpy(c->ring + (size_t)start * channels, c->mix, (size_t)first * channels * sizeof(short));
    if (frames > first) {
        memcpy(c->ring, c->mix + (size_t)first * channels, (size_t)(frames - first) * channels * sizeof(short));
    }
    c->writePos += frames;
    c->queued += frames;  // 丢掉最旧的已经从 queued 里减过了，满了就是 ringFrames
    LeaveCriticalSection(&c->lock);
    c->written += frames;
}

int take(Capture* c, short* out, int frames) {
    if (!c || !out || frames <= 0) return 0;
    EnterCriticalSection(&c->lock);
    // 最早的一帧在 writePos 往回 queued 帧的地方；环形，最多两段
    const int count = frames < c->queued ? frames : c->queued;
    const size_t channels = (size_t)c->trackChannels;
    const int start = (int)((c->writePos - c->queued) % c->ringFrames);
    const int first = c->ringFrames - start < count ? c->ringFrames - start : count;
    memcpy(out, c->ring + (size_t)start * channels, (size_t)first * channels * sizeof(short));
    if (count > first) {
        memcpy(out + (size_t)first * channels, c->ring, (size_t)(count - first) * channels * sizeof(short));
    }
    c->queued -= count;
    LeaveCriticalSection(&c->lock);
    return count;
}

int channels(const Capture* c) {
    return c ? c->trackChannels : 0;
}

bool trackIsMicrophone(const Capture* c, int index) {
    return c && index >= 0 && index < c->trackCount && c->tracks[index].isMicrophone;
}

void pause(Capture* c) {
    if (!c) return;
    c->paused = true;
    for (int t = 0; t < c->trackCount; ++t) {
        if (!c->tracks[t].lost && c->tracks[t].client) c->tracks[t].client->Stop();
    }
}

void resume(Capture* c) {
    if (!c) return;
    for (int t = 0; t < c->trackCount; ++t) {
        Track& track = c->tracks[t];
        if (track.lost || !track.client) continue;
        // 停着的时候先把设备缓冲里剩的丢掉：暂停期间的（和暂停前最后一二十毫秒的）一概不要
        for (;;) {
            UINT bytes = 0;
            if (FAILED(track.capture->GetNextPacketSize(&bytes)) || bytes == 0) break;
            BYTE* data = nullptr;
            UINT frames = 0;
            DWORD flags = 0;
            UINT64 devicePosition = 0;
            UINT64 stamp = 0;
            if (FAILED(track.capture->GetBuffer(&data, &frames, &flags, &devicePosition, &stamp))) break;
            track.capture->ReleaseBuffer(frames);
        }
        track.head = 0;
        track.count = 0;
        const HRESULT hr = track.client->Start();
        if (FAILED(hr)) loseTrack(c, t);
    }
    c->paused = false;
}

bool microphoneLost(const Capture* c) {
    return c && c->microphoneGone;
}

bool systemLost(const Capture* c) {
    return c && c->systemGone;
}

void stop(Capture* c) {
    if (!c || c->stopped) return;
    // 设备的接口是在抓帧线程上建的，就在那条线程上、COM 还初始化着的时候放：编码线程不一定初始化过 COM
    for (int t = 0; t < c->trackCount; ++t) {
        if (c->tracks[t].client) c->tracks[t].client->Stop();
        releaseTrack(c->tracks[t]);
    }
    c->stopped = true;
}

void close(Capture* c) {
    if (!c) return;
    stop(c);  // 调用方没有在抓帧线程上 stop 过（同一条线程上 open、pump、close 的用法）
    util::destroy(c);
}

}  // namespace audiocap
