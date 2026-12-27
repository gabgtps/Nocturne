#pragma once
#include <chrono>
#include <mfreadwrite.h>
#include <shlwapi.h>
#include <thread>
#include <mutex>

// Decode the first few local H.264 or AV1 frames while Media Engine opens the file.
// Keep just the newest frame, even if the UI is busy.
namespace startup {
constexpr WPARAM frame = 0x10000, done = 0x10001;
struct Frame {
    SIZE size{};
    std::vector<DWORD> pixels;
    double time = 0;
};
static Frame latest;
static std::mutex lock;
static std::thread worker;
static std::atomic<bool> running, cancel;
static bool warmed;

static bool Open(const std::wstring& path, IMFAttributes* attr, IMFSourceReader** reader, int clip) {
    if (!path.empty()) return SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), attr, reader));
    // Tiny silent black clip initializes the decoder without opening user files.
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(clip), RT_RCDATA);
    if (!res) return false;
    ComPtr<IStream> input;
    input.Attach(SHCreateMemStream(static_cast<const BYTE*>(LockResource(LoadResource(nullptr, res))), SizeofResource(nullptr, res)));
    ComPtr<IMFByteStream> bytes;
    return input && SUCCEEDED(MFCreateMFByteStreamOnStream(input.Get(), &bytes)) &&
           SUCCEEDED(MFCreateSourceReaderFromByteStream(bytes.Get(), attr, reader));
}

static void Decode(const std::wstring& path, HWND target, LONG generation, int clip = 0) {
    constexpr DWORD video = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFAttributes> attr;
    ComPtr<IMFMediaType> native, raw;
    if (FAILED(MFCreateAttributes(&attr, 1))) return;
    // Keep presentation order for H.264 streams with B-frames.
    if (!Open(path, attr.Get(), &reader, clip) || cancel ||
        FAILED(reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE)) ||
        FAILED(reader->SetStreamSelection(video, TRUE)) ||
        FAILED(reader->GetNativeMediaType(video, 0, &native))) return;
    GUID format{};
    UINT32 w = 0, h = 0;
    if (FAILED(native->GetGUID(MF_MT_SUBTYPE, &format)) || (format != MFVideoFormat_H264 && format != MFVideoFormat_AV1) ||
        FAILED(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &w, &h)) ||
        !w || !h || w > 1920 || h > 1920 || w*h > 1920*1080 || (w|h)%2 ||
        MFGetAttributeUINT32(native.Get(), MF_MT_VIDEO_ROTATION, 0) || FAILED(MFCreateMediaType(&raw))) return;
    raw->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    raw->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    if (FAILED(reader->SetCurrentMediaType(video, nullptr, raw.Get()))) return;

    using Clock = std::chrono::steady_clock;
    auto start = Clock::now();
    LONGLONG origin = 0;
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    for (int i = 0; i < 48 && !cancel; i++) {
        DWORD flags = 0;
        LONGLONG pts = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(video, 0, nullptr, &flags, &pts, &sample)) ||
            !sample || path.empty() || cancel) break;
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            UINT32 width = 0, height = 0;
            raw.Reset();
            if (FAILED(reader->GetCurrentMediaType(video, &raw)) ||
                FAILED(raw->GetGUID(MF_MT_SUBTYPE, &format)) || format != MFVideoFormat_NV12 ||
                FAILED(MFGetAttributeSize(raw.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
                width != w || height < h || height > h+15) break;
        }
        if (!i) origin = pts;
        if (pts < origin || UINT64(pts)-UINT64(origin) > 7500000) break;
        pts -= origin;
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) break;
        Frame next{{LONG(w/2), LONG(h/2)}, std::vector<DWORD>(w*h/4), pts / 1e7};
        BYTE* data = nullptr;
        DWORD length = 0;
        if (FAILED(buffer->Lock(&data, nullptr, &length))) break;
        UINT rows = length == w*h*3/2 ? h : (h+15)&~15u;
        if (length != w*rows*3/2) { buffer->Unlock(); break; }
        // One RGB pixel per 2x2 NV12 block, limited-range BT.709.
        auto channel = [](int v) { return DWORD(std::clamp(v >> 8, 0, 255)); };
        for (UINT y = 0; y < h; y += 2) {
            const BYTE* uv = data + w*rows + y/2*w;
            DWORD* dst = next.pixels.data() + y/2*(w/2);
            for (UINT x = 0; x < w; x += 2) {
                int l = 298*(int(data[y*w+x])-16)+128, u = uv[x]-128, v = uv[x+1]-128;
                dst[x/2] = 0xff000000 | channel(l+459*v)<<16 | channel(l-55*u-136*v)<<8 | channel(l+541*u);
            }
        }
        buffer->Unlock();

        auto due = start + std::chrono::microseconds(pts/10);
        auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(due - Clock::now()).count();
        if (remaining > 0 && !cancel) {
            LARGE_INTEGER wait{};
            wait.QuadPart = -remaining / 100;
            if (timer && wait.QuadPart < 0 && SetWaitableTimer(timer, &wait, 0, nullptr, nullptr, FALSE))
                WaitForSingleObject(timer, 750);
            else std::this_thread::sleep_until(due);
        }
        if (cancel) break;
        std::lock_guard<std::mutex> guard(lock);
        bool post = latest.pixels.empty();
        latest = std::move(next);
        if (post && !PostMessageW(target, WM_APP_MEDIA, frame, generation)) break;
    }
    if (timer) CloseHandle(timer);
}

static void Stop() {
    cancel = true;
    std::lock_guard<std::mutex> guard(lock);
    latest = {};
}

static bool Start(const std::wstring& path, HWND target, LONG generation) {
    if (running || (path.empty() && warmed)) return false;
    if (!path.empty()) {
        if (path.size() < 4 || path[1] != L':' || path[2] != L'\\' ||
            !PathMatchSpecW(path.c_str(), L"*.mp4;*.m4v;*.mov")) return false;
        wchar_t root[]{path[0], L':', L'\\', 0};
        if (GetDriveTypeW(root) != DRIVE_FIXED || (GetFileAttributesW(path.c_str()) &
            (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    }
    if (worker.joinable()) worker.join();
    if (path.empty()) warmed = true;
    cancel = false;
    running = true;
    worker = std::thread([path, target, generation] {
        if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
            if (path.empty()) {
                Decode(path, target, generation, 6);
                if (!cancel) Decode(path, target, generation, 7);
            } else Decode(path, target, generation);
            CoUninitialize();
        }
        if (!path.empty() && !cancel) PostMessageW(target, WM_APP_MEDIA, done, generation);
        running = false;
    });
    return true;
}
}
