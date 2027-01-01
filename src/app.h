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
constexpr UINT WM_APP_MEDIA = WM_APP + 2;     // wParam: media event, lParam: player generation
constexpr UINT WM_APP_OPTIMIZE = WM_APP + 3;
constexpr UINT WM_APP_PROBE = WM_APP + 5;     // lParam: owned file probe result
enum { OPT_DONE = 1000, OPT_FAILED };

enum { ID_OPEN = 101, ID_ADD, ID_BLOOD_FX, ID_PAUSE, ID_BATTERY, ID_COVERED, ID_STARTUP, ID_EXIT, ID_OPTIMIZE, ID_AUTOUPDATE, ID_UPDATE, ID_DISPLAY, ID_FIT, ID_FPS, ID_PLAYLIST, ID_AUTOMATION, ID_NEXT, ID_HOTKEYS };
enum { ID_ITEM = 1000, ID_REMOVE = 5000 };

enum class Notice { None, Oversize, Working, Failed };
struct AppState {
    const std::wstring& video;
    const std::vector<std::wstring>& library;
    const wchar_t* status;
    bool playing, userPaused, pauseBattery, pauseCovered, startup, hotkeys;
    Notice notice;
    int progress;
};
AppState GetAppState();
HWND GetMainWindow();
std::wstring TitleOf(const std::wstring& path);
void RenameVideo(const std::wstring& path, const std::wstring& title);
void PreloadLocalVideo(const std::wstring& file);
void AddVideos(const std::vector<std::wstring>& paths);

void PanelShow();
void PanelRefresh();
HWND PanelWindow();
struct MenuItem { int id; const wchar_t *icon, *text; };  // ID zero is a separator.
int PopupAt(POINT p, const std::wstring& head, const std::vector<MenuItem>& items);

HWND CreateWallpaperWindow(HINSTANCE inst);
void FitWallpaperWindow(HWND wall);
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
void ScheduleMenu(size_t i, POINT point);
std::wstring ScheduleLabel(size_t i);
bool PlaylistContains(size_t i);
void TogglePlaylistItem(size_t i);
bool PanelBusy();
void RefreshCountdown();
void PlayerSyncDisplays();
void PlayerFrame();

std::vector<RECT> GetMonitors();
bool AllMonitorsCovered();
bool OnBattery();

bool PlayerInit(HWND notify);
bool PlayerAttach(HWND wall);
void PlayerPrepare();
void PlayerPreload(const std::wstring& path);
void PlayerCancelPreload();
bool PlayerOpen(const std::wstring& path);
void PlayerClose();
void PlayerLayout();
void PlayerSetPaused(bool paused);
void PlayerSetPreview(HWND wnd, SIZE size);
void PlayerSetOverlay(const void* bits, SIZE size);  // Premultiplied BGRA.
SIZE PlayerVideoSize();
bool PlayerOnEvent(WPARAM ev, LPARAM gen);
bool PlayerDeviceLost();
void PlayerShutdown();

void OptimizeStart(const std::wstring& src, const std::wstring& dst, UINT w, UINT h, HWND notify);
void OptimizeCancel();

bool AutoUpdates();
const wchar_t* UpdateLabel();
void InitUpdates(const std::wstring& ini);
void ToggleUpdates(const std::wstring& ini);
void CheckUpdate();
void UpdateTick(const std::wstring& ini, NOTIFYICONDATAW tray);
void FinishUpdate();
void UpdateReady(const wchar_t* argument);
