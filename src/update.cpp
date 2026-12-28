#include "app.h"
#include "../obj/version.h"
#include <winhttp.h>
#include <winver.h>
#pragma comment(lib, "version.lib")
#include <wincrypt.h>
#include <shlobj.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <thread>
#include <ctime>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "crypt32.lib")

namespace {
constexpr wchar_t kApi[] = L"/repos/gabgtps/Nocturne/releases/latest";
constexpr wchar_t kDownloads[] = L"/gabgtps/Nocturne/releases/download/";
constexpr size_t kMaxSize = 64 * 1024 * 1024;
using Version = std::array<unsigned, 3>;
using Bytes = std::vector<BYTE>;

bool ParseVersion(const std::wstring& text, Version& result) {
    size_t pos = 0;
    for (auto& component : result) {
        if (pos && (pos == text.size() || text[pos++] != L'.')) return false;
        size_t first = pos;
        component = 0;
        while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') {
            component = component * 10 + (text[pos++] - L'0');
            if (component > 65535) return false;
        }
        if (pos == first || (pos > first + 1 && text[first] == L'0')) return false;
    }
    return pos == text.size();
}

struct Release {
    std::wstring tag, path, digest;
    size_t size = 0;
    std::wstring notes;
};

std::wstring Notes(const std::wstring& body) {
    std::wstring notes;
    for (size_t i = 0; i < body.size() && notes.size() < 4096;) {
        auto end = body.find(L'\n', i);
        auto line = body.substr(i, end - i);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (!line.empty() && line.front() != L'#' && !line.starts_with(L"Download **") &&
            !line.starts_with(L"**Full Changelog**")) {
            if (!notes.empty()) notes += L"\r\n";
            notes += line.substr(0, 512);
        }
        if (end == std::wstring::npos) break;
        i = end + 1;
    }
    return notes.empty() ? L"See the full changelog on GitHub." : notes;
}

bool ReadRelease(const std::string& json, Release& release) {
    using namespace winrt::Windows::Data::Json;
    auto obj = JsonObject::Parse(winrt::to_hstring(json));
    std::wstring tag(obj.GetNamedString(L"tag_name"));
    Version current{}, remote{};
    if (obj.GetNamedBoolean(L"draft") || obj.GetNamedBoolean(L"prerelease") ||
        tag.empty() || tag.front() != L'v' || !ParseVersion(tag.substr(1), remote) ||
        !ParseVersion(L"" NOCTURNE_VERSION, current)) return false;
    if (remote <= current) return true;

    auto name = L"Nocturne-" + tag.substr(1) + L"-x64.exe";
    for (auto value : obj.GetNamedArray(L"assets")) {
        auto asset = value.GetObject();
        if (asset.GetNamedString(L"name") != name.c_str()) continue;
        auto path = kDownloads + tag + L"/" + name;
        auto size = asset.GetNamedNumber(L"size");
        std::wstring digest(asset.GetNamedString(L"digest"));
        if (asset.GetNamedString(L"browser_download_url") != (L"https://github.com" + path).c_str() ||
            size < 1 || size > kMaxSize || size_t(size) != size ||
            digest.size() != 71 || digest.compare(0, 7, L"sha256:") ||
            digest.find_first_not_of(L"0123456789abcdef", 7) != std::wstring::npos) return false;
        release = {tag, path, digest.substr(7), size_t(size), Notes(std::wstring(obj.GetNamedString(L"body", L"")))};
        return true;
    }
    return false;
}

bool Fetch(const wchar_t* host, const wchar_t* path, size_t limit, Bytes& data) {
    using Http = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    Http session(WinHttpOpen(L"Nocturne/" NOCTURNE_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        nullptr, nullptr, 0), WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 10000, 15000)) return false;
    Http connection(WinHttpConnect(session.get(), host, INTERNET_DEFAULT_HTTPS_PORT, 0), WinHttpCloseHandle);
    if (!connection) return false;
    Http request(WinHttpOpenRequest(connection.get(), L"GET", path, nullptr, nullptr, nullptr,
        WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH), WinHttpCloseHandle);
    if (!request) return false;
    auto h = request.get();
    DWORD disabled = WINHTTP_DISABLE_COOKIES, status = 0, length = sizeof(status);
    if (!WinHttpSetOption(h, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSendRequest(h, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(h, nullptr) ||
        !WinHttpQueryHeaders(h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &length, nullptr) ||
        status != 200) return false;
    BYTE chunk[32768];
    DWORD count;
    while (WinHttpReadData(h, chunk, sizeof(chunk), &count)) {
        if (!count) return !data.empty();
        if (count > limit - data.size()) return false;
        data.insert(data.end(), chunk, chunk + count);
    }
    return false;
}

bool Verified(const Bytes& data, const Release& release) {
    BYTE hash[32];
    DWORD length = sizeof(hash);
    if (data.size() != release.size || !CryptHashCertificate2(L"SHA256", 0, nullptr,
        data.data(), DWORD(data.size()), hash, &length) || length != sizeof(hash)) return false;
    std::wstring hex;
    for (BYTE b : hash) {
        hex += L"0123456789abcdef"[b >> 4];
        hex += L"0123456789abcdef"[b & 15];
    }
    return hex == release.digest;
}

struct Job {
    Release release;
    Bytes data;
    bool download = false, manual = false, staging = false, ok = false;
    std::wstring app, stage, id, ini;
    std::atomic<bool> done{false};
};

std::shared_ptr<Job> pending;
Release available;
std::wstring label = L"Check for updates";
time_t nextCheck = 0;
bool automatic = true;

void Run(std::shared_ptr<Job> job) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try {
        if (job->download) {
            auto& r = job->release;
            job->ok = Fetch(L"github.com", r.path.c_str(), r.size, job->data) && Verified(job->data, r);
        } else {
            Bytes data;
            job->ok = SUCCEEDED(hr) && Fetch(L"api.github.com", kApi, 1024 * 1024, data) &&
                      ReadRelease(std::string(data.begin(), data.end()), job->release);
        }
    } catch (const winrt::hresult_error&) {
        job->ok = false;
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    job->done = true;
}

struct Prompt {
    const Release& release;
    HBRUSH background;
    int drag = 0, wheel = 0;
};

static LRESULT CALLBACK NotesScroll(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    auto& state = *reinterpret_cast<Prompt*>(data);
    HWND edit = GetDlgItem(GetParent(h), 204), bar = GetDlgItem(GetParent(h), 208);
    if (msg == WM_MOUSEWHEEL) {
        state.wheel += GET_WHEEL_DELTA_WPARAM(w);
        int steps = state.wheel / WHEEL_DELTA;
        state.wheel %= WHEEL_DELTA;
        if (steps) SendMessageW(edit, EM_LINESCROLL, 0, -3 * steps);
        return 0;
    }
    if (h == edit) {
        LRESULT result = DefSubclassProc(h, msg, w, l);
        if (msg == WM_PAINT || msg == EM_LINESCROLL) InvalidateRect(bar, nullptr, FALSE);
        return result;
    }
    if (msg == WM_ERASEBKGND) return 1;
    if (msg != WM_PAINT && msg != WM_LBUTTONDOWN && msg != WM_LBUTTONUP && msg != WM_MOUSEMOVE)
        return DefSubclassProc(h, msg, w, l);
    if (msg == WM_LBUTTONUP) {
        if (GetCapture() == h) ReleaseCapture();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    if (msg == WM_MOUSEMOVE && GetCapture() != h) return 0;
    RECT area{}, rc{};
    GetClientRect(h, &rc);
    SendMessageW(edit, EM_GETRECT, 0, LPARAM(&area));
    HDC dc = GetDC(edit);
    auto old = SelectObject(dc, HFONT(SendMessageW(edit, WM_GETFONT, 0, 0)));
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(edit, dc);
    int lines = int(SendMessageW(edit, EM_GETLINECOUNT, 0, 0));
    int page = std::max(1L, (area.bottom - area.top) / std::max(1L, tm.tmHeight));
    int first = int(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    int range = std::max(1, lines - page);
    int thumb = std::max(int(rc.right), MulDiv(rc.bottom, page, lines));
    int travel = std::max(1, int(rc.bottom) - thumb);
    int top = MulDiv(first, travel, range);
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        auto paint = BeginPaint(h, &ps);
        FillRect(paint, &rc, state.background);
        if (lines > page) {
            int width = MulDiv(4, GetDpiForWindow(h), 96);
            int x = (rc.right - width) / 2;
            SelectObject(paint, GetStockObject(NULL_PEN));
            SelectObject(paint, GetStockObject(DC_BRUSH));
            SetDCBrushColor(paint, GetCapture() == h ? RGB(248,193,143) : RGB(100,116,138));
            RoundRect(paint, x, top, x + width, top + thumb, width, width);
        }
        EndPaint(h, &ps);
    } else if (lines > page) {
        int y = short(HIWORD(l));
        if (msg == WM_LBUTTONDOWN) {
            SetFocus(edit);
            SetCapture(h);
            state.drag = y >= top && y < top + thumb ? y - top : thumb / 2;
        }
        int target = MulDiv(std::clamp(y - state.drag, 0, travel), range, travel);
        SendMessageW(edit, EM_LINESCROLL, 0, target - first);
    }
    return 0;
}

INT_PTR CALLBACK UpdateDialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    auto state = reinterpret_cast<Prompt*>(GetWindowLongPtrW(h, DWLP_USER));
    constexpr COLORREF night = RGB(18,25,37), lamp = RGB(248,193,143), text = RGB(247,245,241);
    switch (msg) {
    case WM_INITDIALOG: {
        state = reinterpret_cast<Prompt*>(l);
        SetWindowLongPtrW(h, DWLP_USER, l);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(h, 20, &dark, sizeof(dark));
        const auto& r = state->release;
        SetDlgItemTextW(h, 201, (L"Nocturne " + r.tag).c_str());
        wchar_t detail[128];
        swprintf_s(detail, L"Current v" NOCTURNE_VERSION "    /    %.1f MB    /    Windows x64", r.size / 1000000.0);
        SetDlgItemTextW(h, 202, detail);
        SetDlgItemTextW(h, 204, r.notes.c_str());
        for (int id : {204, 208}) SetWindowSubclass(GetDlgItem(h, id), NotesScroll, 1, DWORD_PTR(state));
        ShowWindow(GetDlgItem(h, 208), SW_SHOWNA);
        SetDlgItemTextW(h, 206, L"Windows may ask for confirmation. Nocturne will reopen and restore the previous version if startup fails.");
        SendMessageW(h, DM_SETDEFID, IDCANCEL, 0);
        SetFocus(GetDlgItem(h, IDCANCEL));
        return FALSE;
    }
    case WM_CTLCOLORDLG:
        return state ? INT_PTR(state->background) : FALSE;
    case WM_CTLCOLORSTATIC: {
        if (!state) return FALSE;
        auto dc = HDC(w);
        int id = GetDlgCtrlID(HWND(l));
        SetBkColor(dc, night);
        SetTextColor(dc, id == 201 || id == 205 ? lamp : id == 202 || id == 206 ? RGB(190,202,221) : text);
        return INT_PTR(state->background);
    }
    case WM_DRAWITEM: {
        auto d = reinterpret_cast<DRAWITEMSTRUCT*>(l);
        bool install = d->CtlID == IDOK;
        SetDCBrushColor(d->hDC, install ? lamp : RGB(49,62,84));
        FillRect(d->hDC, &d->rcItem, HBRUSH(GetStockObject(DC_BRUSH)));
        SetBkMode(d->hDC, TRANSPARENT);
        SetTextColor(d->hDC, install ? night : text);
        wchar_t caption[64]{};
        GetWindowTextW(d->hwndItem, caption, 64);
        DrawTextW(d->hDC, caption, -1, &d->rcItem, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        if (d->itemState & ODS_FOCUS) DrawFocusRect(d->hDC, &d->rcItem);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == 207) {
            auto url = L"https://github.com/gabgtps/Nocturne/releases/tag/" + state->release.tag;
            ShellExecuteW(h, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        }
        if (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL) {
            EndDialog(h, LOWORD(w));
            return TRUE;
        }
    }
    return FALSE;
}

struct Replacement {
    std::wstring app, stage, backup, id;
    std::shared_ptr<Job> job;
};
Replacement replacement;
std::wstring oldBinary;
ULONGLONG cleanupAt;

bool ExpectedVersion(const std::wstring& path, const Release& release) {
    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size || size > 1024 * 1024) return false;
    Bytes info(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, info.data())) return false;
    wchar_t* value = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\ProductName",
                        reinterpret_cast<void**>(&value), &length) || !length || wcscmp(value, L"Nocturne")) return false;
    return VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\ProductVersion",
                          reinterpret_cast<void**>(&value), &length) && length && release.tag.substr(1) == value;
}

bool Matches(HANDLE file, const Bytes& bytes) {
    BYTE chunk[32768];
    size_t pos = 0;
    DWORD count;
    while (ReadFile(file, chunk, sizeof(chunk), &count, nullptr)) {
        if (!count) return pos == bytes.size();
        if (count > bytes.size() - pos || memcmp(bytes.data() + pos, chunk, count)) return false;
        pos += count;
    }
    return false;
}

// Runs on a worker because saving the attachment can wait for an antivirus scan.
bool Stage(const std::shared_ptr<Job>& job) {
    wchar_t exe[MAX_PATH]{}, id[40]{};
    GUID guid{};
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) return false;
    std::wstring app(exe);
    auto dir = app.substr(0, app.find_last_of(L'\\') + 1);
    if (_wcsicmp((dir + L"Nocturne.exe").c_str(), exe)) return false;
    auto path = dir + L"Nocturne-" + id + L".exe";
    winrt::handle file{CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.get() == INVALID_HANDLE_VALUE) { file.detach(); return false; }
    // Remember only our GUID so an interrupted scan can be cleaned up on the next launch.
    if (!WritePrivateProfileStringW(L"Updates", L"StagedId", id, job->ini.c_str())) {
        file.close();
        DeleteFileW(path.c_str());
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(file.get(), job->data.data(), DWORD(job->data.size()), &written, nullptr)
           && written == job->data.size() && FlushFileBuffers(file.get());
    file.close();
    winrt::com_ptr<IAttachmentExecute> attachment;
    auto url = L"https://github.com" + job->release.path;
    if (ok && SUCCEEDED(CoCreateInstance(CLSID_AttachmentServices, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(attachment.put()))) && SUCCEEDED(attachment->SetLocalPath(path.c_str())) &&
        SUCCEEDED(attachment->SetSource(url.c_str())) && SUCCEEDED(attachment->Save()) &&
        ExpectedVersion(path, job->release)) {
        job->app = app;
        job->stage = path;
        job->id = id;
        return true;
    }
    DeleteFileW(path.c_str());
    return false;
}

void RunStage(std::shared_ptr<Job> job) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    job->ok = SUCCEEDED(hr) && Stage(job);
    if (SUCCEEDED(hr)) CoUninitialize();
    job->done = true;
}

bool RestartChecked(const Replacement& r, HANDLE ready) {
    winrt::handle file{CreateFileW(r.app.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.get() == INVALID_HANDLE_VALUE) { file.detach(); return false; }
    if (!Matches(file.get(), r.job->data)) return false;
    auto args = L"--updated=" + r.id;
    SHELLEXECUTEINFOW launch{sizeof(launch)};
    launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    launch.lpVerb = L"open";
    launch.lpFile = r.app.c_str();
    launch.lpParameters = args.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&launch) || !launch.hProcess) return false;
    winrt::handle child{launch.hProcess};
    file.close();
    HANDLE signals[]{child.get(), ready};
    auto result = WaitForMultipleObjects(2, signals, FALSE, 30000);
    if (result == WAIT_OBJECT_0 + 1 && WaitForSingleObject(child.get(), 3000) == WAIT_TIMEOUT) return true;
    if (WaitForSingleObject(child.get(), 0) == WAIT_TIMEOUT) {
        TerminateProcess(child.get(), ERROR_TIMEOUT);
        WaitForSingleObject(child.get(), 5000);
    }
    return false;
}

void Start(bool manual, bool download) {
    auto job = std::make_shared<Job>();
    job->manual = manual;
    job->download = download;
    if (download) job->release = available;
    try {
        std::thread(Run, job).detach();
        pending = job;
        label = download ? L"Downloading..." : L"Checking...";
    } catch (const std::system_error&) {
        label = L"Retry update";
        nextCheck = time(nullptr) + 3600;
    }
    PanelRefresh();
}
} // namespace

bool AutoUpdates() { return automatic; }
const wchar_t* UpdateLabel() { return label.c_str(); }

void InitUpdates(const std::wstring& ini) {
    wchar_t id[40]{};
    GUID guid{};
    if (GetPrivateProfileStringW(L"Updates", L"StagedId", L"", id, ARRAYSIZE(id), ini.c_str()) == 38 &&
        SUCCEEDED(CLSIDFromString(id, &guid))) {
        auto dir = ini.substr(0, ini.find_last_of(L'\\') + 1);
        auto path = dir + L"Nocturne-" + id + L".exe";
        if (DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND)
            WritePrivateProfileStringW(L"Updates", L"StagedId", nullptr, ini.c_str());
    }
    automatic = GetPrivateProfileIntW(L"Updates", L"Automatic", 1, ini.c_str()) != 0;
    auto last = GetPrivateProfileIntW(L"Updates", L"LastCheck", 0, ini.c_str());
    auto now = time(nullptr);
    nextCheck = last <= now && now - last < 86400 ? time_t(last) + 86400 : now + 15;
}

void ToggleUpdates(const std::wstring& ini) {
    automatic = !automatic;
    WritePrivateProfileStringW(L"Updates", L"Automatic", automatic ? L"1" : L"0", ini.c_str());
    PanelRefresh();
}

void CheckUpdate() {
    if (!pending) Start(true, !available.tag.empty());
}

void UpdateTick(const std::wstring& ini, NOTIFYICONDATAW tray) {
    if (!oldBinary.empty() && GetTickCount64() >= cleanupAt) {
        if (DeleteFileW(oldBinary.c_str()) || GetLastError() != ERROR_SHARING_VIOLATION) oldBinary.clear();
        else cleanupAt = GetTickCount64() + 30000;
    }
    auto now = time(nullptr);
    if (!pending) {
        if (automatic && now >= nextCheck) Start(false, false);
        return;
    }
    if (!pending->done) return;
    auto job = pending;
    job->done = false; // Modal dialogs pump WM_TIMER. Keep this job reserved until they close.
    auto owner = PanelWindow() ? PanelWindow() : GetMainWindow();
    if (job->staging) {
        if (job->ok) {
            replacement = {job->app, job->stage, job->app + L"." + job->id + L".previous", job->id, job};
            PostMessageW(GetMainWindow(), WM_COMMAND, ID_EXIT, 0);
        } else {
            MessageBoxW(owner, L"Could not verify or save the update. Keep the name Nocturne.exe in a writable folder.", L"Nocturne", MB_ICONWARNING);
        }
        label = L"Download " + available.tag;
    } else if (job->download) {
        label = L"Download " + available.tag;
        if (!job->ok) {
            MessageBoxW(owner, L"Download or SHA-256 verification failed. No files were replaced.", L"Nocturne", MB_ICONERROR);
        } else {
            label = L"Download verified";
            PanelRefresh();
            Prompt prompt{job->release, CreateSolidBrush(RGB(18,25,37))};
            auto choice = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), owner, UpdateDialog, LPARAM(&prompt));
            DeleteObject(prompt.background);
            if (choice == IDOK) {
                try {
                    job->ini = ini;
                    job->staging = true;
                    std::thread(RunStage, job).detach();
                    label = L"Preparing update...";
                    PanelRefresh();
                    return;
                } catch (const std::system_error&) {
                    MessageBoxW(owner, L"Could not prepare the update. Try again.", L"Nocturne", MB_ICONWARNING);
                }
            } else if (choice == -1) MessageBoxW(owner, L"Unable to open the update dialog.", L"Nocturne", MB_ICONERROR);
        }
        label = L"Download " + available.tag;
    } else if (!job->ok) {
        nextCheck = now + 3600;
        label = available.tag.empty() ? L"Check failed - retry" : L"Download " + available.tag;
    } else {
        nextCheck = now + 86400;
        WritePrivateProfileStringW(L"Updates", L"LastCheck", std::to_wstring(now).c_str(), ini.c_str());
        available = job->release;
        label = available.tag.empty() ? L"Up to date - check again" : L"Download " + available.tag;
        if (!available.tag.empty() && (automatic || job->manual)) {
            tray.uFlags = NIF_INFO;
            tray.dwInfoFlags = NIIF_INFO;
            wcscpy_s(tray.szInfoTitle, L"Nocturne update available");
            swprintf_s(tray.szInfo, L"Open Settings to download Nocturne %s.", available.tag.c_str());
            Shell_NotifyIconW(NIM_MODIFY, &tray);
        }
    }
    pending.reset();
    PanelRefresh();
}

void UpdateReady(const wchar_t* argument) {
    GUID guid{};
    if (wcslen(argument) != 38 || FAILED(CLSIDFromString(argument, &guid))) return;
    auto name = std::wstring(L"Local\\Nocturne.Ready.") + argument;
    winrt::handle event{OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())};
    if (event && SetEvent(event.get())) {
        wchar_t path[MAX_PATH]{};
        DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (n && n < MAX_PATH) oldBinary = std::wstring(path) + L"." + argument + L".previous";
        cleanupAt = GetTickCount64() + 6000;
    }
}

// The previous process remains alive only during the startup check.
void FinishUpdate() {
    const auto& r = replacement;
    if (!r.job) {
        // A detached worker may still be waiting for antivirus. Never wait on it here.
        if (pending && pending->staging && pending->done && pending->ok)
            DeleteFileW(pending->stage.c_str());
        return;
    }
    auto name = L"Local\\Nocturne.Ready." + r.id;
    winrt::handle event{CreateEventW(nullptr, TRUE, FALSE, name.c_str())};
    bool moved = event && GetLastError() != ERROR_ALREADY_EXISTS &&
        MoveFileExW(r.app.c_str(), r.backup.c_str(), MOVEFILE_WRITE_THROUGH);
    if (moved) {
        bool installed = MoveFileExW(r.stage.c_str(), r.app.c_str(), MOVEFILE_WRITE_THROUGH);
        if (installed && RestartChecked(r, event.get())) return;
        if (!MoveFileExW(r.backup.c_str(), r.app.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            MessageBoxW(nullptr, (L"Restore failed. Your previous executable is at:\n" + r.backup).c_str(), L"Nocturne", MB_ICONERROR);
            return;
        }
    }
    DeleteFileW(r.stage.c_str());
    ShellExecuteW(nullptr, L"open", r.app.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    MessageBoxW(nullptr, L"Update cancelled or failed. The previous version has been kept.", L"Nocturne", MB_ICONWARNING);
}
