#include "app.h"
#include <atomic>
#include <d3d11_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>
#include <thread>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

// Membuat salinan H.264 seukuran layar di thread terpisah; file asli tidak disentuh.

#define TRY(x) if (FAILED(hr = (x))) return hr

static std::thread g_thread;
static std::atomic<bool> g_cancel;

static HRESULT Convert(const std::wstring& src, const std::wstring& dst, UINT w, UINT h, HWND notify, bool gpu) {
    HRESULT hr;
    ComPtr<ID3D11Device> d3d;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<IMFAttributes> ra, wa;
    TRY(MFCreateAttributes(&ra, 3));
    TRY(MFCreateAttributes(&wa, 3));
    ra->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    if (gpu) {
        TRY(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                              D3D11_SDK_VERSION, &d3d, nullptr, nullptr));
        ComPtr<ID3D11Multithread> mt;
        if (SUCCEEDED(d3d.As(&mt))) mt->SetMultithreadProtected(TRUE);
        UINT token;
        TRY(MFCreateDXGIDeviceManager(&token, &manager));
        TRY(manager->ResetDevice(d3d.Get(), token));
        ra->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, manager.Get());
        wa->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, manager.Get());
        wa->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    }

    const DWORD kVideo = DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> native, raw, out;
    TRY(MFCreateSourceReaderFromURL(src.c_str(), ra.Get(), &reader));
    TRY(reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE));
    TRY(reader->SetStreamSelection(kVideo, TRUE));
    TRY(reader->GetNativeMediaType(kVideo, 0, &native));
    UINT32 num = 30, den = 1;
    MFGetAttributeRatio(native.Get(), MF_MT_FRAME_RATE, &num, &den);
    if (!num || !den) num = 30, den = 1;

    TRY(MFCreateMediaType(&raw));
    raw->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    raw->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(raw.Get(), MF_MT_FRAME_SIZE, w, h);
    TRY(reader->SetCurrentMediaType(kVideo, nullptr, raw.Get()));
    raw.Reset();
    TRY(reader->GetCurrentMediaType(kVideo, &raw));

    TRY(MFCreateMediaType(&out));
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    out->SetUINT32(MF_MT_AVG_BITRATE, UINT32(double(w) * h * num / den * 0.1));
    out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, num, den);
    MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    ComPtr<IMFSinkWriter> writer;
    DWORD stream;
    TRY(MFCreateSinkWriterFromURL(dst.c_str(), nullptr, wa.Get(), &writer));
    TRY(writer->AddStream(out.Get(), &stream));
    TRY(writer->SetInputMediaType(stream, raw.Get(), nullptr));
    TRY(writer->BeginWriting());

    PROPVARIANT pv;
    PropVariantInit(&pv);
    LONGLONG total = 0;
    if (SUCCEEDED(reader->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &pv)))
        total = LONGLONG(pv.uhVal.QuadPart);
    int last = -1;
    for (;;) {
        if (g_cancel) return E_ABORT;
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        TRY(reader->ReadSample(kVideo, 0, nullptr, &flags, &ts, &sample));
        if (flags & MF_SOURCE_READERF_ERROR) return E_FAIL;
        if (sample) TRY(writer->WriteSample(stream, sample.Get()));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        int pct = total ? int(ts * 100 / total) : 0;
        if (pct != last) PostMessageW(notify, WM_APP_OPTIMIZE, last = pct, 0);
    }
    return writer->Finalize();
}

void OptimizeStart(const std::wstring& src, const std::wstring& dst, UINT w, UINT h, HWND notify) {
    OptimizeCancel();
    g_cancel = false;
    g_thread = std::thread([=] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        std::wstring part = dst + L".part.mp4";
        HRESULT hr = Convert(src, part, w, h, notify, true);
        if (FAILED(hr) && !g_cancel) hr = Convert(src, part, w, h, notify, false);
        bool ok = SUCCEEDED(hr) && MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (!ok) DeleteFileW(part.c_str());
        MFShutdown();
        CoUninitialize();
        if (!g_cancel) PostMessageW(notify, WM_APP_OPTIMIZE, ok ? OPT_DONE : OPT_FAILED, 0);
    });
}

void OptimizeCancel() {
    g_cancel = true;
    if (g_thread.joinable()) g_thread.join();
}
