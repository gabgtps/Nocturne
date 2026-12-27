#include "app.h"
#include "../obj/version.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <dxgi.h>
#include <wrl/client.h>
#include <map>
#include <memory>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>

// Jendela menu: video memenuhi jendela, kontrol digambar ke satu lapisan transparan di atasnya.
// Tombolnya tetap BUTTON asli (input, fokus, pembaca layar) tapi tidak menggambar apa pun.
// Semua sumber dayanya hanya hidup selama jendela terbuka. Ukuran dalam piksel logis (96 dpi).

constexpr int kW = 860, kH = 560, kPad = 32, kSheet = 336;
constexpr int kTileW = 144, kTileH = 81, kTileGap = 14, kRing = 5;  // kRing: ruang garis pilihan di luar kotak
constexpr int kStripY = kH - 28 - kTileH - kRing;
enum { ID_GEAR = 201, ID_MIN, ID_CLOSE, ID_TITLE, ID_EDIT };

constexpr COLORREF kNight = RGB(18, 25, 37), kHaze = RGB(49, 62, 84), kMenu = RGB(27, 36, 51);
constexpr COLORREF kLamp = RGB(248, 193, 143), kText = RGB(247, 245, 241), kMuted = RGB(190, 202, 221);

static HWND g_panel, g_strip, g_hot;
static UINT g_dpi = 96;
static ULONG_PTR g_gdip;
static std::unique_ptr<Gdiplus::PrivateFontCollection> g_medium, g_semibold;
static std::unique_ptr<Gdiplus::Font> g_fTitle, g_fHead, g_fBody, g_fSmall, g_fIcon;
static std::unique_ptr<Gdiplus::Bitmap> g_overlayBitmap;
static HBITMAP g_backdrop;
static SIZE g_backdropSize;
static HBITMAP g_backdropSource;
constexpr UINT kThumbReady = WM_APP + 20, kFrame = WM_APP + 21;
struct Thumbnail {
    HWND panel;
    int size;
    std::wstring path;
    std::atomic<HBITMAP> image{nullptr};
    ~Thumbnail() { if (auto bmp = image.load()) DeleteObject(bmp); }
};
static std::map<std::wstring, std::shared_ptr<Thumbnail>> g_thumbs;
static WPARAM g_loading;
static std::vector<std::wstring> g_shown;
static std::wstring g_current;
static int g_scroll;
static bool g_sheet, g_editing;
static float g_slide, g_slideFrom;  // 0 = Settings tertutup, 1 = terbuka penuh
using Clock = std::chrono::steady_clock;
static Clock::time_point g_slideStart;
static float Progress(Clock::time_point start, float ms) {
    return std::min(1.0f, std::chrono::duration<float, std::milli>(Clock::now() - start).count() / ms);
}

// Satu pesan maksimum dalam antrean, meskipun render lebih lambat dari layar.
struct FrameClock {
    HWND window;
    HMONITOR monitor;
    std::atomic_bool pending{false};
};
static std::shared_ptr<FrameClock> g_panelClock, g_popupClock;

static Microsoft::WRL::ComPtr<IDXGIOutput> FindOutput(HMONITOR monitor) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf())); ++i) {
        ComPtr<IDXGIOutput> output;
        for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf())); ++j) {
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) return output;
        }
    }
    return {};
}

static void CALLBACK Tick(PTP_CALLBACK_INSTANCE, void* data) {
    std::unique_ptr<std::shared_ptr<FrameClock>> owner(static_cast<std::shared_ptr<FrameClock>*>(data));
    auto& clock = *owner;
    auto output = FindOutput(clock->monitor);
    while (clock.use_count() > 1) {
        if (!output || FAILED(output->WaitForVBlank())) {
            output.Reset();
            if (FAILED(DwmFlush())) Sleep(16);
        }
        if (!clock->pending.exchange(true) &&
            !PostMessageW(clock->window, kFrame, reinterpret_cast<WPARAM>(clock.get()), 0)) break;
    }
}

static bool StartClock(HWND wnd, std::shared_ptr<FrameClock>& clock) {
    BOOL anim = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0);
    clock.reset();
    if (!anim) return false;
    clock = std::make_shared<FrameClock>();
    clock->window = wnd;
    clock->monitor = MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST);
    auto owner = new std::shared_ptr<FrameClock>(clock);
    if (TrySubmitThreadpoolCallback(Tick, owner, nullptr)) return true;
    delete owner;
    clock.reset();
    return false;
}

static int S(int v) { return MulDiv(v, g_dpi, 96); }
static RECT Box(int x, int y, int w, int h) { return {S(x), S(y), S(x + w), S(y + h)}; }
static Gdiplus::Color C(COLORREF c, int a = 255) { return Gdiplus::Color(BYTE(a), GetRValue(c), GetGValue(c), GetBValue(c)); }
static Gdiplus::RectF F(const RECT& r) { return {float(r.left), float(r.top), float(r.right - r.left), float(r.bottom - r.top)}; }

static void FreeFonts() {
    for (auto* f : {&g_fTitle, &g_fHead, &g_fBody, &g_fSmall, &g_fIcon}) f->reset();
    g_medium.reset();
    g_semibold.reset();
}

static std::unique_ptr<Gdiplus::Font> EmbeddedFont(
    int id, int px, std::unique_ptr<Gdiplus::PrivateFontCollection>& fonts) {
    if (!fonts) {
        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        if (!res) return nullptr;
        auto data = LockResource(LoadResource(nullptr, res));
        auto collection = std::make_unique<Gdiplus::PrivateFontCollection>();
        if (!data || collection->AddMemoryFont(data, SizeofResource(nullptr, res)) != Gdiplus::Ok)
            return nullptr;
        fonts = std::move(collection);
    }
    Gdiplus::FontFamily family;
    int count = 0;
    if (fonts->GetFamilies(1, &family, &count) != Gdiplus::Ok || count != 1) return nullptr;
    auto font = std::make_unique<Gdiplus::Font>(&family, float(S(px)), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    if (font->GetLastStatus() != Gdiplus::Ok) return nullptr;
    return font;
}

static void MakeFonts() {
    auto make = [](int px, std::initializer_list<const wchar_t*> faces) {
        const wchar_t* pick = L"Segoe UI";
        for (auto f : faces)
            if (Gdiplus::FontFamily(f).IsAvailable()) {
                pick = f;
                break;
            }
        return std::make_unique<Gdiplus::Font>(pick, float(S(px)), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    };
    g_fTitle = EmbeddedFont(3, 40, g_medium);
    g_fHead = EmbeddedFont(4, 22, g_semibold);
    if (!g_fTitle) g_fTitle = make(40, {L"Sitka Display", L"Georgia"});
    if (!g_fHead) g_fHead = make(22, {L"Sitka Heading", L"Georgia"});
    g_fBody = make(15, {L"Segoe UI"});
    g_fSmall = make(13, {L"Segoe UI"});
    g_fIcon = make(15, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"});
}

static void RoundPath(Gdiplus::GraphicsPath& p, Gdiplus::RectF r, float rad) {
    float d = rad * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
}

static void FillRound(Gdiplus::Graphics& g, Gdiplus::RectF r, float rad, Gdiplus::Color c) {
    Gdiplus::GraphicsPath p;
    RoundPath(p, r, rad);
    Gdiplus::SolidBrush b(c);
    g.FillPath(&b, &p);
}

static void DrawCover(Gdiplus::Graphics& g, Gdiplus::Bitmap* img, Gdiplus::RectF r, float rad) {
    float iw = float(img->GetWidth()), ih = float(img->GetHeight()), k = std::max(r.Width / iw, r.Height / ih);
    Gdiplus::TextureBrush b(img, Gdiplus::WrapModeTileFlipXY);
    b.TranslateTransform(r.X + (r.Width - iw * k) / 2, r.Y + (r.Height - ih * k) / 2);
    b.ScaleTransform(k, k);
    if (rad <= 0) {
        g.FillRectangle(&b, r);
        return;
    }
    Gdiplus::GraphicsPath p;
    RoundPath(p, r, rad);
    g.FillPath(&b, &p);
}

static void Text(Gdiplus::Graphics& g, const std::wstring& s, const RECT& r, const Gdiplus::Font& f, Gdiplus::Color c,
                 Gdiplus::StringAlignment align = Gdiplus::StringAlignmentNear) {
    Gdiplus::StringFormat sf(Gdiplus::StringFormat::GenericTypographic());
    sf.SetFormatFlags(sf.GetFormatFlags() | Gdiplus::StringFormatFlagsNoWrap);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    sf.SetAlignment(align);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    Gdiplus::SolidBrush b(c);
    g.DrawString(s.c_str(), -1, &f, F(r), &sf, &b);
}

static void CALLBACK LoadThumb(PTP_CALLBACK_INSTANCE, void* data) {
    std::unique_ptr<std::shared_ptr<Thumbnail>> owner(static_cast<std::shared_ptr<Thumbnail>*>(data));
    auto& item = **owner;
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        IShellItemImageFactory* f = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(item.path.c_str(), nullptr, IID_PPV_ARGS(&f)))) {
            HBITMAP bmp = nullptr;
            f->GetImage({item.size, item.size}, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bmp);
            item.image.store(bmp);
            f->Release();
        }
        CoUninitialize();
    }
    PostMessageW(item.panel, kThumbReady, reinterpret_cast<WPARAM>(&item), 0);
}

static HBITMAP Thumb(const std::wstring& path) {
    auto it = g_thumbs.find(path);
    if (it != g_thumbs.end()) return it->second->image.load();
    if (g_loading) return nullptr;
    auto item = std::make_shared<Thumbnail>();
    item->panel = g_panel;
    item->size = S(kTileW * 2);
    item->path = path;
    g_thumbs.emplace(path, item);
    auto owner = new std::shared_ptr<Thumbnail>(item);
    if (TrySubmitThreadpoolCallback(LoadThumb, owner, nullptr))
        g_loading = reinterpret_cast<WPARAM>(item.get());
    else
        delete owner;
    return nullptr;
}

// Baris kedua hanya muncul kalau ada yang perlu dikatakan.
static std::wstring StatusLine(const AppState& st) {
    if (st.notice == Notice::Oversize) return L"This video is larger than your screen.";
    if (st.notice == Notice::Failed) return L"The lighter copy couldn't be made.";
    if (st.notice == Notice::Working) return L"Making a lighter copy, " + std::to_wstring(st.progress) + L"%";
    return st.playing ? L"" : st.status;
}

static RECT TitleBox() {
    int w = g_sheet ? kW - kSheet - 2 * kPad : kW - 2 * kPad - 90;
    return Box(kPad, StatusLine(GetAppState()).empty() ? kStripY - 68 : kStripY - 94, w, 54);
}

static float TextWidth(const std::wstring& s, const Gdiplus::Font& f) {
    HDC dc = GetDC(nullptr);
    Gdiplus::RectF r;
    {
        Gdiplus::Graphics g(dc);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
        g.SetPageUnit(Gdiplus::UnitPixel);
        Gdiplus::StringFormat sf(Gdiplus::StringFormat::GenericTypographic());
        sf.SetFormatFlags(sf.GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces);
        g.MeasureString(s.c_str(), int(s.size()), &f, Gdiplus::PointF(0, 0), &sf, &r);
    }
    ReleaseDC(nullptr, dc);
    return r.Width;
}

// Lapisan paling bawah (GDI biasa): terlihat hanya selama video belum tampil.
static void PaintBackdrop(HDC dc) {
    RECT r{0, 0, S(kW), S(kH)};
    AppState st = GetAppState();
    HBITMAP thumb = st.video.empty() ? nullptr : Thumb(st.video);
    HDC cache = CreateCompatibleDC(dc);
    if (!cache) return;
    bool resize = !g_backdrop || g_backdropSize.cx != r.right || g_backdropSize.cy != r.bottom;
    if (resize) {
        if (g_backdrop) DeleteObject(g_backdrop);
        g_backdrop = CreateCompatibleBitmap(dc, r.right, r.bottom);
        g_backdropSize = {r.right, r.bottom};
    }
    HGDIOBJ old = SelectObject(cache, g_backdrop);
    if (old && (resize || (thumb != g_backdropSource && (thumb || st.video.empty())))) {
        Gdiplus::Graphics target(cache);
        target.Clear(C(kNight));
        target.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        if (thumb) {
            Gdiplus::Bitmap img(thumb, nullptr);
            DrawCover(target, &img, F(r), 0);
        } else {
            HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(2), RT_RCDATA);
            Microsoft::WRL::ComPtr<IStream> stream;
            if (res) stream.Attach(SHCreateMemStream(static_cast<const BYTE*>(LockResource(LoadResource(nullptr, res))), SizeofResource(nullptr, res)));
            if (stream) {
                Gdiplus::Bitmap photo(stream.Get());
                if (photo.GetLastStatus() == Gdiplus::Ok) DrawCover(target, &photo, F(r), 0);
            }
        }
        g_backdropSource = thumb;
    }
    if (old) {
        RECT clip{};
        if (GetClipBox(dc, &clip) > NULLREGION)
            BitBlt(dc, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, cache, clip.left, clip.top, SRCCOPY);
        SelectObject(cache, old);
    }
    DeleteDC(cache);
}

static void PaintButton(Gdiplus::Graphics& g, HWND h, const AppState& st, bool force = false) {
    if (!force && !IsWindowVisible(h)) return;
    RECT rc;
    GetWindowRect(h, &rc);
    MapWindowPoints(nullptr, g_panel, reinterpret_cast<POINT*>(&rc), 2);
    int id = GetDlgCtrlID(h);
    wchar_t label[MAX_PATH];
    GetWindowTextW(h, label, MAX_PATH);
    bool toggle = id == ID_COVERED || id == ID_BATTERY || id == ID_STARTUP || id == ID_AUTOUPDATE;
    bool on = id == ID_COVERED ? st.pauseCovered : id == ID_BATTERY ? st.pauseBattery : id == ID_AUTOUPDATE ? AutoUpdates() : st.startup;
    bool frame = id == ID_GEAR || id == ID_MIN || id == ID_CLOSE;
    bool down = (SendMessageW(h, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0, hot = g_hot == h || down;
    const std::wstring* path = id >= ID_ITEM && size_t(id - ID_ITEM) < st.library.size() ? &st.library[id - ID_ITEM] : nullptr;
    Gdiplus::RectF r = F(rc);
    float cx = r.X + r.Width / 2, cy = r.Y + r.Height / 2;
    float rad = float(S(path || id == ID_ADD ? 8 : 6));
    if (id == ID_PAUSE || id == ID_OPTIMIZE || id == ID_EXIT || id == ID_UPDATE) rad = r.Height / 2;

    if (path) {
        if (rc.right < 0 || rc.left >= S(kW)) return;
        if (HBITMAP t = Thumb(*path)) {
            Gdiplus::Bitmap img(t, nullptr);
            DrawCover(g, &img, r, rad);
        } else {
            FillRound(g, r, rad, C(kHaze));
            RECT in{rc.left + S(10), rc.top, rc.right - S(10), rc.bottom};
            Text(g, label, in, *g_fSmall, C(kText), Gdiplus::StringAlignmentCenter);
        }
        if (hot && *path != st.video) FillRound(g, r, rad, C(kText, down ? 20 : 45));
        if (PlaylistContains(id - ID_ITEM)) {
            auto badge = Box(0, 0, 20, 20);
            OffsetRect(&badge, rc.right - S(25), rc.top + S(5));
            FillRound(g, F(badge), float(S(10)), C(kNight, 225));
            Text(g, L"\xE73E", badge, *g_fIcon, C(kLamp), Gdiplus::StringAlignmentCenter);
        }
    } else if (id == ID_PAUSE) {
        FillRound(g, r, rad, C(down ? kMuted : kText, hot ? 255 : 235));
        Gdiplus::SolidBrush ink(C(kNight));
        float a = float(S(8));
        if (st.userPaused) {
            Gdiplus::PointF p[]{{cx - a * .7f, cy - a}, {cx - a * .7f, cy + a}, {cx + a * 1.05f, cy}};
            g.FillPolygon(&ink, p, 3);
        } else {
            float bw = a * .6f;
            g.FillRectangle(&ink, cx - a * .85f, cy - a, bw, a * 2);
            g.FillRectangle(&ink, cx + a * .85f - bw, cy - a, bw, a * 2);
        }
    } else if (id == ID_ADD) {
        bool first = st.library.empty();
        FillRound(g, r, rad, first ? C(down ? RGB(221, 157, 103) : hot ? RGB(255, 214, 177) : kLamp) : C(kText, down ? 28 : hot ? 70 : 38));
        Gdiplus::Pen pen(C(first ? kNight : kText), float(S(1)) + .5f);
        if (first) {
            cx = r.X + S(21);
            Text(g, label, {rc.left + S(38), rc.top, rc.right, rc.bottom}, *g_fBody, C(kNight));
        }
        float a = float(S(first ? 6 : 8));
        g.DrawLine(&pen, cx - a, cy, cx + a, cy);
        g.DrawLine(&pen, cx, cy - a, cx, cy + a);
    } else if (id == ID_TITLE) {  // pensil muncul saat judul disentuh
        RECT in{rc.right - S(34), rc.top, rc.right, rc.bottom};
        if (hot) Text(g, L"\xE70F", in, *g_fIcon, C(kText), Gdiplus::StringAlignmentCenter);
    } else if (frame) {
        if (hot || (id == ID_GEAR && g_sheet)) FillRound(g, r, rad, id == ID_CLOSE ? Gdiplus::Color(220, 200, 50, 70) : C(kText, 44));
        Text(g, id == ID_GEAR ? L"\xE713" : id == ID_MIN ? L"\xE921" : L"\xE8BB", rc, *g_fIcon, C(kText), Gdiplus::StringAlignmentCenter);
    } else if (id == ID_DISPLAY || id == ID_FIT || id == ID_FPS || id == ID_PLAYLIST) {
        FillRound(g, r, rad, hot ? C(kHaze) : C(kNight, 225));
        Gdiplus::GraphicsPath outline;
        RoundPath(outline, r, rad);
        Gdiplus::Pen edge(C(kText, hot ? 100 : 54), 1.0f);
        g.DrawPath(&edge, &outline);
        const auto icon = id == ID_PLAYLIST ? L"\xE8FD" : id == ID_DISPLAY ? L"\xE7F4" : id == ID_FIT ? L"\xE740" : L"\xE916";
        Text(g, icon, {rc.left + S(8), rc.top, rc.left + S(30), rc.bottom}, *g_fIcon, C(kLamp), Gdiplus::StringAlignmentCenter);
        Text(g, label, {rc.left + S(34), rc.top, rc.right - S(23), rc.bottom}, *g_fBody, C(kText));
        float x = r.GetRight() - S(15), a = float(S(4));
        Gdiplus::Pen arrow(C(kText), 1.5f);
        g.DrawLine(&arrow, x - a, cy - a / 2, x, cy + a / 2);
        g.DrawLine(&arrow, x, cy + a / 2, x + a, cy - a / 2);
    } else if (toggle) {
        if (hot) FillRound(g, r, rad, C(kText, 22));
        float tw = float(S(38)), th = float(S(20)), k = float(S(12)), pad = (th - k) / 2;
        Gdiplus::RectF t(r.GetRight() - tw - S(10), cy - th / 2, tw, th);
        FillRound(g, t, th / 2, on ? C(kLamp) : C(kText, 60));
        Gdiplus::SolidBrush knob(C(on ? kNight : kText));
        g.FillEllipse(&knob, on ? t.GetRight() - k - pad : t.X + pad, t.Y + pad, k, k);
        RECT in{rc.left + S(10), rc.top, rc.right - S(56), rc.bottom};
        Text(g, label, in, *g_fBody, C(kText));
    } else {  // Make lighter, Quit
        FillRound(g, r, rad, C(kText, down ? 30 : hot ? 72 : 44));
        Text(g, label, rc, *g_fSmall, C(kText), Gdiplus::StringAlignmentCenter);
    }

    bool focus = GetFocus() == h && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    bool current = path && *path == st.video;
    if (current || focus) {
        float o = path || id == ID_ADD || id == ID_PAUSE ? float(S(3)) : 0;
        r.Inflate(o, o);
        Gdiplus::GraphicsPath p;
        RoundPath(p, r, rad + o);
        Gdiplus::Pen pen(C(focus ? kLamp : kText), float(S(2)));
        g.DrawPath(&pen, &p);
    }
}

// Kotak edit asli tertutup lapisan ini, jadi teks, pilihan, dan kursornya digambar ulang di sini.
static void PaintEdit(Gdiplus::Graphics& g, RECT r) {
    HWND e = GetDlgItem(g_panel, ID_EDIT);
    wchar_t t[128];
    GetWindowTextW(e, t, 128);
    std::wstring s = t;
    DWORD a = 0, b = 0;
    SendMessageW(e, EM_GETSEL, WPARAM(&a), LPARAM(&b));
    float xa = r.left + TextWidth(s.substr(0, a), *g_fTitle), xb = r.left + TextWidth(s.substr(0, b), *g_fTitle);
    Gdiplus::SolidBrush sel(C(kLamp, a == b ? 255 : 90)), rule(C(kLamp));
    g.FillRectangle(&sel, xa, float(r.top + S(6)), std::max(xb - xa, float(S(2))), float(S(42)));
    Text(g, s, r, *g_fTitle, C(kText));
    g.FillRectangle(&rule, float(r.left), float(r.bottom - S(2)), std::max(TextWidth(s, *g_fTitle), float(S(160))), S(3) / 2.0f);
}

static void PaintOverlay(Gdiplus::Graphics& g) {
    AppState st = GetAppState();
    bool empty = st.video.empty();
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    auto shade = [&](int y, int h, int from, int mid, int to) {
        RECT r = Box(0, y, kW, h);
        Gdiplus::RectF b = F(r);
        b.Y -= 1;  // tepi gradien GDI+ bisa mengulang warna awal
        b.Height += 2;
        Gdiplus::LinearGradientBrush br(b, C(kNight, from), C(kNight, to), Gdiplus::LinearGradientModeVertical);
        Gdiplus::Color stops[]{C(kNight, from), C(kNight, mid), C(kNight, to)};
        Gdiplus::REAL at[]{0, .62f, 1};
        br.SetInterpolationColors(stops, at, 3);
        br.SetWrapMode(Gdiplus::WrapModeTileFlipXY);
        g.FillRectangle(&br, F(r));
    };
    shade(0, 84, 130, 40, 0);
    if (empty) shade(180, kH - 180, 0, 105, 190);
    else shade(kH / 2 - 20, kH / 2 + 20, 0, 185, 225);

    std::wstring line = StatusLine(st);
    RECT tr = TitleBox();
    int w = g_sheet ? kW - kSheet - 2 * kPad : kW - 2 * kPad - 90;
    if (g_editing) PaintEdit(g, tr);
    else Text(g, empty ? L"Add your first wallpaper" : TitleOf(st.video), tr, *g_fTitle, C(kText));
    if (!line.empty()) Text(g, line, Box(kPad, kStripY - 42, w, 24), *g_fSmall, C(kMuted));
    if (st.notice == Notice::Working) {
        FillRound(g, F(Box(kPad, kStripY - 15, 240, 4)), float(S(2)), C(kText, 50));
        if (st.progress > 1) FillRound(g, F(Box(kPad, kStripY - 15, 240 * st.progress / 100, 4)), float(S(2)), C(kLamp));
    }

    RECT strip;
    GetWindowRect(g_strip, &strip);
    MapWindowPoints(nullptr, g_panel, reinterpret_cast<POINT*>(&strip), 2);
    float edge = S(kW) - S(kSheet) * g_slide;  // tepi kiri lembar Settings
    g.SetClip(Gdiplus::RectF(float(strip.left), 0, edge - strip.left, float(S(kH))));
    for (HWND b = GetWindow(g_strip, GW_CHILD); b; b = GetWindow(b, GW_HWNDNEXT)) PaintButton(g, b, st);
    if (!empty) PaintButton(g, GetDlgItem(g_panel, ID_PAUSE), st, true);
    g.ResetClip();
    for (int id : {int(ID_TITLE), int(ID_OPTIMIZE)}) PaintButton(g, GetDlgItem(g_panel, id), st);

    if (g_slide > 0) {
        Gdiplus::SolidBrush b(C(kNight, 238));
        g.TranslateTransform(edge - S(kW - kSheet), 0);
        g.FillRectangle(&b, F(Box(kW - kSheet, 0, kSheet, kH)));
        int ax = kW - kSheet + 28;
        Text(g, L"Settings", Box(ax, 70, 240, 54), *g_fTitle, C(kText));
        Text(g, L"Nocturne " NOCTURNE_VERSION, Box(ax, 352, 280, 26), *g_fHead, C(kText));
        Text(g, L"Updates from GitHub Releases", Box(ax, 378, 280, 20), *g_fSmall, C(kMuted));
        Text(g, L"Closing this window keeps", Box(ax, kH - 78, 190, 20), *g_fSmall, C(kMuted));
        Text(g, L"your wallpaper on.", Box(ax, kH - 58, 190, 20), *g_fSmall, C(kMuted));
        for (int id : {ID_COVERED, ID_BATTERY, ID_STARTUP, ID_AUTOUPDATE, ID_UPDATE, ID_EXIT}) PaintButton(g, GetDlgItem(g_panel, id), st, true);
        g.ResetTransform();
    }
    for (int id : {ID_DISPLAY, ID_FIT, ID_FPS, ID_PLAYLIST}) PaintButton(g, GetDlgItem(g_panel, id), st);
    for (int id : {ID_GEAR, ID_MIN, ID_CLOSE}) PaintButton(g, GetDlgItem(g_panel, id), st);
}

static void Render() {
    int w = S(kW), h = S(kH);
    if (!g_overlayBitmap || g_overlayBitmap->GetWidth() != UINT(w) || g_overlayBitmap->GetHeight() != UINT(h))
        g_overlayBitmap = std::make_unique<Gdiplus::Bitmap>(w, h, PixelFormat32bppPARGB);
    auto& bmp = *g_overlayBitmap;
    {
        Gdiplus::Graphics g(&bmp);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        PaintOverlay(g);
    }
    Gdiplus::BitmapData d;
    Gdiplus::Rect r(0, 0, w, h);
    if (bmp.LockBits(&r, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &d) != Gdiplus::Ok) return;
    PlayerSetOverlay(d.Scan0, {w, h});
    bmp.UnlockBits(&d);
}

static void Redraw() {
    if (g_panel && !g_panelClock) RedrawWindow(g_panel, nullptr, nullptr, RDW_INTERNALPAINT | RDW_NOCHILDREN);
}

static int StripWidth() { return S(g_sheet ? kW - kSheet - kPad + kRing : kW - kPad + kRing); }

static void PlaceTiles() {
    int step = S(kTileW + kTileGap), n = int(g_shown.size());
    int addW = n ? 48 : 126, addH = n ? 48 : 40;
    int total = n * step + S(addW + 2 * kRing + (g_sheet ? 0 : kPad));
    g_scroll = std::clamp(g_scroll, 0, std::max(0, total - StripWidth()));
    for (int i = 0; i <= n; i++)
        SetWindowPos(GetDlgItem(g_strip, i < n ? ID_ITEM + i : ID_ADD), i < n ? nullptr : HWND_BOTTOM, S(kRing) + i * step - g_scroll,
                     S(kRing + (i < n ? 0 : (kTileH - addH) / 2)), S(i < n ? kTileW : addW), S(i < n ? kTileH : addH),
                     (i < n ? SWP_NOZORDER : 0) | SWP_NOACTIVATE);
    Redraw();
}

static void PlaceTitle() {
    RECT r = TitleBox();
    AppState st = GetAppState();
    int w = std::min(int(TextWidth(TitleOf(st.video), *g_fTitle)) + S(40), int(r.right - r.left));
    HWND t = GetDlgItem(g_panel, ID_TITLE), e = GetDlgItem(g_panel, ID_EDIT);
    SetWindowPos(t, nullptr, r.left, r.top, w, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(e, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(t, st.video.empty() || g_editing ? SW_HIDE : SW_SHOWNA);
    ShowWindow(e, g_editing ? SW_SHOWNA : SW_HIDE);
}

static void BeginRename() {
    AppState st = GetAppState();
    if (st.video.empty() || g_editing) return;
    HWND e = GetDlgItem(g_panel, ID_EDIT);
    SetWindowTextW(e, TitleOf(st.video).c_str());
    g_editing = true;
    PlaceTitle();
    SetFocus(e);
    SendMessageW(e, EM_SETSEL, 0, -1);
    Redraw();
}

static void EndRename(bool save) {
    if (!g_editing) return;
    g_editing = false;
    wchar_t t[128];
    GetDlgItemTextW(g_panel, ID_EDIT, t, 128);
    if (GetFocus() == GetDlgItem(g_panel, ID_EDIT)) SetFocus(GetDlgItem(g_panel, ID_PAUSE));
    if (save) RenameVideo(g_current, t);
    PlaceTitle();
    Redraw();
}

static LRESULT CALLBACK EditProc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    LRESULT r = DefSubclassProc(h, msg, w, l);
    if (msg == WM_KILLFOCUS && w) EndRename(true);  // w kosong: pindah ke aplikasi lain, lanjut nanti
    if (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK ||
        msg == WM_PASTE || msg == WM_CUT || (msg == WM_MOUSEMOVE && (w & MK_LBUTTON)))
        Redraw();
    return r;
}

static LRESULT CALLBACK ButtonProc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    int id = GetDlgCtrlID(h);
    switch (msg) {
    case WM_MOUSEMOVE:
        if (g_hot != h) {
            g_hot = h;
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, h, 0};
            TrackMouseEvent(&t);
            Redraw();
        }
        break;
    case WM_MOUSELEAVE:
        if (g_hot == h) g_hot = nullptr;
        Redraw();
        break;
    case WM_KILLFOCUS:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_KEYUP:
    case WM_UPDATEUISTATE:
        Redraw();
        break;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    case WM_SETFOCUS:
        if (GetParent(h) == g_strip) {  // geser supaya kotak yang difokuskan terlihat penuh
            RECT r;
            GetWindowRect(h, &r);
            MapWindowPoints(nullptr, g_strip, reinterpret_cast<POINT*>(&r), 2);
            if (r.left < S(kRing)) g_scroll += r.left - S(kRing);
            if (r.right > StripWidth() - S(kRing)) g_scroll += r.right - StripWidth() + S(kRing);
            PlaceTiles();
        }
        Redraw();
        break;
    case WM_KEYDOWN:
        if (w == VK_DELETE && id >= ID_ITEM) PostMessageW(GetMainWindow(), WM_COMMAND, id - ID_ITEM + ID_REMOVE, 0);
        break;
    case WM_CONTEXTMENU:
        if (id >= ID_ITEM && size_t(id - ID_ITEM) < g_shown.size()) {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            RECT r;
            GetWindowRect(h, &r);
            if (p.x == -1) p = {r.left, r.bottom};
            std::wstring path = g_shown[id - ID_ITEM];
            bool included = PlaylistContains(id - ID_ITEM);
            int c = PopupAt(p, TitleOf(path), {{4, included ? L"\xE73E" : L"\xE710", included ? L"Remove from playlist" : L"Add to playlist"}, {3, L"\xE70F", L"Rename"}, {1, L"\xE838", L"Show in folder"}, {0, nullptr, nullptr}, {2, L"\xE74D", L"Remove from library"}});
            if (!g_panel) return 0;
            if (c == 4) TogglePlaylistItem(id - ID_ITEM);
            if (c == 1) {
                std::wstring arg = L"/select,\"" + path + L"\"";
                ShellExecuteW(nullptr, nullptr, L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
            }
            if (c == 3) {  // pilih dulu, judulnya diedit di tempat
                if (g_sheet) SendMessageW(g_panel, WM_COMMAND, IDCANCEL, 0);
                SendMessageW(GetMainWindow(), WM_COMMAND, id, 0);
                BeginRename();
            }
            if (c == 2) PostMessageW(GetMainWindow(), WM_COMMAND, id - ID_ITEM + ID_REMOVE, 0);
        }
        return 0;
    }
    return DefSubclassProc(h, msg, w, l);
}

static HWND AddButton(HWND parent, int id, const wchar_t* text) {
    HWND b = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0, parent,
                             HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    SetWindowSubclass(b, ButtonProc, 1, 0);
    return b;
}

static void Place(int id, int x, int y, int w, int h) {
    SetWindowPos(GetDlgItem(g_panel, id), nullptr, S(x), S(y), S(w), S(h), SWP_NOZORDER | SWP_NOACTIVATE);
}

static void Layout() {
    int sx = kW - kSheet + 18, sw = kSheet - 36;
    Place(ID_PAUSE, kW - kPad - 56, kStripY - 70, 56, 56);
    Place(ID_OPTIMIZE, kPad + 240, kStripY - 45, 108, 30);
    SetWindowPos(g_strip, nullptr, S(kPad - kRing), S(kStripY - kRing), StripWidth(), S(kTileH + 2 * kRing), SWP_NOZORDER | SWP_NOACTIVATE);
    Place(ID_DISPLAY, kPad, 12, 148, 36);
    Place(ID_FIT, kPad + 156, 12, 116, 36);
    Place(ID_FPS, kPad + 280, 12, 148, 36);
    Place(ID_PLAYLIST, kW - 304, 12, 154, 36);
    Place(ID_GEAR, kW - 138, 12, 38, 34);
    Place(ID_MIN, kW - 96, 12, 38, 34);
    Place(ID_CLOSE, kW - 54, 12, 38, 34);
    Place(ID_COVERED, sx, 146, sw, 44);
    Place(ID_BATTERY, sx, 194, sw, 44);
    Place(ID_STARTUP, sx, 242, sw, 44);
    Place(ID_AUTOUPDATE, sx, 290, sw, 44);
    Place(ID_UPDATE, kW - kSheet + 28, 405, kSheet - 56, 36);
    Place(ID_EXIT, kW - 28 - 76, kH - 75, 76, 34);
    PlaceTitle();
    PlaceTiles();
}

static void FitWindow() {
    SetWindowPos(g_panel, nullptr, 0, 0, S(kW), S(kH), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    Layout();
    PlayerSetPreview(g_panel, {S(kW), S(kH)});
}

static std::vector<std::wstring> DroppedVideos(HDROP drop) {
    std::vector<std::wstring> files;
    for (UINT i = 0, n = DragQueryFileW(drop, UINT(-1), nullptr, 0); i < n; i++) {
        std::wstring p(DragQueryFileW(drop, i, nullptr, 0) + 1, 0);
        DragQueryFileW(drop, i, p.data(), UINT(p.size()));
        p.pop_back();
        const wchar_t* ext = wcsrchr(p.c_str(), L'.');
        for (auto e : {L".mp4", L".m4v", L".mov", L".wmv", L".mkv", L".webm", L".avi"})
            if (ext && !_wcsicmp(ext, e)) files.push_back(p);
    }
    return files;
}

class VideoDropTarget final : public IDropTarget {
    bool available = false;
    static std::vector<std::wstring> Read(IDataObject* data) {
        FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (FAILED(data->GetData(&fmt, &medium))) return {};
        auto files = DroppedVideos(reinterpret_cast<HDROP>(medium.hGlobal));
        ReleaseStgMedium(&medium);
        return files;
    }
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IDropTarget) return E_NOINTERFACE;
        *out = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    // Objek statis, masa hidupnya sama dengan aplikasi.
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        auto files = Read(data);
        available = !files.empty();
        *effect &= available ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        if (*effect) PreloadLocalVideo(files.front());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect &= available ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        available = false;
        PlayerCancelPreload();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        auto files = Read(data);
        *effect &= available && !files.empty() ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        if (*effect) AddVideos(files);
        return DragLeave();
    }
};
static VideoDropTarget g_dropTarget;
static bool g_dropRegistered;

static void ShowSheet(bool show) {
    g_sheet = show;
    ShowWindow(GetDlgItem(g_panel, ID_PLAYLIST), show ? SW_HIDE : SW_SHOWNA);
    if (g_panelClock || StartClock(g_panel, g_panelClock)) {
        g_slideFrom = g_slide;
        g_slideStart = Clock::now();
    } else {
        g_slide = show ? 1.0f : 0.0f;
    }
    for (int id : {ID_COVERED, ID_BATTERY, ID_STARTUP, ID_AUTOUPDATE, ID_UPDATE, ID_EXIT}) ShowWindow(GetDlgItem(g_panel, id), show ? SW_SHOWNA : SW_HIDE);
    SetWindowPos(g_strip, nullptr, 0, 0, StripWidth(), S(kTileH + 2 * kRing), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    PlaceTiles();
    PlaceTitle();
    ShowWindow(GetDlgItem(g_panel, ID_PAUSE), show || g_current.empty() ? SW_HIDE : SW_SHOWNA);
    SetFocus(GetDlgItem(g_panel, show ? ID_COVERED : ID_GEAR));
}

static bool PopupOpen();

static LRESULT CALLBACK PanelProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (h == g_panel) {
            if (!IsRectEmpty(&ps.rcPaint)) PaintBackdrop(dc);
            if (!g_panelClock) Render();
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCCALCSIZE:
        if (w && GetWindowLongW(h, GWL_STYLE) & WS_CAPTION) return 0;  // tanpa bilah judul, video sampai ke tepi
        break;
    case WM_NCACTIVATE:
        return DefWindowProcW(h, msg, w, -1);  // jangan gambar bingkai lama
    case WM_NCHITTEST: {
        if (h != g_panel) break;
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &p);
        return p.y < S(58) ? HTCAPTION : HTCLIENT;
    }
    case WM_LBUTTONDOWN:
        EndRename(true);
        if (g_sheet) {
            POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            MapWindowPoints(h, g_panel, &p, 1);
            if (p.x < S(kW - kSheet)) ShowSheet(false);
        }
        return 0;
    case WM_CTLCOLORBTN:
        return LRESULT(GetStockObject(NULL_BRUSH));
    case WM_DRAWITEM:
        return TRUE;  // semua digambar di Render()
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (g_editing && (id == IDOK || id == IDCANCEL)) {
            EndRename(id == IDOK);
        } else if (id == ID_EDIT) {
            Redraw();
        } else if (id == IDCANCEL) {  // Esc
            if (g_sheet) ShowSheet(false);
            else DestroyWindow(g_panel);
        } else if (id == IDOK) {  // Enter
            SendMessageW(GetFocus(), BM_CLICK, 0, 0);
        } else if (l && (HIWORD(w) == BN_CLICKED || HIWORD(w) == BN_DBLCLK)) {
            if (id == ID_DISPLAY || id == ID_FIT || id == ID_FPS || id == ID_PLAYLIST) {
                RECT r;
                GetWindowRect(HWND(l), &r);
                if (id == ID_PLAYLIST) PlaylistMenu({r.left, r.bottom});
                else DisplayMenu(id, {r.left, r.bottom});
            } else if (id == ID_GEAR) ShowSheet(!g_sheet);
            else if (id == ID_TITLE) PostMessageW(g_panel, WM_APP, 0, 0);
            else if (id == ID_MIN) ShowWindow(g_panel, SW_MINIMIZE);
            else if (id == ID_CLOSE) PostMessageW(g_panel, WM_CLOSE, 0, 0);
            else PostMessageW(GetMainWindow(), WM_COMMAND, id, 0);
        }
        return 0;
    }
    case WM_APP:
        BeginRename();
        return 0;
    case kThumbReady:
        if (w == g_loading) {
            g_loading = 0;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case kFrame: {
        if (!g_panelClock || w != reinterpret_cast<WPARAM>(g_panelClock.get())) return 0;
        float distance = g_sheet ? 1 - g_slideFrom : g_slideFrom;
        float t = Progress(g_slideStart, std::max(65.0f, 190.0f * distance));
        float ease = 1 - (1 - t) * (1 - t) * (1 - t), to = g_sheet ? 1.0f : 0.0f;
        g_slide = g_slideFrom + (to - g_slideFrom) * ease;
        if (t >= 1) g_panelClock.reset();
        Render();
        if (g_panelClock) g_panelClock->pending = false;
        return 0;
    }
    case WM_MOUSEWHEEL:
        g_scroll -= GET_WHEEL_DELTA_WPARAM(w) * S(kTileW + kTileGap) / WHEEL_DELTA;
        PlaceTiles();
        return 0;
    case WM_DROPFILES: {
        HDROP drop = HDROP(w);
        auto files = DroppedVideos(drop);
        DragFinish(drop);
        AddVideos(files);
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(w);
        auto* r = reinterpret_cast<RECT*>(l);
        SetWindowPos(h, nullptr, r->left, r->top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        MakeFonts();
        FitWindow();
        return 0;
    }
    case WM_DESTROY:
        if (h != g_panel) return 0;
        if (g_dropRegistered) {
            RevokeDragDrop(h);
            g_dropTarget.DragLeave();
            g_dropRegistered = false;
        }
        EndRename(true);
        PlayerSetPreview(nullptr, {});
        if (!PopupOpen()) FreeFonts();
        g_panelClock.reset();
        g_overlayBitmap.reset();
        if (g_backdrop) DeleteObject(g_backdrop);
        g_backdrop = g_backdropSource = nullptr;
        g_loading = 0;
        g_thumbs.clear();
        g_shown.clear();
        g_current.clear();
        g_scroll = 0;
        return 0;
    case WM_NCDESTROY:
        if (h != g_panel) break;
        g_panel = g_strip = g_hot = nullptr;
        Gdiplus::GdiplusShutdown(g_gdip);
        break;
    }
    return DefWindowProcW(h, msg, w, l);
}

HWND PanelWindow() { return g_panel; }

// Menu klik kanan sendiri, dipakai koleksi dan ikon tray. Jalan juga saat jendela menu tertutup.
static struct Popup {
    HWND wnd;
    std::wstring head;
    std::vector<MenuItem> items;
    int hot, picked, w, h;
    bool done;
    POINT at;
    Clock::time_point start;
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous;
    void* bits;
    int paintedHot;
} g_pop;
static bool PopupOpen() { return g_pop.wnd != nullptr; }
constexpr int kPopW = 236, kPopRow = 36, kPopSep = 13, kPopHead = 40, kPopPad = 6, kPopEdge = 14;  // kPopEdge: ruang bayangan

static RECT PopRow(size_t i) {
    int y = kPopEdge + kPopHead;
    for (size_t k = 0; k < i; k++) y += g_pop.items[k].id ? kPopRow : kPopSep;
    return Box(kPopEdge + kPopPad, y, kPopW - 2 * kPopPad, g_pop.items[i].id ? kPopRow : kPopSep);
}

static void PaintPopup() {
    float t = g_popupClock ? Progress(g_pop.start, 140) : 1.0f;
    float ease = 1 - (1 - t) * (1 - t);
    if (t >= 1) g_popupClock.reset();
    if (g_pop.paintedHot != g_pop.hot) {
        g_pop.paintedHot = g_pop.hot;
        Gdiplus::Bitmap img(g_pop.w, g_pop.h, g_pop.w * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(g_pop.bits));
        Gdiplus::Graphics g(&img);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
        Gdiplus::RectF card = F(Box(kPopEdge, kPopEdge, kPopW, 0));
        card.Height = float(g_pop.h - 2 * S(kPopEdge));
        for (int i = kPopEdge - 2; i > 0; i -= 2) {
            Gdiplus::RectF r = card;
            r.Inflate(float(S(i)), float(S(i)));
            r.Offset(0, float(S(2)));
            FillRound(g, r, float(S(10 + i)), Gdiplus::Color(9, 0, 0, 0));
        }
        FillRound(g, card, float(S(10)), C(kMenu));
        Gdiplus::GraphicsPath line;
        RoundPath(line, card, float(S(10)));
        Gdiplus::Pen pen(C(kText, 24), 1);
        g.DrawPath(&pen, &line);
        Text(g, g_pop.head, Box(kPopEdge + 18, kPopEdge + 6, kPopW - 36, kPopHead - 8), *g_fHead, C(kText));
        for (size_t i = 0; i < g_pop.items.size(); i++) {
            RECT r = PopRow(i);
            const MenuItem& m = g_pop.items[i];
            if (!m.id) {
                Gdiplus::SolidBrush b(C(kText, 20));
                g.FillRectangle(&b, float(r.left + S(12)), float((r.top + r.bottom) / 2), float(r.right - r.left - S(24)), 1.0f);
                continue;
            }
            bool hot = int(i) == g_pop.hot;
            if (hot) FillRound(g, F(r), float(S(6)), C(kHaze));
            Text(g, m.icon, {r.left + S(8), r.top, r.left + S(36), r.bottom}, *g_fIcon, C(hot ? kLamp : kMuted), Gdiplus::StringAlignmentCenter);
            Text(g, m.text, {r.left + S(46), r.top, r.right - S(8), r.bottom}, *g_fBody, C(kText));
        }
        g.Flush(Gdiplus::FlushIntentionSync);
    }
    POINT at{g_pop.at.x, g_pop.at.y + LONG((1 - ease) * S(8))}, zero{};
    SIZE size{g_pop.w, g_pop.h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, BYTE(255 * ease), AC_SRC_ALPHA};
    UpdateLayeredWindow(g_pop.wnd, nullptr, &at, &size, g_pop.dc, &zero, 0, &bf, ULW_ALPHA);
}

static LRESULT CALLBACK PopupProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    int n = int(g_pop.items.size());
    auto hit = [&] {
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        for (int i = 0; i < n; i++) {
            RECT r = PopRow(i);
            if (g_pop.items[i].id && PtInRect(&r, p)) return i;
        }
        return -1;
    };
    auto pick = [&](int i) {
        if (i < 0) return;
        g_pop.picked = g_pop.items[i].id;
        g_pop.done = true;
    };
    switch (msg) {
    case kFrame:
        if (!g_popupClock || w != reinterpret_cast<WPARAM>(g_popupClock.get())) return 0;
        g_popupClock->pending = false;
        PaintPopup();
        return 0;
    case WM_MOUSEMOVE:
        if (int i = hit(); i != g_pop.hot) g_pop.hot = i, PaintPopup();
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        pick(hit());
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) g_pop.done = true;
        if (w == VK_RETURN || w == VK_SPACE) pick(g_pop.hot);
        if (w == VK_UP || w == VK_DOWN) {
            int d = w == VK_UP ? n - 1 : 1, i = g_pop.hot < 0 ? (w == VK_UP ? 0 : n - 1) : g_pop.hot;
            do i = (i + d) % n;
            while (!g_pop.items[i].id);
            g_pop.hot = i;
            PaintPopup();
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) g_pop.done = true;
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}

int PopupAt(POINT p, const std::wstring& head, const std::vector<MenuItem>& items) {
    if (g_pop.wnd) {
        g_pop.done = true;
        return 0;
    }
    ULONG_PTR token;
    Gdiplus::GdiplusStartupInput in;
    if (Gdiplus::GdiplusStartup(&token, &in, nullptr) != Gdiplus::Ok) return 0;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = PopupProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"NocturneMenu";
    RegisterClassW(&wc);  // gagal kalau sudah terdaftar, tidak apa-apa

    g_pop = {};
    g_pop.head = head;
    g_pop.items = items;
    g_pop.hot = -1;
    g_pop.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, wc.lpszClassName, L"Nocturne", WS_POPUP, p.x, p.y, 1, 1,
                                g_panel, nullptr, inst, nullptr);
    if (g_pop.wnd) {
        if (!g_panel) {
            g_dpi = GetDpiForWindow(g_pop.wnd);
            MakeFonts();
        }
        int body = 0;
        for (auto& m : items) body += m.id ? kPopRow : kPopSep;
        g_pop.w = S(kPopW + 2 * kPopEdge);
        g_pop.h = S(kPopHead + body + kPopPad + 2 * kPopEdge);
        // Buka ke bawah kanan kursor; berbalik kalau tidak muat (misalnya dari tray).
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT& a = mi.rcWork;
        int e = S(kPopEdge), x = p.x - e, y = p.y - e;
        if (x + g_pop.w - e > a.right) x = p.x - g_pop.w + e;
        if (y + g_pop.h - e > a.bottom) y = std::min(int(p.y), int(a.bottom)) - g_pop.h + e;
        g_pop.at = {std::max(x, int(a.left) - e), std::max(y, int(a.top) - e)};
        g_pop.dc = CreateCompatibleDC(nullptr);
        BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), g_pop.w, -g_pop.h, 1, 32, BI_RGB}};
        g_pop.bitmap = CreateDIBSection(g_pop.dc, &bi, DIB_RGB_COLORS, &g_pop.bits, nullptr, 0);
        g_pop.previous = SelectObject(g_pop.dc, g_pop.bitmap);
        if (!g_pop.previous) {
            if (g_pop.bitmap) DeleteObject(g_pop.bitmap);
            if (g_pop.dc) DeleteDC(g_pop.dc);
            DestroyWindow(g_pop.wnd);
            g_pop.wnd = nullptr;
            if (!g_panel) FreeFonts();
            Gdiplus::GdiplusShutdown(token);
            return 0;
        }
        g_pop.paintedHot = -2;
        StartClock(g_pop.wnd, g_popupClock);
        g_pop.start = Clock::now();
        PaintPopup();
        ShowWindow(g_pop.wnd, SW_SHOW);
        SetForegroundWindow(g_pop.wnd);
        SetFocus(g_pop.wnd);
        MSG msg;
        while (!g_pop.done && IsWindow(g_pop.wnd)) {
            if (GetMessageW(&msg, nullptr, 0, 0) <= 0) {
                PostQuitMessage(int(msg.wParam));
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        g_popupClock.reset();
        SelectObject(g_pop.dc, g_pop.previous);
        DeleteObject(g_pop.bitmap);
        DeleteDC(g_pop.dc);
        HWND gone = g_pop.wnd;
        if (g_panel && g_pop.picked) SetForegroundWindow(g_panel);
        if (IsWindow(gone)) DestroyWindow(gone);
        if (!g_panel) FreeFonts();
    }
    g_pop.wnd = nullptr;
    Gdiplus::GdiplusShutdown(token);
    return g_pop.picked;
}

bool PanelBusy() {
    return g_editing || PopupOpen() || (g_panel && !IsWindowEnabled(g_panel));
}

void PanelRefresh() {
    if (!g_panel) return;
    AppState st = GetAppState();
    if (st.library != g_shown) {
        for (size_t i = st.library.size(); i < g_shown.size(); i++) DestroyWindow(GetDlgItem(g_strip, int(ID_ITEM + i)));
        for (size_t i = g_shown.size(); i < st.library.size(); i++) AddButton(g_strip, int(ID_ITEM + i), L"");
        g_shown = st.library;
        PlaceTiles();
    }
    for (size_t i = 0; i < st.library.size(); i++)
        SetDlgItemTextW(g_strip, int(ID_ITEM + i), TitleOf(st.library[i]).c_str());
    if (st.video != g_current) {  // geser ke video yang baru dipilih
        EndRename(true);
        g_current = st.video;
        InvalidateRect(g_panel, nullptr, FALSE);
        int i = int(std::find(g_shown.begin(), g_shown.end(), g_current) - g_shown.begin());
        int left = i * S(kTileW + kTileGap), right = left + S(kTileW + 2 * kRing);
        if (i < int(g_shown.size())) g_scroll = std::clamp(g_scroll, std::max(0, right - StripWidth()), left);
        PlaceTiles();
    }
    for (int id : {ID_DISPLAY, ID_FIT, ID_FPS, ID_PLAYLIST})
        SetDlgItemTextW(g_panel, id, DisplayLabel(id).c_str());
    SetDlgItemTextW(g_panel, ID_UPDATE, UpdateLabel());
    SetDlgItemTextW(g_panel, ID_PAUSE, st.userPaused ? L"Play" : L"Pause");
    ShowWindow(GetDlgItem(g_panel, ID_PAUSE), st.video.empty() || g_sheet ? SW_HIDE : SW_SHOWNA);
    SetDlgItemTextW(g_panel, ID_OPTIMIZE, st.notice == Notice::Failed ? L"Try again" : L"Make lighter");
    bool ask = st.notice == Notice::Oversize || st.notice == Notice::Failed;
    ShowWindow(GetDlgItem(g_panel, ID_OPTIMIZE), ask ? SW_SHOWNA : SW_HIDE);
    PlaceTitle();
    Redraw();
}

void PanelShow() {
    if (g_panel) {
        ShowWindow(g_panel, SW_RESTORE);
        SetForegroundWindow(g_panel);
        return;
    }
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = PanelProc;
        wc.hInstance = inst;
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"NocturnePanel";
        registered = RegisterClassW(&wc) != 0;
        wc.lpszClassName = L"NocturneStrip";
        RegisterClassW(&wc);
    }
    Gdiplus::GdiplusStartupInput in;
    if (Gdiplus::GdiplusStartup(&g_gdip, &in, nullptr) != Gdiplus::Ok) return;

    POINT cur;
    GetCursorPos(&cur);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
    const RECT& a = mi.rcWork;
    g_panel = CreateWindowExW(0, L"NocturnePanel", L"Nocturne",
                              WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, a.left, a.top,
                              10, 10, nullptr, nullptr, inst, nullptr);
    if (!g_panel) return;
    g_dpi = GetDpiForWindow(g_panel);
    BOOL dark = TRUE;
    COLORREF bg = kNight;
    DwmSetWindowAttribute(g_panel, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DwmSetWindowAttribute(g_panel, DWMWA_BORDER_COLOR, &bg, sizeof bg);
    PlayerPrepare();
    g_dropRegistered = SUCCEEDED(RegisterDragDrop(g_panel, &g_dropTarget));
    if (!g_dropRegistered) DragAcceptFiles(g_panel, TRUE);
    MakeFonts();

    g_sheet = g_editing = false;
    g_slide = 0;
    AddButton(g_panel, ID_PAUSE, L"");
    AddButton(g_panel, ID_OPTIMIZE, L"");
    g_strip = CreateWindowExW(WS_EX_CONTROLPARENT, L"NocturneStrip", L"Library", WS_CHILD | WS_VISIBLE,
                              0, 0, 0, 0, g_panel, nullptr, inst, nullptr);
    AddButton(g_strip, ID_ADD, L"Add video");
    AddButton(g_panel, ID_COVERED, L"Pause when apps cover the screen");
    AddButton(g_panel, ID_BATTERY, L"Pause on battery");
    AddButton(g_panel, ID_STARTUP, L"Start with Windows");
    AddButton(g_panel, ID_AUTOUPDATE, L"Check daily for updates");
    AddButton(g_panel, ID_UPDATE, UpdateLabel());
    AddButton(g_panel, ID_EXIT, L"Quit");
    HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 0, 0, g_panel, HMENU(INT_PTR(ID_EDIT)), inst, nullptr);
    SendMessageW(edit, EM_SETLIMITTEXT, 60, 0);
    SetWindowSubclass(edit, EditProc, 1, 0);
    AddButton(g_panel, ID_TITLE, L"Rename");
    for (int id : {ID_DISPLAY, ID_FIT, ID_FPS, ID_PLAYLIST}) AddButton(g_panel, id, L"");
    AddButton(g_panel, ID_GEAR, L"Settings");
    AddButton(g_panel, ID_MIN, L"Minimize");
    AddButton(g_panel, ID_CLOSE, L"Close");
    for (int id : {ID_COVERED, ID_BATTERY, ID_STARTUP, ID_AUTOUPDATE, ID_UPDATE, ID_EXIT}) ShowWindow(GetDlgItem(g_panel, id), SW_HIDE);
    FitWindow();
    PanelRefresh();

    // Tengah monitor tempat kursor berada.
    RECT r;
    GetWindowRect(g_panel, &r);
    int x = (a.left + a.right - (r.right - r.left)) / 2, y = (a.top + a.bottom - (r.bottom - r.top)) / 2;
    SetWindowPos(g_panel, nullptr, x, std::max(y, int(a.top)), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(g_panel, SW_SHOW);
    SetForegroundWindow(g_panel);
    SetFocus(GetAppState().video.empty() ? GetDlgItem(g_strip, ID_ADD) : GetDlgItem(g_panel, ID_PAUSE));
}
