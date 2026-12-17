#include "transfer.h"
#include "recognition.h"

#include <cstring>
#include <utility>

OcrWorker::OcrWorker(HWND owner, UINT resultMessage)
    : thread_([this, owner, resultMessage](std::stop_token stop) { Run(stop, owner, resultMessage); }) {}

OcrWorker::~OcrWorker() {
    thread_.request_stop();
    const std::lock_guard lock(mutex_);
    activeScan_.request_stop();
}

void OcrWorker::Submit(size_t captureId, Image image) {
    {
        const std::lock_guard lock(mutex_);
        activeScan_.request_stop();
        result_.reset();
        pending_ = Job{captureId, std::move(image)};
    }
    ready_.notify_one();
}

std::optional<OcrResult> OcrWorker::TakeResult() {
    const std::lock_guard lock(mutex_);
    return std::exchange(result_, std::nullopt);
}

void OcrWorker::Cancel() {
    const std::lock_guard lock(mutex_);
    activeScan_.request_stop();
    pending_.reset();
    result_.reset();
}

void OcrWorker::Run(std::stop_token stop, HWND owner, UINT resultMessage) {
    std::optional<MultilingualOcr> multilingual;
    try {
        multilingual.emplace();
    } catch (...) {
        // Report startup failures through the regular result path.
    }
    while (!stop.stop_requested()) {
        std::optional<Job> job;
        std::stop_token cancel;
        {
            std::unique_lock lock(mutex_);
            if (!ready_.wait(lock, stop, [this] { return pending_.has_value(); }) || stop.stop_requested()) {
                break;
            }
            job = std::exchange(pending_, std::nullopt);
            activeScan_ = std::stop_source{};
            cancel = activeScan_.get_token();
        }

        OcrResult result{job->captureId, {}};
        try {
            if (multilingual && *multilingual) {
                result.layout = RecognizeRegion(*multilingual, job->image, cancel);
            } else {
                result.error = L"OCR is unavailable.";
            }
        } catch (...) {
            result.error = L"Text recognition failed.";
        }

        {
            const std::lock_guard lock(mutex_);
            if (pending_ || cancel.stop_requested() || stop.stop_requested()) {
                continue;
            }
            result_ = std::move(result);
        }
        // Never block the UI thread during shutdown. A full window queue is
        // transient, but losing this notification leaves Scanning visible.
        while (!PostMessageW(owner, resultMessage, 0, 0) && GetLastError() == ERROR_NOT_ENOUGH_QUOTA &&
               !stop.stop_requested() && !cancel.stop_requested()) {
            Sleep(10);
        }
    }
}

bool CopyText(HWND owner, std::wstring_view text) {
    const auto size = (text.size() + 1) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!memory) {
        return false;
    }
    auto* data = static_cast<wchar_t*>(GlobalLock(memory));
    if (!data) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(data, text.data(), text.size() * sizeof(wchar_t));
    data[text.size()] = L'\0';
    GlobalUnlock(memory);
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(owner)) {
            const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
            CloseClipboard();
            if (!copied) {
                GlobalFree(memory);
            }
            return copied;
        }
        Sleep(10);
    }
    GlobalFree(memory);
    return false;
}
