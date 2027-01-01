#include "app.h"
#include <algorithm>
#include <atomic>
#include <d3d11_4.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <chrono>
#include <deque>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
#include "startup.h"
#include "blood_fx.h"

// Capped streams share one presentation timer.
struct Output {
    SIZE size{}, native{};
    ComPtr<IUnknown> content;
    ComPtr<IDXGISwapChain1> chain;
};
struct Extra {
    std::wstring path;
    LONG generation;
    ComPtr<IMFMediaEngineEx> engine;
    Output output;
    bool capped, ready = false;
};
static std::vector<Extra> extras;
static LONG nextExtra;
static Output primary;
static PTP_TIMER frameTimer;
using Clock = std::chrono::steady_clock;
static Clock::time_point deadline;
static void ScheduleFrame();
static void Compose();
static Output& OutputFor(const std::wstring& path) {
    for (auto& e : extras) if (!_wcsicmp(e.path.c_str(), path.c_str())) return e.output;
    return primary;
}

static HWND g_notify;
static HWND g_wall;
static LONG g_gen;
static bool g_paused;
static bool g_mfStarted;
static bool g_ready, g_prepared;
static std::wstring g_preload;
static UINT_PTR g_preloadTimer;
static std::wstring g_pendingSource;
constexpr UINT_PTR kPreloadSource = 3, kPlaybackSource = 4;
static UINT_PTR g_sourceTimer;
static ComPtr<ID3D11Device> g_d3d;
static ComPtr<IMFDXGIDeviceManager> g_manager;
static ComPtr<IDCompositionDevice> g_dcomp;
static ComPtr<IDCompositionTarget> g_target;
static ComPtr<IDCompositionVisual> g_root;
static ComPtr<IDCompositionSurface> backdrop;
static ComPtr<IDCompositionSurface> g_startSurface;
static double g_startTime;
static bool g_swapReady;
static HWND g_pvWnd;
static SIZE g_pvSize;
static ComPtr<IDCompositionTarget> g_pvTarget;
static ComPtr<IDCompositionSurface> g_overlay;
static SIZE g_overlaySize;
static ComPtr<IMFMediaEngineEx> g_engine;
static std::mutex g_retireLock;
static std::deque<ComPtr<IMFMediaEngineEx>> g_retired;
static PTP_WORK g_retireWork;
static ComPtr<IMFMediaEngineEx> g_previous;
static UINT_PTR g_retireTimer;
static blood_fx::Api g_bloodApi;
static uint64_t g_bloodHandle;
static ComPtr<IDCompositionSurface> g_bloodSurface;
static std::vector<uint8_t> g_bloodPixels;
static SIZE g_bloodSize{640, 360};
static Clock::time_point g_bloodLastTick;

static void CloseBloodFx() {
    if (g_bloodHandle && g_bloodApi.destroy) g_bloodApi.destroy(g_bloodHandle);
    g_bloodHandle = 0;
    g_bloodSurface.Reset();
    g_bloodPixels.clear();
    g_bloodLastTick = {};
}

static void CALLBACK RetireEngine(PTP_CALLBACK_INSTANCE, void*, PTP_WORK) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
    {
        ComPtr<IMFMediaEngineEx> engine;
        {
            std::lock_guard<std::mutex> guard(g_retireLock);
            engine = std::move(g_retired.front());
            g_retired.pop_front();
        }
        engine->Shutdown();
    }
    CoUninitialize();
}

class Notify : public IMFMediaEngineNotify {
    std::atomic<ULONG> refs{1};
    LONG gen;
public:
    explicit Notify(LONG g) : gen(g) {}
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IMFMediaEngineNotify)) {
            *out = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = --refs;
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP EventNotify(DWORD ev, DWORD_PTR, DWORD) override {
        if (ev == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA || ev == MF_MEDIA_ENGINE_EVENT_FORMATCHANGE ||
            ev == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY || ev == MF_MEDIA_ENGINE_EVENT_ERROR)
            PostMessageW(g_notify, WM_APP_MEDIA, ev, gen);
        return S_OK;
    }
};

static void StopPreloadTimer() {
    if (g_preloadTimer) KillTimer(g_notify, g_preloadTimer);
    g_preloadTimer = 0;
}

static void CancelPendingSource() {
    if (g_sourceTimer) KillTimer(g_notify, g_sourceTimer);
    g_sourceTimer = 0;
    g_pendingSource.clear();
}

static void Retire(ComPtr<IMFMediaEngineEx> engine) {
    if (!engine) return;
    if (g_retireWork) {
        std::lock_guard<std::mutex> guard(g_retireLock);
        g_retired.push_back(std::move(engine));
        SubmitThreadpoolWork(g_retireWork);
    } else {
        engine->Shutdown();
    }
}

static void RetirePrevious() {
    if (g_retireTimer) KillTimer(g_notify, g_retireTimer);
    g_retireTimer = 0;
    Retire(std::move(g_previous));
}

static void CALLBACK RetireTimeout(HWND, UINT, UINT_PTR, DWORD) { RetirePrevious(); }

static void CloseEngine(bool switching = false) {
    CloseBloodFx();
    CancelPendingSource();
    startup::Stop();
    g_startSurface.Reset();
    g_startTime = 0;
    g_swapReady = false;
    StopPreloadTimer();
    g_preload.clear();
    g_gen++;
    g_ready = false;
    g_prepared = false;
    RetirePrevious();
    g_previous = std::move(g_engine);
    // Shutdown can stall the shared GPU while the replacement is starting.
    if (!switching || !g_previous || !(g_retireTimer = SetTimer(g_notify, 5, 800, RetireTimeout)))
        RetirePrevious();
    primary = {};
}

static bool UploadSurface(IDCompositionSurface* surface, const void* bits, SIZE size) {
    ComPtr<IDXGISurface> surf;
    POINT o{};
    if (FAILED(surface->BeginDraw(nullptr, IID_PPV_ARGS(&surf), &o))) return false;
    ComPtr<ID3D11Texture2D> tex;
    if (SUCCEEDED(surf.As(&tex))) {
        ComPtr<ID3D11DeviceContext> ctx;
        g_d3d->GetImmediateContext(&ctx);
        D3D11_BOX box{UINT(o.x), UINT(o.y), 0, UINT(o.x + size.cx), UINT(o.y + size.cy), 1};
        ctx->UpdateSubresource(tex.Get(), 0, &box, bits, size.cx * 4, 0);
    }
    return SUCCEEDED(surface->EndDraw()) && tex;
}

static D2D_MATRIX_3X2_F VideoTransform(const Output& out, float mw, float mh) {
    float sx = mw / out.size.cx, sy = mh / out.size.cy;
    switch (WallpaperFit()) {
    case Fit::Fill: sx = sy = std::max(sx, sy); break;
    case Fit::FitInside: sx = sy = std::min(sx, sy); break;
    case Fit::Center:
        sx = out.native.cx ? float(out.native.cx) / out.size.cx : 1;
        sy = out.native.cy ? float(out.native.cy) / out.size.cy : 1;
        break;
    case Fit::Stretch: break;
    }
    float dx = (mw - out.size.cx * sx) / 2, dy = (mh - out.size.cy * sy) / 2;
    return {sx, 0, 0, sy, dx, dy};
}

static void PlaceVideo(IDCompositionVisual* frame, IDCompositionVisual* video, const Output& out, float mw, float mh) {
    auto transform = VideoTransform(out, mw, mh);
    frame->SetClip(D2D_RECT_F{0, 0, mw, mh});
    video->SetTransform(transform);
    video->SetContent(out.content.Get());
    frame->AddVisual(video, TRUE, nullptr);
    if (transform._31 > 0.5f || transform._32 > 0.5f) {
        if (!backdrop && SUCCEEDED(g_dcomp->CreateSurface(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE, &backdrop))) {
            DWORD black = 0xff000000;
            if (!UploadSurface(backdrop.Get(), &black, {1, 1})) backdrop.Reset();
        }
        ComPtr<IDCompositionVisual> bars;
        if (backdrop && SUCCEEDED(g_dcomp->CreateVisual(&bars))) {
            bars->SetContent(backdrop.Get());
            bars->SetTransform(D2D_MATRIX_3X2_F{mw, 0, 0, mh, 0, 0});
            frame->AddVisual(bars.Get(), FALSE, video);
        }
    }
}

static void BuildPreview() {
    if (!g_dcomp) return;
    if (!g_pvWnd) {
        g_pvTarget.Reset();
        g_overlay.Reset();
        return;
    }
    if (!g_pvTarget && FAILED(g_dcomp->CreateTargetForHwnd(g_pvWnd, TRUE, &g_pvTarget))) return;
    ComPtr<IDCompositionVisual> root, v, over;
    if (FAILED(g_dcomp->CreateVisual(&root)) || FAILED(g_dcomp->CreateVisual(&v)) || FAILED(g_dcomp->CreateVisual(&over)))
        return;
    auto& preview = OutputFor(PreviewPath());
    auto screen = PreviewDisplaySize();
    if (g_preload.empty() && preview.content && screen.cx > 0 && screen.cy > 0) {
        ComPtr<IDCompositionVisual> video;
        if (FAILED(g_dcomp->CreateVisual(&video))) return;
        PlaceVideo(v.Get(), video.Get(), preview, float(screen.cx), float(screen.cy));
        float scale = std::min(float(g_pvSize.cx) / screen.cx, float(g_pvSize.cy) / screen.cy);
        float x = (g_pvSize.cx - screen.cx * scale) / 2, y = (g_pvSize.cy - screen.cy * scale) / 2;
        v->SetTransform(D2D_MATRIX_3X2_F{scale, 0, 0, scale, x, y});
    }
    root->AddVisual(v.Get(), TRUE, nullptr);
    if (g_overlay) over->SetContent(g_overlay.Get());
    root->AddVisual(over.Get(), TRUE, v.Get());
    g_pvTarget->SetRoot(root.Get());
}

void PlayerSetOverlay(const void* bits, SIZE size) {
    if (!g_dcomp || !g_pvWnd) return;
    bool fresh = !g_overlay || size.cx != g_overlaySize.cx || size.cy != g_overlaySize.cy;
    if (fresh) {
        g_overlay.Reset();
        g_overlaySize = size;
        if (FAILED(g_dcomp->CreateSurface(size.cx, size.cy, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &g_overlay)))
            return;
    }
    if (!UploadSurface(g_overlay.Get(), bits, size)) return;
    if (fresh) BuildPreview();
    g_dcomp->Commit();
}

void PlayerSetPreview(HWND wnd, SIZE size) {
    if (wnd != g_pvWnd) g_pvTarget.Reset();
    g_pvWnd = wnd;
    g_pvSize = size;
    BuildPreview();
    if (g_dcomp) g_dcomp->Commit();
}

bool PlayerInit(HWND notify) {
    g_notify = notify;
    if (FAILED(MFStartup(MF_VERSION))) return false;
    g_mfStarted = true;
    frameTimer = CreateThreadpoolTimer([](PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) {
        PostMessageW(g_notify, WM_APP_FRAME, 0, 0);
    }, nullptr, nullptr);
    if (!frameTimer) { PlayerShutdown(); return false; }
    g_retireWork = CreateThreadpoolWork(RetireEngine, nullptr, nullptr);

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                 D3D11_SDK_VERSION, &g_d3d, nullptr, nullptr))) {
        PlayerShutdown();
        return false;
    }
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(g_d3d.As(&mt))) mt->SetMultithreadProtected(TRUE);

    UINT token;
    ComPtr<IDXGIDevice> dxgi;
    if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &g_manager)) &&
        SUCCEEDED(g_manager->ResetDevice(g_d3d.Get(), token)) &&
        SUCCEEDED(g_d3d.As(&dxgi)) &&
        SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&g_dcomp)))) return true;
    PlayerShutdown();
    return false;
}

bool PlayerAttach(HWND wall) {
    g_wall = wall;
    g_target.Reset();
    g_root.Reset();
    if (!g_dcomp || !wall) return false;
    if (FAILED(g_dcomp->CreateTargetForHwnd(wall, FALSE, &g_target)) ||
        FAILED(g_dcomp->CreateVisual(&g_root)))
        return false;
    g_target->SetRoot(g_root.Get());
    g_dcomp->Commit();
    PlayerLayout();
    return true;
}

void PlayerClose() {
    CloseEngine();
    Compose();
}

SIZE PlayerVideoSize() {
    if (g_bloodHandle) return g_bloodSize;
    DWORD w = 0, h = 0;
    if (g_ready && g_preload.empty()) g_engine->GetNativeVideoSize(&w, &h);
    return {LONG(w), LONG(h)};
}

static bool CreateEngine(ComPtr<IMFMediaEngineEx>& result, LONG generation) {
    ComPtr<IMFMediaEngineClassFactory> factory;
    ComPtr<IMFAttributes> attr;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<Notify> notify;
    notify.Attach(new Notify(generation));
    if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(MFCreateAttributes(&attr, 3)))
        return false;
    attr->SetUINT32(MF_LOW_LATENCY, TRUE);
    attr->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get());
    attr->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, g_manager.Get());
    attr->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    if (FAILED(factory->CreateInstance(MF_MEDIA_ENGINE_FORCEMUTE, attr.Get(), &engine)) ||
        FAILED(engine.As(&result)))
        return false;

    result->SetLoop(TRUE);
    result->SetAutoPlay(FALSE);
    return true;
}

void PlayerPrepare() {
    if (!g_dcomp) return;
    if (!g_engine) g_prepared = CreateEngine(g_engine, g_gen);
    if (!FrameLimit()) startup::Start({}, g_notify, g_gen);
}

static void CALLBACK PausePreload(HWND, UINT, UINT_PTR timer, DWORD) {
    if (timer != g_preloadTimer || g_preload.empty()) return;
    StopPreloadTimer();
    g_engine->Pause();
    g_engine->SetCurrentTime(0);
}

static bool OpenSource(const std::wstring& path) {
    if (!g_preload.empty() && g_preload == path) {
        StopPreloadTimer();
        g_preload.clear();
        if (g_ready) {
            if (g_engine->GetCurrentTime() > 0) g_engine->SetCurrentTime(0);
            PlayerLayout();
            PlayerSetPaused(g_paused);
        }
        return true;
    }
    if (g_engine && !g_prepared) PlayerClose();
    g_prepared = false;
    if (!g_engine && !CreateEngine(g_engine, g_gen)) return false;
    BSTR url = SysAllocString(path.c_str());
    HRESULT hr = g_engine->SetSource(url);
    SysFreeString(url);
    return SUCCEEDED(hr);
}

static void CALLBACK BeginSource(HWND, UINT, UINT_PTR timer, DWORD) {
    if (timer != g_sourceTimer) return;
    auto path = std::move(g_pendingSource);
    CancelPendingSource();
    if (timer == kPreloadSource) {
        if (OpenSource(path)) g_preload = path;
        else CloseEngine();
    } else if (!OpenSource(path)) {
        PostMessageW(g_notify, WM_APP_MEDIA, MF_MEDIA_ENGINE_EVENT_ERROR, g_gen);
    }
}

static bool OpenBloodFx(const std::wstring& path) {
    if (!g_dcomp || !g_bloodApi.EnsureLoaded()) return false;
    CloseEngine();
    uint32_t preset = blood_fx::PresetId(path);
    g_bloodHandle = g_bloodApi.create(preset, UINT(g_bloodSize.cx), UINT(g_bloodSize.cy));
    if (!g_bloodHandle) return false;
    if (FAILED(g_dcomp->CreateSurface(g_bloodSize.cx, g_bloodSize.cy, DXGI_FORMAT_B8G8R8A8_UNORM,
                                      DXGI_ALPHA_MODE_IGNORE, &g_bloodSurface))) {
        CloseBloodFx();
        return false;
    }
    g_bloodPixels.resize(size_t(g_bloodSize.cx) * size_t(g_bloodSize.cy) * 4);
    g_bloodLastTick = Clock::now();
    if (g_bloodApi.render(g_bloodHandle, 0.0f, g_bloodPixels.data(), g_bloodPixels.size()) < 0 ||
        !UploadSurface(g_bloodSurface.Get(), g_bloodPixels.data(), g_bloodSize)) {
        CloseBloodFx();
        return false;
    }
    primary.size = g_bloodSize;
    primary.native = g_bloodSize;
    primary.content = g_bloodSurface;
    Compose();
    ScheduleFrame();
    return true;
}

bool PlayerOpen(const std::wstring& path) {
    if (!g_dcomp) return false;
    if (blood_fx::IsPath(path)) return OpenBloodFx(path);
    if (g_sourceTimer == kPlaybackSource) PlayerClose();
    else CancelPendingSource();
    if (g_preload.empty() && !g_prepared && g_engine) CloseEngine(true);
    if (!g_engine && g_pvWnd) PlayerPrepare();
    // Let the fast reader deliver initial frames before both decoders compete.
    if (!FrameLimit() && g_engine && g_prepared && !g_paused && startup::Start(path, g_notify, g_gen)) {
        g_pendingSource = path;
        g_sourceTimer = SetTimer(g_notify, kPlaybackSource, 95, BeginSource);
        if (g_sourceTimer) return true;
        g_pendingSource.clear();
    }
    return OpenSource(path);
}

void PlayerCancelPreload() {
    if (g_sourceTimer == kPreloadSource) CancelPendingSource();
    if (!g_preload.empty()) CloseEngine();
}

void PlayerPreload(const std::wstring& path) {
    if (!g_dcomp || path.empty() || path == g_preload || (g_engine && !g_prepared && g_preload.empty())) return;
    PlayerCancelPreload();
    PlayerPrepare();
    g_pendingSource = path;
    g_sourceTimer = SetTimer(g_notify, kPreloadSource, 250, BeginSource);
    if (!g_sourceTimer) g_pendingSource.clear();
}

static void Compose() {
    if (!g_dcomp || !g_root) return;
    int ox = GetSystemMetrics(SM_XVIRTUALSCREEN), oy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_root->RemoveAllVisuals();
    for (auto& d : Displays()) {
        auto& out = OutputFor(d.path);
        if (!out.content || (&out == &primary && !g_preload.empty())) continue;
        auto& m = d.bounds;
        float mw = float(m.right - m.left), mh = float(m.bottom - m.top);
        ComPtr<IDCompositionVisual> frame, video;
        if (FAILED(g_dcomp->CreateVisual(&frame)) || FAILED(g_dcomp->CreateVisual(&video))) continue;
        frame->SetOffsetX(float(m.left - ox));
        frame->SetOffsetY(float(m.top - oy));
        PlaceVideo(frame.Get(), video.Get(), out, mw, mh);
        g_root->AddVisual(frame.Get(), TRUE, nullptr);
    }
    BuildPreview();
    g_dcomp->Commit();
}

static void PresentStartup() {
    startup::Frame next;
    {
        std::lock_guard<std::mutex> guard(startup::lock);
        if (startup::cancel || startup::latest.pixels.empty()) return;
        next = std::move(startup::latest);
        startup::latest = {};
    }
    if (g_paused || !g_root || !g_dcomp) return;
    auto size = next.size;
    bool first = !g_startSurface;
    if (first && FAILED(g_dcomp->CreateSurface(size.cx, size.cy, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                DXGI_ALPHA_MODE_IGNORE, &g_startSurface))) return;
    if (!UploadSurface(g_startSurface.Get(), next.pixels.data(), size)) {
        if (first) g_startSurface.Reset();
        return;
    }
    g_startTime = next.time;
    if (first) {
        primary.size = size;
        primary.content = g_startSurface;
        Compose();
    } else g_dcomp->Commit();
}

static bool Configure(IMFMediaEngineEx* engine, Output& out) {
    DWORD w = 0, h = 0;
    if (FAILED(engine->GetNativeVideoSize(&w, &h)) || !w || !h) return false;
    // Keep the full aspect ratio without allocating an oversized presentation buffer.
    SIZE native{LONG(w), LONG(h)};
    double scale = 0;
    for (auto& d : Displays()) {
        if (&OutputFor(d.path) != &out) continue;
        auto& r = d.bounds;
        scale = std::max({scale, double(r.right - r.left) / w, double(r.bottom - r.top) / h});
    }
    if (scale > 0 && scale < 1) {
        w = (DWORD(w * scale + 1) & ~1u);
        h = (DWORD(h * scale + 1) & ~1u);
        if (!w || !h) return false;
    }
    if (out.size.cx != LONG(w) || out.size.cy != LONG(h)) out = {};
    else if (out.content && out.native.cx == native.cx && out.native.cy == native.cy) return true;
    out.native = native;
    out.size = {LONG(w), LONG(h)};
    if (FrameLimit()) {
        if (out.chain) return true;
        ComPtr<IDXGIDevice> device;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = w;
        desc.Height = h;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        if (FAILED(g_d3d.As(&device)) || FAILED(device->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateSwapChainForComposition(g_d3d.Get(), &desc, nullptr, &out.chain))) return false;
        out.content = out.chain;
        return true;
    }
    RECT dst{0, 0, LONG(w), LONG(h)};
    MFVideoNormalizedRect src{0, 0, 1, 1};
    if (FAILED(engine->UpdateVideoStream(&src, &dst, nullptr))) return false;
    if (!out.content) {
        HANDLE handle = nullptr;
        if (FAILED(engine->GetVideoSwapchainHandle(&handle)) || !handle) return false;
        g_dcomp->CreateSurfaceFromHandle(handle, &out.content);
        CloseHandle(handle);
    }
    return out.content != nullptr;
}

static void ScheduleFrame() {
    if (!frameTimer) return;
    bool hasBlood = g_bloodHandle != 0 && g_bloodSurface != nullptr;
    if (g_paused || (!hasBlood && (!FrameLimit() || ((!primary.chain || !g_preload.empty()) &&
        std::none_of(extras.begin(), extras.end(), [](auto& e) { return e.output.chain != nullptr; }))))) {
        SetThreadpoolTimer(frameTimer, nullptr, 0, 0);
        deadline = {};
        return;
    }
    auto now = Clock::now();
    if (deadline < now) deadline = now;
    LARGE_INTEGER delay;
    delay.QuadPart = -1 - std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count() / 100;
    FILETIME due{delay.LowPart, DWORD(delay.HighPart)};
    SetThreadpoolTimer(frameTimer, &due, 0, 0);
}

static void PresentFrame(IMFMediaEngineEx* engine, Output& out) {
    LONGLONG pts;
    if (!engine || !out.chain || engine->OnVideoStreamTick(&pts) != S_OK) return;
    ComPtr<ID3D11Texture2D> buffer;
    RECT dst{0, 0, out.size.cx, out.size.cy};
    MFVideoNormalizedRect src{0, 0, 1, 1};
    MFARGB black{0, 0, 0, 255};
    if (SUCCEEDED(out.chain->GetBuffer(0, IID_PPV_ARGS(&buffer))) &&
        SUCCEEDED(engine->TransferVideoFrame(buffer.Get(), &src, &dst, &black)))
        out.chain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
}

void PlayerFrame() {
    bool hasBlood = g_bloodHandle != 0 && g_bloodSurface != nullptr;
    if (g_paused || (!hasBlood && !FrameLimit()) || deadline == Clock::time_point{}) return;
    auto now = Clock::now();
    if (now >= deadline) {
        if (hasBlood) {
            float dt = std::chrono::duration<float>(now - g_bloodLastTick).count();
            if (dt < 0.0f || dt > 0.1f) dt = 0.016f;
            g_bloodLastTick = now;
            if (g_bloodApi.render(g_bloodHandle, dt, g_bloodPixels.data(), g_bloodPixels.size()) > 0 &&
                UploadSurface(g_bloodSurface.Get(), g_bloodPixels.data(), g_bloodSize)) {
                g_dcomp->Commit();
            }
        }
        if (FrameLimit()) {
            if (g_preload.empty()) PresentFrame(g_engine.Get(), primary);
            for (auto& e : extras) PresentFrame(e.engine.Get(), e.output);
        }
        int fps = FrameLimit() ? FrameLimit() : 60;
        auto period = std::chrono::nanoseconds(1000000000 / fps);
        deadline += std::chrono::duration_cast<Clock::duration>(period);
        if (deadline < now) deadline = now + std::chrono::duration_cast<Clock::duration>(period);
    }
    ScheduleFrame();
}

void PlayerLayout() {
    if (g_ready && !g_startSurface && !Configure(g_engine.Get(), primary) && FrameLimit())
        PostMessageW(g_notify, WM_APP_MEDIA, MF_MEDIA_ENGINE_EVENT_ERROR, g_gen);
    Compose();
    ScheduleFrame();
}

void PlayerSetPaused(bool paused) {
    g_paused = paused;
    for (auto& e : extras) if (e.ready) {
        if (paused) e.engine->Pause();
        else e.engine->Play();
    }
    ScheduleFrame();
    if (!g_ready) return;
    if (paused) g_engine->Pause();
    else if (g_preload.empty()) g_engine->Play();
}

void PlayerSyncDisplays() {
    auto& screens = Displays();
    if (!g_dcomp || screens.empty()) return;
    std::erase_if(extras, [&](Extra& e) {
        if (e.engine && e.capped == bool(FrameLimit()) && _wcsicmp(e.path.c_str(), screens.front().path.c_str()) &&
            std::any_of(screens.begin(), screens.end(), [&](auto& d) { return !_wcsicmp(d.path.c_str(), e.path.c_str()); }))
            return false;
        Retire(std::move(e.engine));
        return true;
    });
    for (auto& d : screens) {
        if (d.path.empty() || !_wcsicmp(d.path.c_str(), screens.front().path.c_str()) ||
            &OutputFor(d.path) != &primary) continue;
        auto& e = extras.emplace_back(Extra{d.path, --nextExtra, {}, {}, bool(FrameLimit())});
        if (!CreateEngine(e.engine, e.generation)) {
            PostMessageW(g_notify, WM_APP_MEDIA, MF_MEDIA_ENGINE_EVENT_ERROR, e.generation);
            continue;
        }
        BSTR url = SysAllocString(d.path.c_str());
        HRESULT hr = e.engine->SetSource(url);
        SysFreeString(url);
        if (FAILED(hr)) PostMessageW(g_notify, WM_APP_MEDIA, MF_MEDIA_ENGINE_EVENT_ERROR, e.generation);
    }
    for (auto& e : extras) if (e.ready) Configure(e.engine.Get(), e.output);
    PlayerLayout();
}

static bool ExtraEvent(Extra& e, WPARAM ev) {
    if (!e.engine) return ev != MF_MEDIA_ENGINE_EVENT_ERROR;
    if (ev == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) {
        e.ready = e.engine->HasVideo() && (e.capped || SUCCEEDED(e.engine->EnableWindowlessSwapchainMode(TRUE)));
        if (!e.ready) ev = MF_MEDIA_ENGINE_EVENT_ERROR;
        else if (!g_paused) e.engine->Play();
    }
    if (ev == MF_MEDIA_ENGINE_EVENT_ERROR) {
        e.engine->Shutdown();
        e.engine.Reset();
        e.ready = false;
        e.output = {};
    } else if (e.ready) {
        if (!e.capped && ev != MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) e.output.content.Reset();
        if (!Configure(e.engine.Get(), e.output) && e.capped)
            PostMessageW(g_notify, WM_APP_MEDIA, MF_MEDIA_ENGINE_EVENT_ERROR, e.generation);
    }
    Compose();
    ScheduleFrame();
    return ev != MF_MEDIA_ENGINE_EVENT_ERROR;
}

static void SwitchToEngine() {
    startup::Stop();
    g_startSurface.Reset();
    primary.content.Reset();
    PlayerLayout();
    RetirePrevious();
}

bool PlayerOnEvent(WPARAM ev, LPARAM gen) {
    if (gen < 0) {
        for (auto& e : extras) if (e.generation == gen) return ExtraEvent(e, ev);
        return true;
    }
    if (gen != g_gen || !g_engine) return true;
    if (ev == startup::frame) {
        if (g_swapReady && g_startSurface && g_startTime >= 0.30) SwitchToEngine();
        else PresentStartup();
        return true;
    }
    if (ev == startup::done) {
        if (g_sourceTimer == kPlaybackSource) BeginSource(g_notify, 0, kPlaybackSource, 0);
        if (g_swapReady && g_startSurface) SwitchToEngine();
        return true;
    }
    bool preloading = !g_preload.empty();
    switch (ev) {
    case MF_MEDIA_ENGINE_EVENT_ERROR:
        PlayerClose();
        ScheduleFrame();
        return preloading;
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        if (!g_engine->HasVideo() || (!FrameLimit() && FAILED(g_engine->EnableWindowlessSwapchainMode(TRUE)))) {
            PlayerClose();
            ScheduleFrame();
            return preloading;
        }
        g_ready = true;
        if (!g_startSurface) PlayerLayout();
        else g_engine->SetCurrentTime(g_startTime + 0.05);
        if (preloading && !g_paused && (g_preloadTimer = SetTimer(g_notify, 2, 2000, PausePreload)))
            g_engine->Play();
        else
            PlayerSetPaused(g_paused);
        break;
    default:
        if (FrameLimit()) {
            PlayerLayout();
            RetirePrevious();
            break;
        }
        if (ev == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) g_swapReady = true;
        if (g_startSurface && (!g_swapReady || (!g_paused && startup::running))) break;
        if (g_swapReady) SwitchToEngine();
        else {
            primary.content.Reset();
            PlayerLayout();
        }
    }
    return true;
}

bool PlayerDeviceLost() {
    return g_d3d && FAILED(g_d3d->GetDeviceRemovedReason());
}

void PlayerShutdown() {
    if (!g_mfStarted) return;
    if (frameTimer) {
        SetThreadpoolTimer(frameTimer, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(frameTimer, TRUE);
        CloseThreadpoolTimer(frameTimer);
        frameTimer = nullptr;
    }
    deadline = {};
    for (auto& e : extras) if (e.engine) e.engine->Shutdown();
    extras.clear();
    CloseEngine();
    g_bloodApi.Unload();
    if (startup::worker.joinable()) startup::worker.join();
    if (g_retireWork) {
        WaitForThreadpoolWorkCallbacks(g_retireWork, FALSE);
        CloseThreadpoolWork(g_retireWork);
        g_retireWork = nullptr;
        for (auto& engine : g_retired) engine->Shutdown();
        g_retired.clear();
    }
    g_overlay.Reset();
    g_pvTarget.Reset();
    backdrop.Reset();
    g_root.Reset();
    g_target.Reset();
    g_dcomp.Reset();
    g_manager.Reset();
    g_d3d.Reset();
    MFShutdown();
    g_mfStarted = false;
}
