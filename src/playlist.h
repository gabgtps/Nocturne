#pragma once
#include <algorithm>
#include <cstdint>
#include <numeric>
#include <random>
#include <vector>

struct Playlist {
    static constexpr int intervals[]{1, 5, 10, 15, 30, 60};
    std::vector<size_t> picks, deck;
    bool enabled = false, shuffle = false, firstCycle = true;
    int minutes = 5;
    uint64_t last = 0, elapsed = 0;

    size_t count(size_t library) const { return picks.empty() ? library : picks.size(); }
    bool contains(size_t i) const { return std::find(picks.begin(), picks.end(), i) != picks.end(); }

    void reset(size_t library) {
        deck.clear();
        firstCycle = true;
        elapsed = last = 0;
        if (count(library) < 2) enabled = false;
    }

    void remove(size_t i, size_t remaining) {
        std::erase(picks, i);
        for (auto& item : picks) if (item > i) --item;
        reset(remaining);
    }

    bool due(uint64_t now, bool blocked, bool defer = false) {
        if (!enabled || blocked) {
            last = 0;
            return false;
        }
        if (last) elapsed += now - last;
        last = now;
        auto interval = uint64_t(minutes) * 60000;
        if (elapsed < interval) return false;
        if (defer) {
            elapsed = interval;
            return false;
        }
        elapsed = 0;
        return true;
    }

    template<class Valid>
    size_t next(size_t current, size_t library, Valid valid) {
        auto n = count(library);
        if (n < 2) return library;
        if (shuffle) {
            // Keep one bounded bag of indices. Avoid repeats at cycle boundaries.
            for (int pass = 0; pass < 2; ++pass) {
                if (deck.empty()) {
                    deck.resize(n);
                    if (picks.empty()) std::iota(deck.begin(), deck.end(), size_t(0));
                    else deck = picks;
                    if (firstCycle) {
                        std::erase(deck, current);
                        firstCycle = false;
                    }
                    static std::minstd_rand rng(std::random_device{}());
                    std::shuffle(deck.begin(), deck.end(), rng);
                    if (deck.size() > 1 && deck.back() == current) std::swap(deck.front(), deck.back());
                }
                while (!deck.empty()) {
                    size_t i = deck.back();
                    deck.pop_back();
                    if (i != current && valid(i)) return i;
                }
            }
        } else {
            size_t start = current < library ? current + 1 : 0;
            if (!picks.empty()) {
                auto pos = std::find(picks.begin(), picks.end(), current);
                start = pos == picks.end() ? 0 : size_t(pos - picks.begin()) + 1;
            }
            for (size_t offset = 0; offset < n; ++offset) {
                size_t i = (start + offset) % n;
                if (!picks.empty()) i = picks[i];
                if (i != current && valid(i)) return i;
            }
        }
        return library;
    }
};
