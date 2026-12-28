#include "app.h"
#include "automation.h"
#include <algorithm>
#include <shlwapi.h>

static int Minute(const std::wstring& s) {
    if (s.size() != 5 || s[2] != L':' || s[3] > L'5') return -1;
    for (int i : {0, 1, 3, 4}) if (s[i] < L'0' || s[i] > L'9') return -1;
    int hour = (s[0] - L'0') * 10 + s[1] - L'0';
    return hour < 24 ? hour * 60 + (s[3] - L'0') * 10 + s[4] - L'0' : -1;
}

static std::wstring Clock(int minute) {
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

bool Automation::matchesForeground() const {
    if (apps.empty()) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[1024];
    DWORD length = ARRAYSIZE(path);
    bool ok = QueryFullProcessImageNameW(process, 0, path, &length) != FALSE;
    CloseHandle(process);
    if (!ok) return false;
    auto name = PathFindFileNameW(path);
    for (size_t start = 0; start < apps.size();) {
        auto end = apps.find(L';', start);
        if (!_wcsicmp(name, apps.substr(start, end - start).c_str())) return true;
        if (end == apps.npos) break;
        start = end + 1;
    }
    return false;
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

struct Editor {
    Automation& draft;
    const std::vector<std::wstring>& titles;

    void refresh(HWND h) {
        SendDlgItemMessageW(h, 303, LB_RESETCONTENT, 0, 0);
        for (auto [minute, index] : draft.daily) {
            auto row = Clock(minute) + L"     " + titles[index];
            SendDlgItemMessageW(h, 303, LB_ADDSTRING, 0, LPARAM(row.c_str()));
        }
    }
};

static INT_PTR CALLBACK EditDialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(h, DWLP_USER, l);
        auto& editor = *reinterpret_cast<Editor*>(l);
        for (auto& title : editor.titles)
            SendDlgItemMessageW(h, 302, CB_ADDSTRING, 0, LPARAM(title.c_str()));
        SendDlgItemMessageW(h, 302, CB_SETCURSEL, 0, 0);
        EnableWindow(GetDlgItem(h, 304), !editor.titles.empty());
        SendDlgItemMessageW(h, 301, EM_SETLIMITTEXT, 5, 0);
        SetDlgItemTextW(h, 301, L"08:00");
        SendDlgItemMessageW(h, 306, EM_SETLIMITTEXT, 4095, 0);
        SetDlgItemTextW(h, 306, editor.draft.apps.c_str());
        CheckDlgButton(h, 307, editor.draft.hotkeys ? BST_CHECKED : BST_UNCHECKED);
        editor.refresh(h);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    auto ptr = GetWindowLongPtrW(h, DWLP_USER);
    if (!ptr) return FALSE;
    auto& editor = *reinterpret_cast<Editor*>(ptr);
    auto& draft = editor.draft;
    switch (LOWORD(w)) {
    case 304: {
        wchar_t text[6];
        GetDlgItemTextW(h, 301, text, ARRAYSIZE(text));
        int minute = Minute(text);
        auto index = SendDlgItemMessageW(h, 302, CB_GETCURSEL, 0, 0);
        if (minute < 0 || index == CB_ERR) {
            MessageBoxW(h, L"Choose a wallpaper and enter a time from 00:00 to 23:59.", L"Daily schedule", MB_ICONWARNING);
            return TRUE;
        }
        draft.daily[minute] = size_t(index);
        editor.refresh(h);
        return TRUE;
    }
    case 305: {
        auto index = SendDlgItemMessageW(h, 303, LB_GETCURSEL, 0, 0);
        if (index != LB_ERR) draft.daily.erase(std::next(draft.daily.begin(), index));
        editor.refresh(h);
        return TRUE;
    }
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
        draft.apps = names;
        draft.hotkeys = IsDlgButtonChecked(h, 307) == BST_CHECKED;
        EndDialog(h, IDOK);
        return TRUE;
    }
    case IDCANCEL: EndDialog(h, IDCANCEL); return TRUE;
    }
    return FALSE;
}

bool Automation::edit(HWND owner, const std::vector<std::wstring>& titles) {
    Editor editor{*this, titles};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(102), owner, EditDialog, LPARAM(&editor)) == IDOK;
}
