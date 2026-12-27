#pragma once

#include "types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace l3 {

// Open-addressed hash table with backward-shift deletion.
// Avoids heap allocations per order and prevents tombstone accumulation
// across sustained cancel/replace churn. Supports any 64-bit key (including 0).
class FlatOrderMap {
    struct Entry {
        OrderId key{0};
        PoolIndex value{kNullIndex};
        bool occupied{false};
    };

public:
    explicit FlatOrderMap(std::size_t min_capacity) {
        if (min_capacity == 0) {
            throw std::invalid_argument("FlatOrderMap capacity must be > 0");
        }
        std::size_t cap = 16;
        while (cap < min_capacity) {
            if (cap > (std::numeric_limits<std::size_t>::max() >> 1)) {
                throw std::overflow_error("FlatOrderMap capacity overflow");
            }
            cap <<= 1;
        }
        capacity_ = cap;
        mask_ = cap - 1;
        entries_ = std::make_unique<Entry[]>(capacity_);
    }

    FlatOrderMap(const FlatOrderMap&) = delete;
    FlatOrderMap& operator=(const FlatOrderMap&) = delete;

    [[nodiscard]] bool insert(OrderId key, PoolIndex value) noexcept {
        if (size_ + 1 >= capacity_) {
            return false;
        }
        std::size_t idx = hash_key(key) & mask_;
        while (entries_[idx].occupied) {
            if (entries_[idx].key == key) {
                return false;
            }
            idx = (idx + 1) & mask_;
        }
        entries_[idx] = Entry{key, value, true};
        ++size_;
        return true;
    }

    [[nodiscard]] bool find(OrderId key, PoolIndex& out) const noexcept {
        std::size_t idx = hash_key(key) & mask_;
        while (entries_[idx].occupied) {
            if (entries_[idx].key == key) {
                out = entries_[idx].value;
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

    [[nodiscard]] bool contains(OrderId key) const noexcept {
        PoolIndex unused = kNullIndex;
        return find(key, unused);
    }

    bool erase(OrderId key) noexcept {
        std::size_t idx = hash_key(key) & mask_;
        while (entries_[idx].occupied) {
            if (entries_[idx].key == key) {
                shift_back_from(idx);
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    template<typename Fn>
    void for_each(Fn&& fn) const {
        for (std::size_t i = 0; i < capacity_; ++i) {
            if (entries_[i].occupied) {
                fn(entries_[i].key, entries_[i].value);
            }
        }
    }

private:
    static std::size_t hash_key(OrderId x) noexcept {
        // SplitMix64 finalizer spreads sequential exchange order IDs uniformly.
        std::uint64_t z = x;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z = z ^ (z >> 31);
        return static_cast<std::size_t>(z);
    }

    void shift_back_from(std::size_t start_hole) noexcept {
        std::size_t hole = start_hole;
        std::size_t probe = (hole + 1) & mask_;

        while (entries_[probe].occupied) {
            const std::size_t home = hash_key(entries_[probe].key) & mask_;
            // Move entry into hole only when hole lies strictly between home and probe
            // along the circular probe chain (inclusive of home).
            if (((hole - home) & mask_) < ((probe - home) & mask_)) {
                entries_[hole] = entries_[probe];
                hole = probe;
            }
            probe = (probe + 1) & mask_;
        }

        entries_[hole] = Entry{};
        --size_;
    }

    std::unique_ptr<Entry[]> entries_;
    std::size_t capacity_{0};
    std::size_t mask_{0};
    std::size_t size_{0};
};

} // namespace l3
