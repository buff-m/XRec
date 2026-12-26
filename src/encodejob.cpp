#include "encodejob.h"

#include <process.h>
#include <stdio.h>
#include <string.h>

#include "i18n.h"

EncodeJob::EncodeJob(FrameStore* store, gifenc::Encoder* encoder, int fps, const wchar_t* path)
    : store_(store), encoder_(encoder), fps_(fps) {
    if (path) wcsncpy(path_, path, MAX_PATH - 1);
}

EncodeJob::~EncodeJob() {
    if (thread_) CloseHandle(thread_);
}

bool EncodeJob::start(HWND notify, UINT message, char* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    notify_ = notify;
    message_ = message;
    thread_ = (HANDLE)_beginthreadex(nullptr, 0, &EncodeJob::threadMain, this, 0, nullptr);
    if (thread_) return true;
    if (error && errorChars) {
        strncpy(error, i18n::trU8(i18n::U8Id::EncodeJobStartThreadFailed), errorChars - 1);
        error[errorChars - 1] = 0;
    }
    return false;
}

bool EncodeJob::wait() {
    if (thread_) {
        WaitForSingleObject(thread_, INFINITE);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    return ok_;
}

unsigned __stdcall EncodeJob::threadMain(void* self) {
    EncodeJob* job = (EncodeJob*)self;
    FrameStoreReader reader;
    wchar_t readerError[256] = {};
    if (reader.open(job->store_->path(), readerError, 256)) {
        gifenc::EncodeOptions options;
        options.fps = job->fps_;
        job->total_ = reader.frameCount();
        options.totalFrames = reader.frameCount();
        options.progressCtx = job;
        options.onProgress = &EncodeJob::onProgress;
        options.source = gifenc::makeFrameSource(&reader);
        job->ok_ = gifenc::encode(job->encoder_, options, job->path_, job->error_, sizeof(job->error_));
    } else {
        WideCharToMultiByte(CP_UTF8, 0, readerError, -1, job->error_, sizeof(job->error_), nullptr, nullptr);
    }
    PostMessageW(job->notify_, job->message_, 0, 0);  // notify 为空时什么也不做
    return 0;
}

void EncodeJob::onProgress(void* ctx, long long done, long long) {
    ((EncodeJob*)ctx)->done_ = done;
}
