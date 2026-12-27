#pragma once
#define UNICODE
#define _UNICODE
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <string>
#include <vector>

constexpr UINT WM_APP_FRAME = WM_APP + 4;
constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_MEDIA = WM_APP + 2;     // wParam: event, lParam: generasi pemutar
constexpr UINT WM_APP_OPTIMIZE = WM_APP + 3;  // wParam: persen, OPT_DONE, atau OPT_FAILED
enum { OPT_DONE = 1000, OPT_FAILED };

enum { ID_OPEN = 101, ID_ADD, ID_PAUSE, ID_BATTERY, ID_COVERED, ID_STARTUP, ID_EXIT, ID_OPTIMIZE, ID_AUTOUPDATE, ID_UPDATE, ID_DISPLAY, ID_FIT, ID_FPS, ID_PLAYLIST };
enum { ID_ITEM = 1000, ID_REMOVE = 5000 };  // + indeks koleksi

// main.cpp
enum class Notice { None, Oversize, Working, Failed };
struct AppState {
    const std::wstring& video;
    const std::vector<std::wstring>& library;
    const wchar_t* status;
    bool playing, userPaused, pauseBattery, pauseCovered, startup;
    Notice notice;
    int progress;
};
AppState GetAppState();
HWND GetMainWindow();
std::wstring TitleOf(const std::wstring& path);  // judul di koleksi, bukan nama file
void RenameVideo(const std::wstring& path, const std::wstring& title);
void PreloadLocalVideo(const std::wstring& file);
void AddVideos(const std::vector<std::wstring>& paths);  // video pertama langsung diputar

// panel.cpp
void PanelShow();
void PanelRefresh();
HWND PanelWindow();
struct MenuItem { int id; const wchar_t *icon, *text; };  // id 0 = garis pemisah
int PopupAt(POINT p, const std::wstring& head, const std::vector<MenuItem>& items);  // 0 kalau batal

// desktop.cpp
HWND CreateWallpaperWindow(HINSTANCE inst);  // nullptr kalau desktop belum siap
void FitWallpaperWindow(HWND wall);          // samakan ukuran & urutan di belakang ikon
void RestoreDesktop();

enum class Fit { Fill, FitInside, Stretch, Center };
struct Display {
    RECT bounds;
    std::wstring key, name, path;
};
std::vector<Display> EnumerateDisplays();
const std::vector<Display>& Displays();
const std::wstring& PreviewPath();
SIZE PreviewDisplaySize();
Fit WallpaperFit();
int FrameLimit();
std::wstring DisplayLabel(int id);
void DisplayMenu(int id, POINT point);
void PlaylistMenu(POINT point);
bool PlaylistContains(size_t i);
void TogglePlaylistItem(size_t i);
bool PanelBusy();
void PlayerSyncDisplays();
void PlayerFrame();

// monitor.cpp
std::vector<RECT> GetMonitors();
bool AllMonitorsCovered();
bool OnBattery();

// player.cpp
bool PlayerInit(HWND notify);
bool PlayerAttach(HWND wall);
void PlayerPrepare();
void PlayerPreload(const std::wstring& path);
void PlayerCancelPreload();
bool PlayerOpen(const std::wstring& path);
void PlayerClose();
void PlayerLayout();
void PlayerSetPaused(bool paused);
void PlayerSetPreview(HWND wnd, SIZE size);  // tampilkan video yang sama di jendela menu
void PlayerSetOverlay(const void* bits, SIZE size);  // BGRA premultiplied, digambar di atas preview
SIZE PlayerVideoSize();
bool PlayerOnEvent(WPARAM ev, LPARAM gen);  // false kalau video gagal diputar
bool PlayerDeviceLost();
void PlayerShutdown();

// transcode.cpp
void OptimizeStart(const std::wstring& src, const std::wstring& dst, UINT w, UINT h, HWND notify);
void OptimizeCancel();

// update.cpp
bool AutoUpdates();
const wchar_t* UpdateLabel();
void InitUpdates(const std::wstring& ini);
void ToggleUpdates(const std::wstring& ini);
void CheckUpdate();
void UpdateTick(const std::wstring& ini, NOTIFYICONDATAW tray);
