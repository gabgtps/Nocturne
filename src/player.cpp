#include "app.h"
#include <algorithm>
#include <atomic>
#include <d3d11_4.h>
#include <dcomp.h>
#include <deque>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
#include "startup.h"

// Media engine menggambar ke swapchain-nya sendiri dan DWM langsung menampilkannya,
// jadi aplikasi ini tidak punya loop render.

static HWND g_notify;
static HWND g_wall;
static LONG g_gen;
static bool g_paused;
static bool g_ready, g_prepared;
static std::wstring g_preload;
static UINT_PTR g_preloadTimer;
static std::wstring g_pendingSource;
constexpr UINT_PTR kPreloadSource = 3, kPlaybackSource = 4;
static UINT_PTR g_sourceTimer;
static SIZE g_surface;
static ComPtr<ID3D11Device> g_d3d;
static ComPtr<IMFDXGIDeviceManager> g_manager;
static ComPtr<IDCompositionDevice> g_dcomp;
static ComPtr<IDCompositionTarget> g_target;
static ComPtr<IDCompositionVisual> g_root;
static ComPtr<IUnknown> g_content;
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

static void RetirePrevious() {
    if (g_retireTimer) KillTimer(g_notify, g_retireTimer);
    g_retireTimer = 0;
    if (!g_previous) return;
    if (g_retireWork) {
        std::lock_guard<std::mutex> guard(g_retireLock);
        g_retired.push_back(std::move(g_previous));
        SubmitThreadpoolWork(g_retireWork);
    } else {
        g_previous->Shutdown();
        g_previous.Reset();
    }
}

static void CALLBACK RetireTimeout(HWND, UINT, UINT_PTR, DWORD) { RetirePrevious(); }

static void CloseEngine(bool switching = false) {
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
    g_content.Reset();
}

// Swapchain yang sama dipasang di jendela menu, jadi preview hidup tidak butuh decode kedua.
static void BuildPreview() {
    if (!g_dcomp) return;
    if (!g_pvWnd) {
        g_pvTarget.Reset();
        g_overlay.Reset();
        return;
    }
    // Paling atas: menutupi tombol asli, yang hanya dipakai untuk input dan fokus.
    if (!g_pvTarget && FAILED(g_dcomp->CreateTargetForHwnd(g_pvWnd, TRUE, &g_pvTarget))) return;
    ComPtr<IDCompositionVisual> root, v, over;
    if (FAILED(g_dcomp->CreateVisual(&root)) || FAILED(g_dcomp->CreateVisual(&v)) || FAILED(g_dcomp->CreateVisual(&over)))
        return;
    if (g_preload.empty() && g_content && g_surface.cx) {
        float s = std::max(float(g_pvSize.cx) / g_surface.cx, float(g_pvSize.cy) / g_surface.cy);
        float dx = (g_pvSize.cx - g_surface.cx * s) / 2, dy = (g_pvSize.cy - g_surface.cy * s) / 2;
        v->SetTransform(D2D_MATRIX_3X2_F{s, 0, 0, s, dx, dy});
        // Clip berlaku di ruang koordinat visual sebelum transform.
        v->SetClip(D2D_RECT_F{-dx / s, -dy / s, (g_pvSize.cx - dx) / s, (g_pvSize.cy - dy) / s});
        v->SetContent(g_content.Get());
    }
    if (g_overlay) over->SetContent(g_overlay.Get());
    root->AddVisual(v.Get(), TRUE, nullptr);
    root->AddVisual(over.Get(), TRUE, v.Get());
    g_pvTarget->SetRoot(root.Get());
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
    g_retireWork = CreateThreadpoolWork(RetireEngine, nullptr, nullptr);

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, nullptr, 0,
                                 D3D11_SDK_VERSION, &g_d3d, nullptr, nullptr)))
        return false;
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(g_d3d.As(&mt))) mt->SetMultithreadProtected(TRUE);

    UINT token;
    ComPtr<IDXGIDevice> dxgi;
    return SUCCEEDED(MFCreateDXGIDeviceManager(&token, &g_manager)) &&
           SUCCEEDED(g_manager->ResetDevice(g_d3d.Get(), token)) &&
           SUCCEEDED(g_d3d.As(&dxgi)) &&
           SUCCEEDED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&g_dcomp)));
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
    if (g_root) g_root->RemoveAllVisuals();
    BuildPreview();
    if (g_dcomp) g_dcomp->Commit();
}

SIZE PlayerVideoSize() {
    DWORD w = 0, h = 0;
    if (g_ready && g_preload.empty()) g_engine->GetNativeVideoSize(&w, &h);
    return {LONG(w), LONG(h)};
}

static bool CreateEngine() {
    ComPtr<IMFMediaEngineClassFactory> factory;
    ComPtr<IMFAttributes> attr;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<Notify> notify;
    notify.Attach(new Notify(g_gen));
    if (FAILED(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(MFCreateAttributes(&attr, 3)))
        return false;
    attr->SetUINT32(MF_LOW_LATENCY, TRUE);
    attr->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify.Get());
    attr->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, g_manager.Get());
    attr->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    if (FAILED(factory->CreateInstance(MF_MEDIA_ENGINE_FORCEMUTE, attr.Get(), &engine)) ||
        FAILED(engine.As(&g_engine)))
        return false;

    g_engine->SetLoop(TRUE);
    g_engine->SetAutoPlay(FALSE);
    return true;
}


void PlayerPrepare() {
    if (!g_engine) g_prepared = CreateEngine();
    startup::Start({}, g_notify, g_gen);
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
    if (!g_engine && !CreateEngine()) return false;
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

bool PlayerOpen(const std::wstring& path) {
    if (g_sourceTimer == kPlaybackSource) PlayerClose();
    else CancelPendingSource();
    if (g_preload.empty() && !g_prepared && g_engine) CloseEngine(true);
    if (!g_engine && g_pvWnd) PlayerPrepare();
    // Let the fast reader deliver initial frames before both decoders compete.
    if (g_engine && g_prepared && !g_paused && startup::Start(path, g_notify, g_gen)) {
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
    if (path.empty() || path == g_preload || (g_engine && !g_prepared && g_preload.empty())) return;
    PlayerCancelPreload();
    PlayerPrepare();
    g_pendingSource = path;
    g_sourceTimer = SetTimer(g_notify, kPreloadSource, 250, BeginSource);
    if (!g_sourceTimer) g_pendingSource.clear();
}

static void AttachVideo(const std::vector<RECT>& monitors) {
    int ox = GetSystemMetrics(SM_XVIRTUALSCREEN), oy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_root->RemoveAllVisuals();
    for (auto& m : monitors) {
        float mw = float(m.right - m.left), mh = float(m.bottom - m.top);
        float s = std::max(mw / g_surface.cx, mh / g_surface.cy);
        float dx = (mw - g_surface.cx * s) / 2, dy = (mh - g_surface.cy * s) / 2;

        ComPtr<IDCompositionVisual> frame, video;
        if (FAILED(g_dcomp->CreateVisual(&frame)) || FAILED(g_dcomp->CreateVisual(&video))) return;
        frame->SetOffsetX(float(m.left - ox));
        frame->SetOffsetY(float(m.top - oy));
        frame->SetClip(D2D_RECT_F{0, 0, mw, mh});
        video->SetTransform(D2D_MATRIX_3X2_F{s, 0, 0, s, dx, dy});
        video->SetContent(g_content.Get());
        frame->AddVisual(video.Get(), TRUE, nullptr);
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
        g_surface = size;
        g_content = g_startSurface;
        AttachVideo(GetMonitors());
    } else g_dcomp->Commit();
}

void PlayerLayout() {
    if (!g_ready || !g_root || g_startSurface) return;
    auto monitors = GetMonitors();
    if (monitors.empty()) return;
    DWORD vw = 0, vh = 0;
    if (FAILED(g_engine->GetNativeVideoSize(&vw, &vh)) || !vw || !vh) return;

    // Permukaan video seukuran monitor terbesar, dipotong tengah supaya layar penuh tanpa gepeng.
    g_surface = {0, 0};
    for (auto& m : monitors)
        if ((m.right - m.left) * (m.bottom - m.top) > g_surface.cx * g_surface.cy)
            g_surface = {m.right - m.left, m.bottom - m.top};
    double va = double(vw) / vh, sa = double(g_surface.cx) / g_surface.cy;
    MFVideoNormalizedRect src{0, 0, 1, 1};
    if (va > sa) {
        float cut = float((1 - sa / va) / 2);
        src.left = cut;
        src.right = 1 - cut;
    } else {
        float cut = float((1 - va / sa) / 2);
        src.top = cut;
        src.bottom = 1 - cut;
    }
    RECT dst{0, 0, g_surface.cx, g_surface.cy};
    g_engine->UpdateVideoStream(&src, &dst, nullptr);
    if (!g_content) {
        HANDLE h = nullptr;
        if (FAILED(g_engine->GetVideoSwapchainHandle(&h)) || !h) return;
        g_dcomp->CreateSurfaceFromHandle(h, &g_content);
        CloseHandle(h);
        if (!g_content) return;
    }
    if (!g_preload.empty()) return;

    AttachVideo(monitors);
}

void PlayerSetPaused(bool paused) {
    g_paused = paused;
    if (!g_ready) return;
    if (!g_preload.empty()) {
        if (paused) g_engine->Pause();
        return;
    }
    if (paused) g_engine->Pause();
    else g_engine->Play();
}

static void SwitchToEngine() {
    startup::Stop();
    g_startSurface.Reset();
    g_content.Reset();
    PlayerLayout();
    RetirePrevious();
}

bool PlayerOnEvent(WPARAM ev, LPARAM gen) {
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
        CloseEngine();
        return preloading;
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
        if (!g_engine->HasVideo() || FAILED(g_engine->EnableWindowlessSwapchainMode(TRUE))) {
            CloseEngine();
            return preloading;
        }
        g_ready = true;
        if (!g_startSurface) PlayerLayout();
        else g_engine->SetCurrentTime(g_startTime + 0.05);
        // Panaskan decoder tanpa memasang video ke desktop atau preview.
        if (preloading && !g_paused && (g_preloadTimer = SetTimer(g_notify, 2, 2000, PausePreload)))
            g_engine->Play();
        else
            PlayerSetPaused(g_paused);
        break;
    default:  // FORMATCHANGE / FIRSTFRAMEREADY: swapchain bisa berganti
        if (ev == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) g_swapReady = true;
        if (g_startSurface && (!g_swapReady || (!g_paused && startup::running))) break;
        if (g_swapReady) SwitchToEngine();
        else {
            g_content.Reset();
            PlayerLayout();
        }
    }
    return true;
}

bool PlayerDeviceLost() {
    return g_d3d && FAILED(g_d3d->GetDeviceRemovedReason());
}

void PlayerShutdown() {
    CloseEngine();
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
    g_root.Reset();
    g_target.Reset();
    g_dcomp.Reset();
    g_manager.Reset();
    g_d3d.Reset();
    MFShutdown();
}
