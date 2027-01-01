#include "app.h"
#include "blood_fx.h"
#include "playlist.h"
#include "automation.h"
#include <algorithm>
#include <memory>
#include <shobjidl.h>
#include <wrl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wtsapi32.h>

constexpr UINT_PTR kTimer = 1;
static const wchar_t kName[] = L"Nocturne";
static const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static HINSTANCE g_inst;
static HWND g_main, g_wall;
static UINT g_taskbarCreated, g_showMsg;
static NOTIFYICONDATAW g_tray{sizeof g_tray};
static std::wstring g_ini, g_video;
static std::vector<Display> g_displays;
static size_t g_screen; // Zero targets all displays.
static Fit g_fit;
static int g_fps;
static constexpr const wchar_t* modes[]{L"Fill", L"Fit", L"Stretch", L"Center"};
static constexpr int limits[]{0, 24, 30, 60};

const std::vector<Display>& Displays() { return g_displays; }
const std::wstring& PreviewPath() { return g_screen ? g_displays[g_screen - 1].path : g_video; }
SIZE PreviewDisplaySize() {
    if (g_displays.empty()) return {};
    const auto& r = g_displays[g_screen ? g_screen - 1 : 0].bounds;
    return {r.right - r.left, r.bottom - r.top};
}
Fit WallpaperFit() { return g_fit; }
int FrameLimit() { return g_fps; }

static bool g_userPaused, g_locked, g_displayOff, g_picking;
static bool g_batteryPause = true;
static bool g_coveredPause = true;
static bool g_paused, g_covered;
static const wchar_t* g_status = L"";
static const wchar_t* g_error;
static bool g_primaryError;
static std::vector<std::wstring> g_library, g_titles;
static Playlist rotation;
static Automation automation;
static std::wstring rotationDisplay;
static Notice g_notice;
static int g_progress;
static std::wstring g_optSrc, g_optDst;

struct Backoff {
    uint64_t next = 0, delay = 1000;
    bool due(uint64_t now) {
        if (now < next) return false;
        next = now + delay;
        delay = std::min<uint64_t>(delay * 2, 30000);
        return true;
    }
};
struct FileProbe {
    HWND notify;
    std::vector<std::wstring> paths;
    std::vector<bool> missing;
};
static bool g_playerReady = true, g_probing, g_probePending;
static Backoff g_playerRetry, g_fileRetry;
static std::vector<std::wstring> g_missing;

static std::wstring ExePath() {
    std::wstring p(32768, 0);
    p.resize(GetModuleFileNameW(nullptr, p.data(), DWORD(p.size())));
    return p;
}

static bool SamePath(const std::wstring& a, const std::wstring& b) { return !_wcsicmp(a.c_str(), b.c_str()); }

static std::wstring NewTitle() {
    for (int n = 1;; n++) {
        std::wstring t = L"Nocturne No. " + std::to_wstring(n);
        if (std::find(g_titles.begin(), g_titles.end(), t) == g_titles.end()) return t;
    }
}

static void AddToLibrary(const std::wstring& path) {
    for (auto& p : g_library)
        if (SamePath(p, path)) return;
    g_library.push_back(path);
    g_titles.push_back(blood_fx::IsPath(path) ? blood_fx::Title(path) : NewTitle());
}

static void LoadSettings() {
    std::wstring exe = ExePath();
    g_ini = exe.substr(0, exe.find_last_of(L'\\') + 1) + L"nocturne.ini";
    // The profile API needs a UTF-16 BOM for Unicode paths.
    HANDLE f = CreateFileW(g_ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD n;
        WriteFile(f, L"\xFEFF", 2, &n, nullptr);
        CloseHandle(f);
    }
    std::wstring buf(32768, 0);
    buf.resize(GetPrivateProfileStringW(kName, L"video", L"", buf.data(), DWORD(buf.size()), g_ini.c_str()));
    g_video = buf;
    std::vector<wchar_t> sec(1 << 18);
    GetPrivateProfileSectionW(L"Library", sec.data(), DWORD(sec.size()), g_ini.c_str());
    for (wchar_t* p = sec.data(); *p; p += wcslen(p) + 1)
        if (wchar_t* eq = wcschr(p, L'=')) {
            wchar_t t[128];
            GetPrivateProfileStringW(L"Titles", std::wstring(p, eq).c_str(), L"", t, 128, g_ini.c_str());
            g_library.push_back(eq + 1);
            g_titles.push_back(t);
        }
    automation.load(g_ini, g_library.size());
    rotation.enabled = GetPrivateProfileIntW(L"Playlist", L"Auto", 0, g_ini.c_str()) != 0;
    rotation.shuffle = GetPrivateProfileIntW(L"Playlist", L"Shuffle", 0, g_ini.c_str()) != 0;
    int minutes = GetPrivateProfileIntW(L"Playlist", L"Minutes", 5, g_ini.c_str());
    for (int m : Playlist::intervals)
        if (minutes == m) rotation.minutes = m;
    GetPrivateProfileStringW(L"Playlist", L"Display", L"", sec.data(), DWORD(sec.size()), g_ini.c_str());
    rotationDisplay = sec.data();
    GetPrivateProfileStringW(L"Playlist", L"Items", L"", sec.data(), DWORD(sec.size()), g_ini.c_str());
    for (wchar_t* item = sec.data(); *item;) {
        wchar_t* end;
        auto i = wcstoul(item, &end, 10);
        if (end == item || (*end && *end != L',')) break;
        if (i < g_library.size() && !rotation.contains(i)) rotation.picks.push_back(i);
        item = *end ? end + 1 : end;
    }
    rotation.reset(g_library.size());
    for (auto& t : g_titles)
        if (t.empty()) t = NewTitle();
    UINT fit = GetPrivateProfileIntW(kName, L"fit", 0, g_ini.c_str());
    if (fit < std::size(modes)) g_fit = Fit(fit);
    int fps = GetPrivateProfileIntW(kName, L"fps", 0, g_ini.c_str());
    for (int limit : limits) if (fps == limit) g_fps = limit;
    g_batteryPause = GetPrivateProfileIntW(kName, L"pauseOnBattery", 1, g_ini.c_str()) != 0;
    g_coveredPause = GetPrivateProfileIntW(kName, L"pauseWhenCovered", 1, g_ini.c_str()) != 0;
}

static void RefreshDisplays() {
    auto screens = EnumerateDisplays();
    if (screens.empty()) return;
    auto selected = g_screen ? g_displays[g_screen - 1].key : L"";
    g_screen = 0;
    for (size_t i = 0; i < screens.size(); ++i) {
        auto& d = screens[i];
        if (d.key == selected) g_screen = i + 1;
        std::wstring path(32768, 0);
        path.resize(GetPrivateProfileStringW(L"Displays", d.key.c_str(), L"", path.data(), DWORD(path.size()), g_ini.c_str()));
        auto found = std::find(g_library.begin(), g_library.end(), path);
        d.path = found == g_library.end() ? g_video : *found;
    }
    g_displays = std::move(screens);
    g_video = g_displays.front().path;
    if (!g_screen && std::any_of(g_displays.begin(), g_displays.end(),
        [](const Display& d) { return !SamePath(d.path, g_video); })) g_screen = 1;
}

static void SavePlaylist() {
    std::wstring items;
    for (auto i : rotation.picks) {
        if (!items.empty()) items += L",";
        items += std::to_wstring(i);
    }
    WritePrivateProfileStringW(L"Playlist", L"Items", items.c_str(), g_ini.c_str());
    WritePrivateProfileStringW(L"Playlist", L"Display", rotationDisplay.c_str(), g_ini.c_str());
    WritePrivateProfileStringW(L"Playlist", L"Auto", rotation.enabled ? L"1" : L"0", g_ini.c_str());
    WritePrivateProfileStringW(L"Playlist", L"Shuffle", rotation.shuffle ? L"1" : L"0", g_ini.c_str());
    WritePrivateProfileStringW(L"Playlist", L"Minutes", std::to_wstring(rotation.minutes).c_str(), g_ini.c_str());
}

static void SaveCurrent() {
    for (auto& d : g_displays)
        WritePrivateProfileStringW(L"Displays", d.key.c_str(), d.path.c_str(), g_ini.c_str());
    WritePrivateProfileStringW(kName, L"video", g_video.c_str(), g_ini.c_str());
}

static void SaveSettings() {
    SaveCurrent();
    WritePrivateProfileStringW(kName, L"fit", std::to_wstring(int(g_fit)).c_str(), g_ini.c_str());
    WritePrivateProfileStringW(kName, L"fps", std::to_wstring(g_fps).c_str(), g_ini.c_str());
    WritePrivateProfileStringW(kName, L"pauseOnBattery", g_batteryPause ? L"1" : L"0", g_ini.c_str());
    WritePrivateProfileStringW(kName, L"pauseWhenCovered", g_coveredPause ? L"1" : L"0", g_ini.c_str());
    auto save = [](const wchar_t* name, const std::vector<std::wstring>& list) {
        std::wstring sec;
        for (size_t i = 0; i < list.size(); i++) sec += std::to_wstring(i) + L"=" + list[i] + L'\0';
        sec += L'\0';
        WritePrivateProfileSectionW(name, sec.c_str(), g_ini.c_str());
    };
    save(L"Library", g_library);
    save(L"Titles", g_titles);
}

static bool StartupEnabled() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kName, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

static std::wstring StartupExe() {
    constexpr wchar_t key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
                              L"{32F95FBE-9046-40EF-83C0-D32B22588D94}_is1";
    std::wstring dir(32768, 0);
    DWORD size = DWORD(dir.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"InstallLocation", RRF_RT_REG_SZ, nullptr, dir.data(), &size)
        != ERROR_SUCCESS || !dir[0]) return {};
    dir.resize(wcslen(dir.c_str()));
    if (dir.back() != L'\\') dir += L'\\';
    return dir + L"Nocturne.exe";
}

static bool WriteStartup(const std::wstring& exe) {
    std::wstring cmd = L"\"" + exe + L"\" --background";
    return RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kName, REG_SZ, cmd.c_str(),
                           DWORD((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static void ToggleStartup() {
    if (StartupEnabled()) RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kName);
    else {
        auto exe = StartupExe();
        WriteStartup(exe.empty() ? ExePath() : exe);
    }
}

static void SyncStartup() {
    auto exe = StartupExe();
    if (!SamePath(exe, ExePath())) return;
    bool legacy = RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"Latar", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    if ((legacy || StartupEnabled()) && WriteStartup(exe) && legacy)
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"Latar");
}

static void ReplaceLatar() {
    if (HWND old = FindWindowW(L"LatarMain", nullptr)) PostMessageW(old, WM_COMMAND, 107, 0);
}

static void AddTray() {
    if (!g_tray.hIcon)
        g_tray.hIcon = HICON(LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                        GetSystemMetrics(SM_CYSMICON), 0));
    g_tray.hWnd = g_main;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_tray.uCallbackMessage = WM_APP_TRAY;
    wcscpy_s(g_tray.szTip, kName);
    Shell_NotifyIconW(NIM_ADD, &g_tray);
}

static void UpdatePause() {
    bool battery = g_batteryPause && OnBattery();
    bool rule = automation.matchesForeground();
    g_covered = !rule && !g_userPaused && !g_locked && !g_displayOff && !battery && g_coveredPause && AllMonitorsCovered();
    const wchar_t* why = g_userPaused                             ? L"Paused"
                         : g_locked || g_displayOff                ? L"Paused while the screen is off or locked"
                         : battery                                 ? L"Paused to save battery"
                         : rule                                    ? L"Paused by an app rule"
                         : g_covered                               ? L"Paused while apps cover the screen"
                                                                   : nullptr;
    bool p = why != nullptr;
    if (p != g_paused) {
        g_paused = p;
        PlayerSetPaused(p);
    }
    const wchar_t* status = g_video.empty() ? L"Choose a video or drag it here"
                            : !g_playerReady ? L"Waiting for the graphics device"
                            : g_error ? g_error : why ? why : L"Playing on your desktop";
    if (status != g_status) {
        g_status = status;
        PanelRefresh();
    }
}

static void Fail(const wchar_t* text, bool primary = true) {
    if (!primary && g_primaryError) return;
    g_primaryError = primary;
    g_error = text;
    UpdatePause();
    if (PanelWindow()) return;
    NOTIFYICONDATAW n = g_tray;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_WARNING;
    wcscpy_s(n.szInfoTitle, kName);
    wcsncpy_s(n.szInfo, text, _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

static bool Contains(const std::vector<std::wstring>& paths, const std::wstring& path) {
    return std::any_of(paths.begin(), paths.end(), [&](auto& p) { return SamePath(p, path); });
}

static void CALLBACK ProbeFiles(PTP_CALLBACK_INSTANCE instance, void* data) {
    std::unique_ptr<FileProbe> probe(static_cast<FileProbe*>(data));
    CallbackMayRunLong(instance);
    for (auto& path : probe->paths)
        probe->missing.push_back(!blood_fx::IsPath(path) && GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES);
    if (PostMessageW(probe->notify, WM_APP_PROBE, 0, LPARAM(probe.get()))) probe.release();
}

// Offline drives can block file queries for seconds, so check them on a worker.
static void StartProbe() {
    g_probePending = true;
    if (g_probing) return;
    auto probe = std::make_unique<FileProbe>();
    probe->notify = g_main;
    if (!g_video.empty()) probe->paths.push_back(g_video);
    for (auto& d : g_displays)
        if (!d.path.empty() && !Contains(probe->paths, d.path)) probe->paths.push_back(d.path);
    std::erase_if(g_missing, [&](auto& path) { return !Contains(probe->paths, path); });
    g_probePending = false;
    if (probe->paths.empty()) return;
    if (!TrySubmitThreadpoolCallback(ProbeFiles, probe.get(), nullptr)) return;
    probe.release();
    g_probing = true;
}

static void OpenVideo() {
    g_primaryError = false;
    g_error = nullptr;
    std::erase_if(g_missing, [](auto& path) { return SamePath(path, g_video); });
    if (!g_playerReady) return;
    if (g_notice != Notice::Working) g_notice = Notice::None;
    if (g_video.empty()) {
        PlayerClose();
        PlayerPrepare();
        return;
    }
    if (!blood_fx::IsPath(g_video) && GetFileAttributesW(g_video.c_str()) == INVALID_FILE_ATTRIBUTES) {
        PlayerClose();
        g_missing.push_back(g_video);
        g_fileRetry = {};
        Fail(L"This video was moved or deleted. Choose another one.");
    } else if (!PlayerOpen(g_video))
        Fail(blood_fx::IsPath(g_video)
                 ? L"blood_fx.dll could not be loaded. Rebuild with Blood installed."
                 : L"This video can't be opened. Choose another one.");
}

// Reopen only files that were missing. Unsupported videos must not retry forever.
static void OnProbe(const FileProbe& probe) {
    g_probing = false;
    bool found = false, reopen = false;
    for (size_t i = 0; i < probe.paths.size(); ++i) {
        auto& path = probe.paths[i];
        if (!SamePath(path, g_video) && std::none_of(g_displays.begin(), g_displays.end(),
            [&](auto& d) { return SamePath(d.path, path); })) continue;
        bool known = Contains(g_missing, path);
        if (probe.missing[i]) {
            if (known) continue;
            if (g_missing.empty()) g_fileRetry = {};
            g_missing.push_back(path);
        } else if (known) {
            std::erase_if(g_missing, [&](auto& p) { return SamePath(p, path); });
            found = true;
            reopen |= SamePath(path, g_video);
        }
    }
    if (!found) return;
    if (g_missing.empty() && !g_primaryError) g_error = nullptr;
    if (reopen) OpenVideo();
    PlayerSyncDisplays();
    UpdatePause();
    PanelRefresh();
}

HWND GetMainWindow() { return g_main; }

AppState GetAppState() {
    return {PreviewPath(), g_library, g_status, !g_paused && g_playerReady && !g_error && !g_video.empty(), g_userPaused, g_batteryPause,
            g_coveredPause, StartupEnabled(), automation.hotkeys, g_screen > 1 && g_notice != Notice::Working ? Notice::None : g_notice, g_progress};
}

static void ApplyVideo(const std::wstring& path, size_t target, bool automatic) {
    bool first = g_video.empty();
    if (!target || first)
        WritePrivateProfileStringW(L"Displays", nullptr, nullptr, g_ini.c_str());
    for (size_t i = 0; i < g_displays.size(); ++i)
        if (!target || first || target == i + 1) g_displays[i].path = path;
    if (!automatic) g_userPaused = false;
    if (!g_primaryError) g_error = nullptr;
    if (target <= 1 || first) {
        g_video = path;
        OpenVideo();
    }
    PlayerSyncDisplays();
    UpdatePause();
    PanelRefresh();
    if (automatic) SaveCurrent();
    else SaveSettings();
}

static void Select(const std::wstring& path) {
    rotation.reset(g_library.size());
    ApplyVideo(path, g_screen, false);
}

bool PlaylistContains(size_t i) { return rotation.contains(i); }

void TogglePlaylistItem(size_t i) {
    if (i >= g_library.size()) return;
    if (rotation.contains(i)) std::erase(rotation.picks, i);
    else rotation.picks.push_back(i);
    rotation.reset(g_library.size());
    SavePlaylist();
    PanelRefresh();
}

static size_t RotationTarget() {
    if (rotationDisplay.empty()) return 0;
    for (size_t i = 0; i < g_displays.size(); ++i)
        if (g_displays[i].key == rotationDisplay) return i + 1;
    return SIZE_MAX;
}

static bool Advance(size_t target) {
    if (target > g_displays.size() || g_displays.empty()) return false;
    auto& current = g_displays[target ? target - 1 : 0].path;
    auto pos = std::find_if(g_library.begin(), g_library.end(), [&](auto& p) { return SamePath(current, p); });
    auto i = rotation.next(size_t(pos - g_library.begin()), g_library.size(), [](size_t index) {
        if (blood_fx::IsPath(g_library[index])) return true;
        DWORD attr = GetFileAttributesW(g_library[index].c_str());
        return attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE));
    });
    if (i == g_library.size()) return false;
    rotation.elapsed = 0;
    rotation.last = GetTickCount64();
    ApplyVideo(g_library[i], target, true);
    return true;
}

static bool SaveAutomation(Automation draft) {
    if (!draft.save(g_ini)) {
        MessageBoxW(PanelWindow(), L"Could not save automation settings.", kName, MB_ICONWARNING);
        return false;
    }
    automation = std::move(draft);
    return true;
}

static void EditAutomation() {
    if (!PanelWindow() || PanelBusy()) return;
    auto draft = automation;
    if (draft.edit(PanelWindow()) && SaveAutomation(std::move(draft))) UpdatePause();
}

static void ToggleHotkeys() {
    auto draft = automation;
    draft.hotkeys = !draft.hotkeys;
    if (!SetShortcuts(g_main, draft.hotkeys))
        MessageBoxW(PanelWindow(), L"Another app may be using these shortcuts. Global hotkeys remain off.", kName, MB_ICONWARNING);
    else if (!SaveAutomation(std::move(draft))) SetShortcuts(g_main, automation.hotkeys);
}

std::wstring ScheduleLabel(size_t i) {
    std::wstring label;
    int more = 0;
    for (auto [minute, index] : automation.daily) {
        if (index != i) continue;
        if (label.empty()) label = L"Daily at " + Clock(minute);
        else ++more;
    }
    if (more) label += L" (+" + std::to_wstring(more) + L")";
    return label.empty() ? L"Schedule daily" : label;
}

// Every hour is offered. Other times from existing settings stay listed.
void ScheduleMenu(size_t i, POINT point) {
    if (i >= g_library.size()) return;
    auto path = g_library[i];
    std::map<int, std::wstring> times;
    for (int hour = 0; hour < 24; ++hour) times[hour * 60] = Clock(hour * 60);
    for (auto [minute, index] : automation.daily) times[minute] = Clock(minute) + L"   " + g_titles[index];
    std::vector<MenuItem> items;
    for (auto& [minute, text] : times) {
        auto slot = automation.daily.find(minute);
        bool mine = slot != automation.daily.end() && slot->second == i;
        items.push_back({minute + 1, mine ? L"\xE73E" : L"", text.c_str()});
    }
    int choice = PopupAt(point, L"Show daily on all displays", items);
    if (!choice || !PanelWindow() || i >= g_library.size() || g_library[i] != path) return;
    auto draft = automation;
    auto [slot, added] = draft.daily.try_emplace(choice - 1, i);
    if (!added && slot->second == i) draft.daily.erase(slot);
    else slot->second = i;
    draft.resetSchedule();
    SaveAutomation(std::move(draft));
}

static void RunSchedule() {
    if (automation.daily.empty() || g_paused || g_displays.empty()) return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    static Backoff retry;
    static uint64_t previous = UINT64_MAX;
    uint64_t slot;
    auto index = automation.due(now, slot);
    if (index >= g_library.size()) return;
    if (previous != slot) {
        previous = slot;
        retry = {};
    }
    if (!retry.due(GetTickCount64())) return;
    const auto& path = g_library[index];
    if (!blood_fx::IsPath(path)) {
        DWORD attr = GetFileAttributesW(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE))) return;
    }
    retry = {};
    automation.markApplied(slot);
    rotation.reset(g_library.size());
    if (std::any_of(g_displays.begin(), g_displays.end(), [&](auto& d) { return !SamePath(path, d.path); }))
        ApplyVideo(path, 0, true);
}

void PlaylistMenu(POINT point) {
    auto count = rotation.count(g_library.size());
    auto title = (rotation.picks.empty() ? L"Library (" : L"Playlist (") + std::to_wstring(count) + L")";
    auto interval = L"Every " + std::to_wstring(rotation.minutes) + (rotation.minutes == 1 ? L" minute" : L" minutes");
    auto target = RotationTarget();
    std::wstring toggle = !rotation.enabled ? L"Auto change" : !target ? L"Auto change: all displays" :
        target == SIZE_MAX ? L"Auto change: offline" : L"Auto change: " + g_displays[target - 1].name;
    std::vector<MenuItem> items{
        {1, L"\xE893", L"Next wallpaper"},
        {2, rotation.enabled ? L"\xE73E" : L"\xE823", toggle.c_str()},
        {3, rotation.shuffle ? L"\xE73E" : L"\xE8B1", L"Shuffle"},
        {4, L"\xE916", interval.c_str()}};
    if (!rotation.picks.empty()) items.push_back({5, L"\xE8FD", L"Use full library"});
    int choice = PopupAt(point, title, items);
    if (!choice || !PanelWindow()) return;
    if (choice == 1 || choice == 2) {
        if (choice == 2 && rotation.enabled) rotation.enabled = false;
        else if (count < 2) {
            MessageBoxW(PanelWindow(), L"Add at least two videos. Right-click a thumbnail to include it in a custom playlist.", L"Playlist", MB_OK);
            return;
        } else if (choice == 1) {
            if (!Advance(rotation.enabled ? RotationTarget() : g_screen))
                MessageBoxW(PanelWindow(), L"No other video is available on this display.", L"Playlist", MB_OK);
            return;
        } else {
            rotationDisplay = g_screen ? g_displays[g_screen - 1].key : L"";
            rotation.enabled = true;
        }
    } else if (choice == 3) rotation.shuffle = !rotation.shuffle;
    else if (choice == 4) {
        std::vector<std::wstring> labels;
        for (int m : Playlist::intervals) labels.push_back(std::to_wstring(m) + (m == 1 ? L" minute" : L" minutes"));
        items.clear();
        for (size_t i = 0; i < labels.size(); ++i)
            items.push_back({Playlist::intervals[i], Playlist::intervals[i] == rotation.minutes ? L"\xE73E" : L"", labels[i].c_str()});
        int minutes = PopupAt(point, L"Change every", items);
        if (!minutes) return;
        rotation.minutes = minutes;
    } else if (choice == 5) rotation.picks.clear();
    rotation.reset(g_library.size());
    rotation.last = GetTickCount64();
    SavePlaylist();
    PanelRefresh();
}

std::wstring DisplayLabel(int id) {
    if (id == ID_PLAYLIST) {
        if (!rotation.enabled) return L"Playlist";
        if (RotationTarget() == SIZE_MAX) return L"Offline";
        if (g_paused && !g_covered) return L"Paused";
        auto left = (uint64_t(rotation.minutes) * 60000 - rotation.elapsed + 999) / 1000;
        if (!left) return L"Next ready";
        wchar_t time[12];
        swprintf_s(time, L"%u:%02u", unsigned(left / 60), unsigned(left % 60));
        return std::wstring(rotation.shuffle ? L"Mix " : L"Auto ") + time;
    }
    if (id == ID_DISPLAY) return g_screen ? g_displays[g_screen - 1].name : L"All displays";
    if (id == ID_FIT) return modes[int(g_fit)];
    return g_fps ? std::to_wstring(g_fps) + L" FPS" : L"Original FPS";
}

void DisplayMenu(int id, POINT point) {
    std::vector<std::wstring> names, keys;
    const wchar_t* title = L"Apply wallpaper to";
    if (id == ID_DISPLAY) {
        names.emplace_back(L"All displays");
        for (auto& d : g_displays) {
            names.push_back(d.name + (keys.empty() ? L" (primary)" : L""));
            keys.push_back(d.key);
        }
    } else if (id == ID_FIT) {
        title = L"Wallpaper fit";
        names = {L"Fill (crop)", L"Fit (full video)", L"Stretch to screen", L"Center (actual size)"};
    } else {
        title = L"Frame limit";
        for (int fps : limits) names.push_back(fps ? std::to_wstring(fps) + L" FPS" : L"Original FPS");
    }
    std::vector<MenuItem> items;
    for (size_t i = 0; i < names.size(); ++i) {
        bool active = id == ID_DISPLAY ? g_screen == i : id == ID_FIT ? int(g_fit) == int(i) : g_fps == limits[i];
        items.push_back({int(i + 1), active ? L"\xE73E" : L"", names[i].c_str()});
    }
    int pick = PopupAt(point, title, items) - 1;
    if (pick < 0 || size_t(pick) >= names.size()) return;
    if (id == ID_DISPLAY) {
        if (pick && (size_t(pick) > g_displays.size() || keys[pick - 1] != g_displays[pick - 1].key)) return;
        g_screen = pick;
    } else if (id == ID_FIT) {
        g_fit = Fit(pick);
    } else if (g_fps != limits[pick]) {
        bool recreate = !g_fps || !limits[pick];
        g_fps = limits[pick];
        if (recreate) {
            PlayerClose();
            OpenVideo();
        }
    }
    if (id == ID_FIT) PlayerLayout();
    else PlayerSyncDisplays();
    SaveSettings();
    PanelRefresh();
}

static void CheckSize();

void AddVideos(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    for (auto& p : paths) AddToLibrary(p);
    Select(paths[0]);
    CheckSize();
}

std::wstring TitleOf(const std::wstring& path) {
    for (size_t i = 0; i < g_library.size(); i++)
        if (SamePath(g_library[i], path)) return g_titles[i];
    return kName;
}

void RenameVideo(const std::wstring& path, const std::wstring& title) {
    size_t a = title.find_first_not_of(L" \t"), b = title.find_last_not_of(L" \t");
    if (a == std::wstring::npos) return;
    for (size_t i = 0; i < g_library.size(); i++)
        if (SamePath(g_library[i], path)) g_titles[i] = title.substr(a, b - a + 1);
    SaveSettings();
    PanelRefresh();
}

static void RemoveVideo(size_t i) {
    if (i >= g_library.size()) return;
    bool current = SamePath(g_library[i], g_video);
    g_library.erase(g_library.begin() + i);
    rotation.remove(i, g_library.size());
    if (!automation.daily.empty()) {
        automation.remove(i);
        automation.save(g_ini);
    }
    SavePlaylist();
    g_titles.erase(g_titles.begin() + i);
    for (auto& d : g_displays)
        if (std::find(g_library.begin(), g_library.end(), d.path) == g_library.end())
            d.path = g_library.empty() ? L"" : g_library[std::min(i, g_library.size() - 1)];
    if (current) {
        g_video = g_library.empty() ? L"" : g_library[std::min(i, g_library.size() - 1)];
        OpenVideo();
    }
    PlayerSyncDisplays();
    SaveSettings();
    UpdatePause();
    PanelRefresh();
}

void PreloadLocalVideo(const std::wstring& file) {
    if (!g_video.empty() || file.size() < 4 || file[1] != L':' || file[2] != L'\\') return;
    wchar_t root[]{file[0], L':', L'\\', 0};
    if (GetDriveTypeW(root) != DRIVE_FIXED) return;
    DWORD flags = GetFileAttributesW(file.c_str());
    if (!(flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_REPARSE_POINT)))
        PlayerPreload(file);
}

static const COMDLG_FILTERSPEC kVideoFilters[] = {
    {L"Videos", L"*.mp4;*.m4v;*.mov;*.wmv;*.mkv;*.webm;*.avi"}, {L"All files", L"*.*"}
};

static std::wstring ShellPath(IShellItem* item) {
    PWSTR name = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) return {};
    std::wstring path(name);
    CoTaskMemFree(name);
    return path;
}

class PickerEvents final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IFileDialogEvents> {
public:
    STDMETHODIMP OnSelectionChange(IFileDialog* dialog) override {
        Microsoft::WRL::ComPtr<IShellItem> item;
        if (SUCCEEDED(dialog->GetCurrentSelection(&item))) {
            auto path = ShellPath(item.Get());
            if (PathMatchSpecW(path.c_str(), kVideoFilters[0].pszSpec)) {
                PreloadLocalVideo(path);
                return S_OK;
            }
        }
        PlayerCancelPreload();
        return S_OK;
    }
    STDMETHODIMP OnFolderChange(IFileDialog*) override { PlayerCancelPreload(); return S_OK; }
    STDMETHODIMP OnFolderChanging(IFileDialog*, IShellItem*) override { return S_OK; }
    STDMETHODIMP OnFileOk(IFileDialog*) override { return S_OK; }
    STDMETHODIMP OnTypeChange(IFileDialog*) override { return S_OK; }
    STDMETHODIMP OnShareViolation(IFileDialog*, IShellItem*, FDE_SHAREVIOLATION_RESPONSE* result) override {
        *result = FDESVR_DEFAULT;
        return S_OK;
    }
    STDMETHODIMP OnOverwrite(IFileDialog*, IShellItem*, FDE_OVERWRITE_RESPONSE* result) override {
        *result = FDEOR_DEFAULT;
        return S_OK;
    }
};

static void PickVideos() {
    if (g_picking) return;
    using namespace Microsoft::WRL;
    ComPtr<IFileOpenDialog> dialog;
    FILEOPENDIALOGOPTIONS options{};
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT | FOS_NOCHANGEDIR)) ||
        FAILED(dialog->SetFileTypes(ARRAYSIZE(kVideoFilters), kVideoFilters))) {
        MessageBoxW(PanelWindow(), L"Cannot open the file picker. You can drag videos here instead.", kName, MB_ICONWARNING);
        return;
    }
    g_picking = true;
    dialog->SetTitle(L"Add videos");
    auto events = Make<PickerEvents>();
    DWORD cookie = 0;
    bool advised = g_video.empty() && events && SUCCEEDED(dialog->Advise(events.Get(), &cookie));
    HRESULT hr = dialog->Show(PanelWindow() ? PanelWindow() : g_main);
    if (advised) dialog->Unadvise(cookie);
    ComPtr<IShellItemArray> items;
    DWORD count = 0;
    if (SUCCEEDED(hr) && SUCCEEDED(dialog->GetResults(&items)) && SUCCEEDED(items->GetCount(&count))) {
        std::vector<std::wstring> files;
        for (DWORD i = 0; i < count; ++i) {
            ComPtr<IShellItem> item;
            if (FAILED(items->GetItemAt(i, &item))) continue;
            auto path = ShellPath(item.Get());
            if (!path.empty()) files.push_back(std::move(path));
        }
        AddVideos(files);
    }
    PlayerCancelPreload();
    g_picking = false;
}

static SIZE FitSize(SIZE v) {
    double s = 0;
    for (auto& m : GetMonitors())
        s = std::max({s, double(m.right - m.left) / v.cx, double(m.bottom - m.top) / v.cy});
    return {LONG(v.cx * s + 1) & ~1L, LONG(v.cy * s + 1) & ~1L};
}

static void CheckSize() {
    SIZE v = PlayerVideoSize();
    if (!v.cx || g_notice == Notice::Working) return;
    SIZE f = FitSize(v);
    Notice n = v.cx > f.cx * 1.2 ? Notice::Oversize : Notice::None;
    if (n != g_notice) g_notice = n, PanelRefresh();
}

static void Optimize() {
    SIZE v = PlayerVideoSize();
    if (!v.cx || g_notice == Notice::Working) return;
    SIZE f = FitSize(v);
    std::wstring dir = g_ini.substr(0, g_ini.find_last_of(L'\\') + 1) + L"Library";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring name = g_video.substr(g_video.find_last_of(L'\\') + 1);
    name = name.substr(0, name.find_last_of(L'.'));
    std::wstring base = dir + L"\\" + name + L" (" + std::to_wstring(f.cy) + L"p)";
    g_optDst = base + L".mp4";
    for (int i = 2; GetFileAttributesW(g_optDst.c_str()) != INVALID_FILE_ATTRIBUTES; i++)
        g_optDst = base + L" " + std::to_wstring(i) + L".mp4";
    g_optSrc = g_video;
    g_notice = Notice::Working;
    g_progress = 0;
    OptimizeStart(g_optSrc, g_optDst, f.cx, f.cy, g_main);
    PanelRefresh();
}

static void OnOptimize(WPARAM w) {
    if (w == OPT_DONE) {
        g_notice = Notice::None;
        for (auto& p : g_library)
            if (SamePath(p, g_optSrc)) p = g_optDst;
        for (auto& d : g_displays)
            if (SamePath(d.path, g_optSrc)) d.path = g_optDst;
        if (SamePath(g_video, g_optSrc)) {
            g_video = g_optDst;
            OpenVideo();
        }
        PlayerSyncDisplays();
        SaveSettings();
        CheckSize();
    } else if (w == OPT_FAILED) {
        g_notice = Notice::Failed;
    } else {
        g_progress = int(w);
    }
    PanelRefresh();
}

static void ShowMenu() {
    POINT p;
    GetCursorPos(&p);
    std::vector<MenuItem> items{{ID_OPEN, L"\xE8B9", L"Open Nocturne"}, {ID_ADD, L"\xE710", L"Add video"}, {ID_BLOOD_FX, L"\xE945", L"Add Blood FX"}};
    if (!g_video.empty()) items.push_back({ID_PAUSE, g_userPaused ? L"\xE768" : L"\xE769", g_userPaused ? L"Play" : L"Pause"});
    items.push_back({0, nullptr, nullptr});
    items.push_back({ID_EXIT, L"\xE7E8", L"Quit"});
    if (int id = PopupAt(p, g_video.empty() ? kName : TitleOf(g_video), items)) PostMessageW(g_main, WM_COMMAND, id, 0);
}

static void EnsureWallpaper() {
    // Explorer destroys its child windows on restart.
    if (!IsWindow(g_wall)) {
        g_wall = CreateWallpaperWindow(g_inst);
        if (g_wall) PlayerAttach(g_wall);
    } else {
        FitWallpaperWindow(g_wall);
    }
    if (g_playerReady) {
        if (!PlayerDeviceLost()) return;
        g_playerReady = false;
        g_playerRetry = {};
        PlayerShutdown();
    }
    if (!g_playerRetry.due(GetTickCount64()) || !PlayerInit(g_main)) return;
    g_playerReady = true;
    PlayerAttach(g_wall);
    OpenVideo();
    PlayerSyncDisplays();
    PanelRefresh();
}

static LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == g_taskbarCreated && msg) {
        AddTray();
        EnsureWallpaper();
        return 0;
    }
    if (msg == g_showMsg && msg) {
        PanelShow();
        return 0;
    }
    switch (msg) {
    case WM_HOTKEY:
        if (automation.hotkeys && !g_picking && !PanelBusy() && g_notice != Notice::Working) {
            if (w == ID_PAUSE) SendMessageW(h, WM_COMMAND, ID_PAUSE, 0);
            if (w == ID_NEXT) Advance(rotation.enabled ? RotationTarget() : g_screen);
        }
        return 0;
    case WM_TIMER: {
        if (w != kTimer) return 0;
        EnsureWallpaper();
        if (!g_probing && (g_probePending || (!g_missing.empty() && g_fileRetry.due(GetTickCount64())))) StartProbe();
        if (!g_picking && g_notice != Notice::Working) UpdateTick(g_ini, g_tray);
        UpdatePause();
        bool defer = g_covered || g_picking || g_notice == Notice::Working || PanelBusy();
        if (!defer) RunSchedule();
        if (rotation.enabled) {
            if (rotation.due(GetTickCount64(), g_paused && !g_covered, defer)) Advance(RotationTarget());
            RefreshCountdown();
        }
        return 0;
    }
    case WM_APP_FRAME:
        PlayerFrame();
        return 0;
    case WM_DISPLAYCHANGE: {
        auto before = g_video;
        RefreshDisplays();
        EnsureWallpaper();
        if (!SamePath(before, g_video)) OpenVideo();
        PlayerSyncDisplays();
        UpdatePause();
        PanelRefresh();
        return 0;
    }
    case WM_WTSSESSION_CHANGE:
        if (w == WTS_SESSION_LOCK) g_locked = true;
        if (w == WTS_SESSION_UNLOCK) g_locked = false;
        UpdatePause();
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_POWERSETTINGCHANGE) {
            auto* s = reinterpret_cast<POWERBROADCAST_SETTING*>(l);
            if (s->PowerSetting == GUID_CONSOLE_DISPLAY_STATE) g_displayOff = s->Data[0] == 0;
        }
        UpdatePause();
        return TRUE;
    case WM_APP_OPTIMIZE:
        OnOptimize(w);
        return 0;
    case WM_APP_MEDIA:
        if (!PlayerOnEvent(w, l) && !PlayerDeviceLost()) {
            Fail(L"This video can't be played. Try an H.264 MP4.", l >= 0);
            StartProbe();
        } else CheckSize();
        return 0;
    case WM_APP_PROBE:
        OnProbe(*std::unique_ptr<FileProbe>(reinterpret_cast<FileProbe*>(l)));
        return 0;
    case WM_APP_TRAY:
        if (l == WM_LBUTTONUP) PanelShow();
        if (l == WM_RBUTTONUP) ShowMenu();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_OPEN: PanelShow(); break;
        case ID_ADD: PickVideos(); break;
        case ID_BLOOD_FX: AddVideos({L"blood://aurora", L"blood://synthwave", L"blood://plasma"}); break;
        case ID_OPTIMIZE: Optimize(); break;
        case ID_PAUSE: g_userPaused = !g_userPaused; UpdatePause(); PanelRefresh(); break;
        case ID_BATTERY: g_batteryPause = !g_batteryPause; SaveSettings(); UpdatePause(); PanelRefresh(); break;
        case ID_COVERED: g_coveredPause = !g_coveredPause; SaveSettings(); UpdatePause(); PanelRefresh(); break;
        case ID_HOTKEYS: ToggleHotkeys(); PanelRefresh(); break;
        case ID_AUTOMATION: EditAutomation(); break;
        case ID_AUTOUPDATE: ToggleUpdates(g_ini); break;
        case ID_UPDATE: CheckUpdate(); break;
        case ID_STARTUP: ToggleStartup(); PanelRefresh(); break;
        case ID_EXIT: DestroyWindow(h); break;
        default:
            if (LOWORD(w) >= ID_REMOVE) RemoveVideo(LOWORD(w) - ID_REMOVE);
            else if (LOWORD(w) >= ID_ITEM && size_t(LOWORD(w) - ID_ITEM) < g_library.size())
                Select(std::wstring(g_library[LOWORD(w) - ID_ITEM]));
        }
        return 0;
    case WM_DESTROY:
        if (automation.hotkeys) SetShortcuts(h, false);
        if (PanelWindow()) DestroyWindow(PanelWindow());
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    HANDLE once = CreateMutexW(nullptr, TRUE, L"Local\\Nocturne.SingleInstance");
    bool running = GetLastError() == ERROR_ALREADY_EXISTS;
    g_showMsg = RegisterWindowMessageW(L"Nocturne.Show");
    if (!once) return 1;
    if (running) {
        HWND other = FindWindowW(L"NocturneMain", nullptr);
        DWORD pid = 0;
        GetWindowThreadProcessId(other, &pid);
        AllowSetForegroundWindow(pid);
        if (other) PostMessageW(other, g_showMsg, 0, 0);
        return 0;
    }
    if (FAILED(OleInitialize(nullptr))) return 1;

    g_inst = inst;
    LoadSettings();
    InitUpdates(g_ini);
    SyncStartup();
    if (__argc < 2) ReplaceLatar();
    bool background = __argc > 1 && !wcscmp(__wargv[1], L"--background");
    bool updated = __argc == 2 && !wcsncmp(__wargv[1], L"--updated=", 10);
    if (__argc > 1 && !background && !updated) {
        std::wstring arg = __wargv[1];
        if (blood_fx::IsPath(arg)) {
            g_video = arg;
            WritePrivateProfileStringW(L"Displays", nullptr, nullptr, g_ini.c_str());
        } else {
            wchar_t full[32768];
            if (GetFullPathNameW(__wargv[1], 32768, full, nullptr)) {
                g_video = full;
                WritePrivateProfileStringW(L"Displays", nullptr, nullptr, g_ini.c_str());
            }
        }
    }

    if (!g_video.empty()) AddToLibrary(g_video);
    RefreshDisplays();
    SaveSettings();

    WNDCLASSW wc{};
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"NocturneMain";
    RegisterClassW(&wc);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, kName, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!g_main) return 1;

    if (!PlayerInit(g_main)) {
        MessageBoxW(nullptr, L"Nocturne needs Direct3D 11 and Media Foundation to run.", kName, MB_ICONERROR);
        return 1;
    }
    AddTray();
    if (automation.hotkeys && !SetShortcuts(g_main, true)) {
        automation.hotkeys = false;
        NOTIFYICONDATAW notice = g_tray;
        notice.uFlags = NIF_INFO;
        wcscpy_s(notice.szInfoTitle, kName);
        wcscpy_s(notice.szInfo, L"Global hotkeys are unavailable. Check for shortcut conflicts.");
        Shell_NotifyIconW(NIM_MODIFY, &notice);
    }
    WTSRegisterSessionNotification(g_main, NOTIFY_FOR_THIS_SESSION);
    HPOWERNOTIFY power = RegisterPowerSettingNotification(g_main, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    EnsureWallpaper();
    OpenVideo();
    PlayerSyncDisplays();
    UpdatePause();
    SetCoalescableTimer(g_main, kTimer, 1000, nullptr, 250);
    if (!background) PanelShow();
    if (updated && PanelWindow()) UpdateReady(__wargv[1] + 10);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (PanelWindow() && IsDialogMessageW(PanelWindow(), &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    UnregisterPowerSettingNotification(power);
    OptimizeCancel();
    PlayerShutdown();
    if (IsWindow(g_wall)) DestroyWindow(g_wall);
    RestoreDesktop();
    CloseHandle(once);
    FinishUpdate();
    OleUninitialize();
    return 0;
}
