#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

struct Automation {
    std::map<int, size_t> daily;
    std::wstring apps;
    bool hotkeys = false;

    void load(const std::wstring& ini, size_t count);
    bool save(const std::wstring& ini) const;
    bool edit(HWND owner, const std::vector<std::wstring>& titles);
    bool matchesForeground() const;
    void remove(size_t index);
    size_t due(const SYSTEMTIME& time);

    void resetSchedule() { applied = UINT64_MAX; }

private:
    uint64_t applied = UINT64_MAX;
};

bool SetShortcuts(HWND window, bool enabled);
