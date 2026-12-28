#include "app.h"
#include "automation.h"
#include <algorithm>
#include <commctrl.h>
#include <dwmapi.h>
#include <shlwapi.h>

static int Minute(const std::wstring& s) {
    if (s.size() != 5 || s[2] != L':' || s[3] > L'5') return -1;
    for (int i : {0, 1, 3, 4}) if (s[i] < L'0' || s[i] > L'9') return -1;
    int hour = (s[0] - L'0') * 10 + s[1] - L'0';
    return hour < 24 ? hour * 60 + (s[3] - L'0') * 10 + s[4] - L'0' : -1;
}

std::wstring Clock(int minute) {
    wchar_t text[6];
    swprintf_s(text, L"%02d:%02d", minute / 60, minute % 60);
    return text;
}

void Automation::load(const std::wstring& ini, size_t count) {
    wchar_t buf[4096]{};
    GetPrivateProfileStringW(L"Automation", L"Apps", L"", buf, ARRAYSIZE(buf), ini.c_str());
    apps = buf;
    hotkeys = GetPrivateProfileIntW(L"Automation", L"Hotkeys", 0, ini.c_str()) != 0;
    std::wstring section(32768, 0);
    GetPrivateProfileSectionW(L"Schedule", section.data(), DWORD(section.size()), ini.c_str());
    for (auto p = section.data(); *p; p += wcslen(p) + 1) {
        auto eq = wcschr(p, L'=');
        if (!eq) continue;
        int minute = Minute(std::wstring(p, eq));
        wchar_t* end;
        auto index = wcstoul(eq + 1, &end, 10);
        if (minute >= 0 && end != eq + 1 && !*end && index < count) daily[minute] = index;
    }
}

bool Automation::save(const std::wstring& ini) const {
    std::wstring section;
    for (auto [minute, index] : daily)
        section += Clock(minute) + L"=" + std::to_wstring(index) + L'\0';
    section += L'\0';
    return WritePrivateProfileSectionW(L"Schedule", section.c_str(), ini.c_str()) &&
        WritePrivateProfileStringW(L"Automation", L"Apps", apps.c_str(), ini.c_str()) &&
        WritePrivateProfileStringW(L"Automation", L"Hotkeys", hotkeys ? L"1" : L"0", ini.c_str());
}

void Automation::remove(size_t index) {
    std::erase_if(daily, [=](auto& entry) { return entry.second == index; });
    for (auto& entry : daily) if (entry.second > index) --entry.second;
}

size_t Automation::due(const SYSTEMTIME& time) {
    if (daily.empty()) return SIZE_MAX;
    auto it = daily.upper_bound(time.wHour * 60 + time.wMinute);
    FILETIME ft;
    if (!SystemTimeToFileTime(&time, &ft)) return SIZE_MAX;
    auto day = ((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 864000000000ULL;
    if (it == daily.begin()) {
        it = daily.end();
        --day;
    }
    --it;
    auto slot = day * 1440 + it->first;
    if (slot == applied) return SIZE_MAX;
    applied = slot;
    return it->second;
}

static std::wstring ExeName(HWND window) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || pid == GetCurrentProcessId()) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    wchar_t path[1024];
    DWORD length = ARRAYSIZE(path);
    bool ok = QueryFullProcessImageNameW(process, 0, path, &length) != FALSE;
    CloseHandle(process);
    return ok ? PathFindFileNameW(path) : L"";
}

static bool Listed(const std::wstring& apps, const std::wstring& name) {
    for (size_t start = 0; start < apps.size();) {
        auto end = apps.find(L';', start);
        if (!_wcsicmp(name.c_str(), apps.substr(start, end - start).c_str())) return true;
        if (end == apps.npos) break;
        start = end + 1;
    }
    return false;
}

bool Automation::matchesForeground() const {
    if (apps.empty()) return false;
    auto name = ExeName(GetForegroundWindow());
    return !name.empty() && Listed(apps, name);
}

bool SetShortcuts(HWND window, bool enabled) {
    constexpr UINT modifiers = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
    if (enabled && RegisterHotKey(window, ID_PAUSE, modifiers, 'P')) {
        if (RegisterHotKey(window, ID_NEXT, modifiers, 'N')) return true;
    }
    UnregisterHotKey(window, ID_PAUSE);
    UnregisterHotKey(window, ID_NEXT);
    return !enabled;
}

constexpr COLORREF kNight = RGB(18, 25, 37), kField = RGB(35, 46, 65), kHaze = RGB(49, 62, 84);
constexpr COLORREF kLamp = RGB(248, 193, 143), kText = RGB(247, 245, 241), kMuted = RGB(190, 202, 221);

static int Px(HWND h, int v) { return MulDiv(v, GetDpiForWindow(h), 96); }

static void Fill(HDC dc, const RECT& r, COLORREF color) {
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, HBRUSH(GetStockObject(DC_BRUSH)));
}

static void Outline(HDC dc, const RECT& r) {
    SetDCBrushColor(dc, kLamp);
    FrameRect(dc, &r, HBRUSH(GetStockObject(DC_BRUSH)));
}

static void Label(HDC dc, const std::wstring& text, RECT r, COLORREF color) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
}

static std::wstring Caption(HWND h) {
    wchar_t text[256]{};
    GetWindowTextW(h, text, ARRAYSIZE(text));
    return text;
}

// Single-line edits sit inside a taller field so their text is centered.
static RECT FieldRect(HWND h) {
    RECT edit, inset{0, 0, 4, 4};
    GetWindowRect(GetDlgItem(h, 306), &edit);
    MapWindowPoints(nullptr, h, reinterpret_cast<POINT*>(&edit), 2);
    MapDialogRect(h, &inset);
    InflateRect(&edit, inset.right, inset.bottom);
    return edit;
}

static void DrawButton(const NMCUSTOMDRAW& d) {
    HWND h = d.hdr.hwndFrom;
    RECT r = d.rc;
    bool hot = (d.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
    bool focus = (d.uItemState & CDIS_FOCUS) && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    bool save = d.hdr.idFrom == IDOK;
    Fill(d.hdc, r, save ? (hot ? RGB(255, 214, 177) : kLamp) : hot ? RGB(73, 88, 112) : kHaze);
    Label(d.hdc, Caption(h), r, save ? kNight : kText);
    if (focus) {
        if (d.hdr.idFrom == IDOK) InflateRect(&r, -Px(h, 3), -Px(h, 3)), DrawFocusRect(d.hdc, &r);
        else Outline(d.hdc, d.rc);
    }
}

static BOOL CALLBACK AddRunningApp(HWND h, LPARAM param) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || !GetWindowTextLengthW(h) ||
        (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return TRUE;
    auto& names = *reinterpret_cast<std::vector<std::wstring>*>(param);
    auto name = ExeName(h);
    // Explorer owns the desktop, so a rule for it would pause the visible wallpaper.
    if (!name.empty() && _wcsicmp(name.c_str(), L"explorer.exe") &&
        std::none_of(names.begin(), names.end(), [&](auto& n) { return !_wcsicmp(n.c_str(), name.c_str()); }))
        names.push_back(name);
    return names.size() < 12;
}

static void PickRunningApp(HWND h) {
    std::vector<std::wstring> names;
    EnumWindows(AddRunningApp, LPARAM(&names));
    if (names.empty()) {
        MessageBoxW(h, L"Open the app first, then try again.", L"App rules", MB_OK);
        return;
    }
    std::vector<MenuItem> items;
    for (size_t i = 0; i < names.size(); ++i) items.push_back({int(i) + 1, L"\xECAA", names[i].c_str()});
    RECT r;
    GetWindowRect(GetDlgItem(h, 308), &r);
    int choice = PopupAt({r.left, r.bottom}, L"Running apps", items);
    if (!choice || !IsWindow(h)) return;
    HWND edit = GetDlgItem(h, 306);
    wchar_t text[4096];
    GetWindowTextW(edit, text, ARRAYSIZE(text));
    std::wstring apps = text;
    auto& name = names[choice - 1];
    if (!Listed(apps, name) && apps.size() + name.size() + 1 < ARRAYSIZE(text)) {
        if (!apps.empty() && apps.back() != L';') apps += L';';
        SetWindowTextW(edit, (apps + name).c_str());
    }
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, WPARAM(-2), -1);
}

static INT_PTR CALLBACK EditDialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(h, DWLP_USER, l);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        SendDlgItemMessageW(h, 306, EM_SETLIMITTEXT, 4095, 0);
        SetDlgItemTextW(h, 306, reinterpret_cast<Automation*>(l)->apps.c_str());
        return TRUE;
    }
    case WM_ERASEBKGND: {
        RECT r;
        GetClientRect(h, &r);
        Fill(HDC(w), r, kNight);
        r = FieldRect(h);
        Fill(HDC(w), r, kField);
        if (GetFocus() == GetDlgItem(h, 306)) Outline(HDC(w), r);
        SetWindowLongPtrW(h, DWLP_MSGRESULT, 1);
        return TRUE;
    }
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        COLORREF back = msg == WM_CTLCOLOREDIT ? kField : kNight;
        SetTextColor(HDC(w), GetDlgCtrlID(HWND(l)) == 311 ? kMuted : kText);
        SetBkColor(HDC(w), back);
        SetDCBrushColor(HDC(w), back);
        return INT_PTR(GetStockObject(DC_BRUSH));
    }
    case WM_NOTIFY: {
        auto& d = *reinterpret_cast<NMCUSTOMDRAW*>(l);
        if (d.hdr.code != NM_CUSTOMDRAW || d.dwDrawStage != CDDS_PREPAINT) return FALSE;
        DrawButton(d);
        SetWindowLongPtrW(h, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
        return TRUE;
    }
    case WM_COMMAND: break;
    default: return FALSE;
    }
    switch (LOWORD(w)) {
    case 306:
        if (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS) {
            RECT r = FieldRect(h);
            InvalidateRect(h, &r, TRUE);
        }
        return TRUE;
    case 308: PickRunningApp(h); return TRUE;
    case IDOK: {
        wchar_t text[4096];
        GetDlgItemTextW(h, 306, text, ARRAYSIZE(text));
        std::wstring names;
        wchar_t* context = nullptr;
        for (auto p = wcstok_s(text, L";", &context); p; p = wcstok_s(nullptr, L";", &context)) {
            StrTrimW(p, L" \t");
            if (!*p) continue;
            if (wcspbrk(p, L"\\/:*?\"<>|") || _wcsicmp(PathFindExtensionW(p), L".exe")) {
                MessageBoxW(h, L"Use file names separated by semicolons, e.g. game.exe;editor.exe.", L"App rules", MB_ICONWARNING);
                return TRUE;
            }
            if (!names.empty()) names += L';';
            names += p;
        }
        reinterpret_cast<Automation*>(GetWindowLongPtrW(h, DWLP_USER))->apps = names;
        EndDialog(h, IDOK);
        return TRUE;
    }
    case IDCANCEL: EndDialog(h, IDCANCEL); return TRUE;
    }
    return FALSE;
}

bool Automation::edit(HWND owner) {
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(102), owner, EditDialog, LPARAM(this)) == IDOK;
}
