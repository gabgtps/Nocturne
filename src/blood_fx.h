#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

namespace blood_fx {

inline bool IsPath(const std::wstring& path) {
    return path.size() >= 8 && _wcsnicmp(path.c_str(), L"blood://", 8) == 0;
}

inline uint32_t PresetId(const std::wstring& path) {
    if (!_wcsicmp(path.c_str(), L"blood://synthwave")) return 1;
    if (!_wcsicmp(path.c_str(), L"blood://plasma")) return 2;
    return 0; // blood://aurora
}

inline std::wstring Title(const std::wstring& path) {
    if (!_wcsicmp(path.c_str(), L"blood://synthwave")) return L"Blood: Synthwave";
    if (!_wcsicmp(path.c_str(), L"blood://plasma")) return L"Blood: Plasma";
    return L"Blood: Aurora";
}

struct Api {
    using CreateFn = uint64_t (*)(uint32_t preset_id, uint32_t width, uint32_t height);
    using RenderFn = int32_t (*)(uint64_t handle, float dt, uint8_t* bgra, size_t len);
    using DestroyFn = int32_t (*)(uint64_t handle);

    HMODULE dll = nullptr;
    CreateFn create = nullptr;
    RenderFn render = nullptr;
    DestroyFn destroy = nullptr;

    bool EnsureLoaded() {
        if (create && render && destroy) return true;
        wchar_t exe[MAX_PATH]{};
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::wstring dir(exe, n);
            size_t slash = dir.find_last_of(L'\\');
            if (slash != std::wstring::npos) {
                std::wstring candidate = dir.substr(0, slash + 1) + L"blood_fx.dll";
                dll = LoadLibraryW(candidate.c_str());
            }
        }
        if (!dll) dll = LoadLibraryW(L"blood_fx.dll");
        if (!dll) return false;
        create = reinterpret_cast<CreateFn>(GetProcAddress(dll, "blood_fx_create"));
        render = reinterpret_cast<RenderFn>(GetProcAddress(dll, "blood_fx_render"));
        destroy = reinterpret_cast<DestroyFn>(GetProcAddress(dll, "blood_fx_destroy"));
        if (!create || !render || !destroy) {
            Unload();
            return false;
        }
        return true;
    }

    void Unload() {
        if (dll) FreeLibrary(dll);
        dll = nullptr;
        create = nullptr;
        render = nullptr;
        destroy = nullptr;
    }
};

} // namespace blood_fx
