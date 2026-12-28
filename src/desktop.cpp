#include "app.h"

static const wchar_t kClass[] = L"NocturneSurface";

struct Desktop {
    HWND parent = nullptr;
    HWND icons = nullptr;
};

static Desktop FindDesktop() {
    Desktop d;
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return d;

    // Undocumented Explorer request for the WorkerW layer behind the icons.
    DWORD_PTR r;
    SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 1000, &r);

    HWND defView = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
    bool raised = GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP;
    if (raised) {
        if (defView) { d.parent = progman; d.icons = defView; }
        return d;
    }

    // Older Explorer builds place the wallpaper host after the icon host.
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, L"WorkerW", nullptr)) != nullptr) {
        if (FindWindowExW(w, nullptr, L"SHELLDLL_DefView", nullptr)) {
            d.parent = FindWindowExW(nullptr, w, L"WorkerW", nullptr);
            break;
        }
    }
    return d;
}

HWND CreateWallpaperWindow(HINSTANCE inst) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = inst;
        wc.lpszClassName = kClass;
        registered = RegisterClassW(&wc) != 0;
    }
    Desktop d = FindDesktop();
    if (!d.parent) return nullptr;

    HWND wall = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE, kClass, L"",
                                WS_CHILD | WS_DISABLED, 0, 0, 1, 1, d.parent, nullptr, inst, nullptr);
    if (!wall) return nullptr;
    FitWallpaperWindow(wall);
    ShowWindow(wall, SW_SHOWNOACTIVATE);
    return wall;
}

// Avoid z-order fights with other wallpaper apps.
static bool BetweenIconsAndWallpaper(HWND wall, HWND icons) {
    for (HWND w = GetWindow(wall, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (w == icons) return true;
        wchar_t cls[16];
        GetClassNameW(w, cls, 16);
        if (!wcscmp(cls, L"WorkerW")) return false;
    }
    return false;
}

void FitWallpaperWindow(HWND wall) {
    HWND parent = GetAncestor(wall, GA_PARENT);
    HWND icons = FindWindowExW(parent, nullptr, L"SHELLDLL_DefView", nullptr);

    POINT p{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    RECT now;
    GetWindowRect(wall, &now);
    bool sameRect = now.left == p.x && now.top == p.y && now.right - now.left == w && now.bottom - now.top == h;
    bool sameOrder = !icons || BetweenIconsAndWallpaper(wall, icons);
    if (sameRect && sameOrder) return;

    ScreenToClient(parent, &p);
    SetWindowPos(wall, icons ? icons : HWND_TOP, p.x, p.y, w, h, SWP_NOACTIVATE);
}

void RestoreDesktop() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && !(GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP))
        SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, nullptr, 0);
}
