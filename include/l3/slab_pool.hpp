#pragma once

#include "types.hpp"

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace l3 {

// Pre-allocated slab pool indexed by 32-bit PoolIndex handles.
// Hot-path allocate() and deallocate() touch only an intrusive free list,
// avoiding malloc/free jitter and fragmentation.
template<typename T>
class SlabPool {
    static_assert(std::is_trivially_copyable_v<T> &&
                      std::is_trivially_destructible_v<T> &&
                      std::is_default_constructible_v<T>,
                  "SlabPool requires default-constructible, trivially copyable/destructible elements");

    struct Slot {
        T value;
        PoolIndex next_free{kNullIndex};
        bool in_use{false};
    };

public:
    explicit SlabPool(std::size_t capacity) : capacity_(capacity) {
        if (capacity == 0 || capacity >= kNullIndex) {
            throw std::invalid_argument("SlabPool capacity must be in [1, UINT32_MAX - 1]");
        }
        slots_ = std::make_unique<Slot[]>(capacity_);
        for (std::size_t i = 0; i + 1 < capacity_; ++i) {
            slots_[i].next_free = static_cast<PoolIndex>(i + 1);
        }
        slots_[capacity_ - 1].next_free = kNullIndex;
        free_head_ = 0;
    }

    SlabPool(const SlabPool&) = delete;
    SlabPool& operator=(const SlabPool&) = delete;

    [[nodiscard]] PoolIndex allocate() noexcept {
        if (free_head_ == kNullIndex) {
            return kNullIndex;
        }
        const PoolIndex idx = free_head_;
        Slot& slot = slots_[idx];
        free_head_ = slot.next_free;
        slot.next_free = kNullIndex;
        slot.in_use = true;
        slot.value = T{};
        ++active_count_;
        return idx;
    }

    void deallocate(PoolIndex idx) noexcept {
        if (idx >= capacity_ || !slots_[idx].in_use) {
            return;
        }
        slots_[idx].in_use = false;
        slots_[idx].next_free = free_head_;
        free_head_ = idx;
        --active_count_;
    }

    [[nodiscard]] T& get(PoolIndex idx) noexcept { return slots_[idx].value; }
    [[nodiscard]] const T& get(PoolIndex idx) const noexcept { return slots_[idx].value; }
    [[nodiscard]] bool is_allocated(PoolIndex idx) const noexcept {
        return idx < capacity_ && slots_[idx].in_use;
    }

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t active_count() const noexcept { return active_count_; }
    [[nodiscard]] std::size_t available() const noexcept { return capacity_ - active_count_; }

private:
    std::unique_ptr<Slot[]> slots_;
    std::size_t capacity_{0};
    std::size_t active_count_{0};
    PoolIndex free_head_{kNullIndex};
};

} // namespace l3
