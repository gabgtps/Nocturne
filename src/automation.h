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
    bool edit(HWND owner);
    bool matchesForeground() const;
    void remove(size_t index);
    size_t due(const SYSTEMTIME& time, uint64_t& slot) const;
    void markApplied(uint64_t slot) { applied = slot; }

    void resetSchedule() { applied = UINT64_MAX; }

private:
    uint64_t applied = UINT64_MAX;
};

std::wstring Clock(int minute);
bool SetShortcuts(HWND window, bool enabled);
