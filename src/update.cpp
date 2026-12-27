#include "app.h"
#include "../obj/version.h"
#include <winhttp.h>
#include <wincrypt.h>
#include <shlobj.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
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
};

bool ReadRelease(const std::string& json, Release& release) {
    using namespace winrt::Windows::Data::Json;
    auto obj = JsonObject::Parse(winrt::to_hstring(json));
    std::wstring tag(obj.GetNamedString(L"tag_name"));
    Version current{}, remote{};
    if (obj.GetNamedBoolean(L"draft") || obj.GetNamedBoolean(L"prerelease") ||
        tag.empty() || tag.front() != L'v' || !ParseVersion(tag.substr(1), remote) ||
        !ParseVersion(L"" NOCTURNE_VERSION, current)) return false;
    if (remote <= current) return true;

    auto name = L"Nocturne-Setup-" + tag.substr(1) + L"-x64.exe";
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
        release = {tag, path, digest.substr(7), size_t(size)};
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
    bool download = false, manual = false, ok = false;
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

// Keep Windows attachment security checks enabled for downloaded installers.
bool Launch(const Job& job) {
    wchar_t temp[MAX_PATH]{}, id[40]{};
    GUID guid{};
    DWORD len = GetTempPathW(MAX_PATH, temp);
    if (!len || len >= MAX_PATH || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, 40)) return false;
    auto path = std::wstring(temp) + L"Nocturne-" + id + L".exe";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, job.data.data(), DWORD(job.data.size()), &written, nullptr) && written == job.data.size();
    CloseHandle(file);
    winrt::com_ptr<IAttachmentExecute> attachment;
    auto url = L"https://github.com" + job.release.path;
    if (ok && SUCCEEDED(CoCreateInstance(CLSID_AttachmentServices, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(attachment.put()))) && SUCCEEDED(attachment->SetLocalPath(path.c_str())) &&
        SUCCEEDED(attachment->SetSource(url.c_str())) && SUCCEEDED(attachment->Save()) &&
        INT_PTR(ShellExecuteW(PanelWindow(), L"open", path.c_str(), nullptr, temp, SW_SHOWNORMAL)) > 32) return true;
    DeleteFileW(path.c_str());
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
    auto now = time(nullptr);
    if (!pending) {
        if (automatic && now >= nextCheck) Start(false, false);
        return;
    }
    if (!pending->done) return;
    auto job = std::move(pending);
    auto owner = PanelWindow() ? PanelWindow() : GetMainWindow();
    if (job->download) {
        label = L"Download " + available.tag;
        if (!job->ok) {
            MessageBoxW(owner, L"Download or SHA-256 verification failed. No installer was started.", L"Nocturne", MB_ICONERROR);
        } else if (MessageBoxW(owner, (L"Install Nocturne " + available.tag +
            L" from GitHub Releases?\n\nSHA-256 verified. The installer is unsigned. Nocturne will close when setup opens.").c_str(),
            L"Nocturne update", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) == IDYES) {
            if (Launch(*job)) PostMessageW(GetMainWindow(), WM_COMMAND, ID_EXIT, 0);
            else MessageBoxW(owner, L"Setup was blocked or cancelled.", L"Nocturne", MB_ICONWARNING);
        }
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
    PanelRefresh();
}
