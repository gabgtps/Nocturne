#include "app.h"
#include <dwmapi.h>

std::vector<RECT> GetMonitors() {
    std::vector<RECT> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT r, LPARAM p) -> BOOL {
        reinterpret_cast<std::vector<RECT>*>(p)->push_back(*r);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

struct CoverState {
    std::vector<RECT> monitors;
    std::vector<bool> covered;
};

static BOOL CALLBACK CheckWindow(HWND h, LPARAM p) {
    auto& s = *reinterpret_cast<CoverState*>(p);
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;

    // Lewati overlay tembus-klik (mis. overlay GPU) yang sebenarnya tidak menutupi desktop.
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & (WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return TRUE;
    wchar_t cls[32];
    GetClassNameW(h, cls, 32);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return TRUE;

    RECT r;
    GetWindowRect(h, &r);
    bool zoomed = IsZoomed(h);
    HMONITOR on = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(on, &mi);
    for (size_t i = 0; i < s.monitors.size(); i++) {
        const RECT& m = s.monitors[i];
        bool full = r.left <= m.left && r.top <= m.top && r.right >= m.right && r.bottom >= m.bottom;
        if (full || (zoomed && EqualRect(&mi.rcMonitor, &m))) s.covered[i] = true;
    }
    return TRUE;
}

bool AllMonitorsCovered() {
    CoverState s;
    s.monitors = GetMonitors();
    s.covered.resize(s.monitors.size());
    EnumWindows(CheckWindow, reinterpret_cast<LPARAM>(&s));
    for (bool c : s.covered)
        if (!c) return false;
    return !s.covered.empty();
}

bool OnBattery() {
    SYSTEM_POWER_STATUS ps;
    return GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
}
