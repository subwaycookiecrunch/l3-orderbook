#pragma once

#include <cstdint>
#include <limits>

namespace l3 {

using Price = std::uint64_t;
using Quantity = std::uint64_t;
using OrderId = std::uint64_t;
using Timestamp = std::uint64_t;
using PoolIndex = std::uint32_t;

inline constexpr Price kInvalidPrice = std::numeric_limits<Price>::max();
inline constexpr PoolIndex kNullIndex = std::numeric_limits<PoolIndex>::max();

enum class Side : std::uint8_t {
    Buy = 0,
    Sell = 1,
};

enum class TimeInForce : std::uint8_t {
    GTC = 0, // Good-Till-Cancelled: rest unmatched remainder on book
    IOC = 1, // Immediate-Or-Cancel: match what fills immediately, drop remainder
    FOK = 2, // Fill-Or-Kill: match full quantity immediately or reject cleanly
};

enum class BookStatus : std::uint8_t {
    Ok = 0,
    RejectedInvalidQty = 1,
    RejectedInvalidPrice = 2,
    RejectedDuplicateId = 3,
    RejectedPoolFull = 4,
    NotFound = 5,
    UnfilledFok = 6,
};

struct TradeEvent {
    OrderId resting_order_id{0};
    OrderId aggressor_order_id{0};
    Price price{0};
    Quantity quantity{0};
    Side aggressor_side{Side::Buy};
};

struct LevelSummary {
    Price price{0};
    Quantity total_quantity{0};
    std::uint32_t order_count{0};
};

} // namespace l3
