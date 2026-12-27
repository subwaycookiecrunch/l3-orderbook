#pragma once

#include "flat_order_map.hpp"
#include "slab_pool.hpp"
#include "types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace l3 {

struct OrderNode {
    OrderId order_id{0};
    Price price{0};
    Quantity quantity{0};
    PoolIndex prev{kNullIndex};
    PoolIndex next{kNullIndex};
    Side side{Side::Buy};
};

struct PriceLevel {
    Price price{0};
    Quantity total_quantity{0};
    PoolIndex head{kNullIndex};
    PoolIndex tail{kNullIndex};
    std::uint32_t order_count{0};
};

// Contiguous price ladder keeping the best price at levels_.back() so BBO reads
// and full depletion of the inside level run in O(1) without shifting deeper levels.
class PriceLadder {
public:
    explicit PriceLadder(bool is_bid, std::size_t reserve_levels = 1024) : is_bid_(is_bid) {
        levels_.reserve(reserve_levels);
    }

    [[nodiscard]] bool empty() const noexcept { return levels_.empty(); }
    [[nodiscard]] std::size_t level_count() const noexcept { return levels_.size(); }

    [[nodiscard]] Price best_price() const noexcept {
        return levels_.empty() ? kInvalidPrice : levels_.back().price;
    }

    [[nodiscard]] const PriceLevel& best_level() const noexcept { return levels_.back(); }
    [[nodiscard]] PriceLevel& best_level() noexcept { return levels_.back(); }

    void pop_best_level() noexcept { levels_.pop_back(); }

    [[nodiscard]] const std::vector<PriceLevel>& levels() const noexcept { return levels_; }

    std::size_t find_or_insert_level_index(Price price) {
        if (!levels_.empty() && levels_.back().price == price) {
            return levels_.size() - 1;
        }
        auto it = std::lower_bound(
            levels_.begin(), levels_.end(), price,
            [this](const PriceLevel& lvl, Price target) {
                return comes_before(lvl.price, target);
            });
        const std::size_t idx = static_cast<std::size_t>(it - levels_.begin());
        if (it == levels_.end() || it->price != price) {
            levels_.insert(it, PriceLevel{price, 0, kNullIndex, kNullIndex, 0});
        }
        return idx;
    }

    std::size_t find_level_index(Price price) const noexcept {
        if (!levels_.empty() && levels_.back().price == price) {
            return levels_.size() - 1;
        }
        auto it = std::lower_bound(
            levels_.begin(), levels_.end(), price,
            [this](const PriceLevel& lvl, Price target) {
                return comes_before(lvl.price, target);
            });
        if (it == levels_.end() || it->price != price) {
            return kNoLevel;
        }
        return static_cast<std::size_t>(it - levels_.begin());
    }

    void append_node(std::size_t level_idx, SlabPool<OrderNode>& pool, PoolIndex node_idx) noexcept {
        PriceLevel& lvl = levels_[level_idx];
        OrderNode& node = pool.get(node_idx);
        node.prev = lvl.tail;
        node.next = kNullIndex;

        if (lvl.tail == kNullIndex) {
            lvl.head = node_idx;
        } else {
            pool.get(lvl.tail).next = node_idx;
        }
        lvl.tail = node_idx;
        lvl.total_quantity += node.quantity;
        ++lvl.order_count;
    }

    void unlink_node(std::size_t level_idx, SlabPool<OrderNode>& pool, PoolIndex node_idx) noexcept {
        PriceLevel& lvl = levels_[level_idx];
        OrderNode& node = pool.get(node_idx);

        if (node.prev != kNullIndex) {
            pool.get(node.prev).next = node.next;
        } else {
            lvl.head = node.next;
        }

        if (node.next != kNullIndex) {
            pool.get(node.next).prev = node.prev;
        } else {
            lvl.tail = node.prev;
        }

        lvl.total_quantity -= node.quantity;
        --lvl.order_count;

        if (lvl.order_count == 0) {
            if (level_idx + 1 == levels_.size()) {
                levels_.pop_back();
            } else {
                levels_.erase(levels_.begin() + static_cast<std::ptrdiff_t>(level_idx));
            }
        }
    }

    void reduce_level_quantity(std::size_t level_idx, Quantity delta) noexcept {
        levels_[level_idx].total_quantity -= delta;
    }

    [[nodiscard]] bool comes_before(Price a, Price b) const noexcept {
        return is_bid_ ? (a < b) : (a > b);
    }

    static constexpr std::size_t kNoLevel = static_cast<std::size_t>(-1);

private:
    bool is_bid_{true};
    std::vector<PriceLevel> levels_;
};

class OrderBook {
public:
    explicit OrderBook(std::size_t max_orders = 262144, std::size_t reserve_levels = 1024)
        : pool_(max_orders),
          order_index_(max_orders < 8 ? 16 : max_orders * 2),
          bids_(true, reserve_levels),
          asks_(false, reserve_levels) {}

    OrderBook(const OrderBook&) = delete;
    OrderBook& operator=(const OrderBook&) = delete;

    template<typename OnTrade>
    BookStatus add_order(OrderId id, Side side, Price price, Quantity qty,
                         TimeInForce tif, OnTrade&& on_trade) {
        if (qty == 0) {
            return BookStatus::RejectedInvalidQty;
        }
        if (price == 0 || price == kInvalidPrice) {
            return BookStatus::RejectedInvalidPrice;
        }
        if (order_index_.contains(id)) {
            return BookStatus::RejectedDuplicateId;
        }
        if (tif == TimeInForce::FOK && !can_fully_fill(side, price, qty)) {
            return BookStatus::UnfilledFok;
        }
        // Keep rejection atomic when the slab is exhausted and a GTC order cannot
        // fill cleanly against existing resting orders.
        if (tif == TimeInForce::GTC && pool_.available() == 0 && !can_fully_fill(side, price, qty)) {
            return BookStatus::RejectedPoolFull;
        }

        Quantity remaining = match_against_opposite(id, side, price, qty, on_trade);

        if (remaining > 0 && tif == TimeInForce::GTC) {
            const PoolIndex idx = pool_.allocate();
            if (idx == kNullIndex) {
                return BookStatus::RejectedPoolFull;
            }
            OrderNode& node = pool_.get(idx);
            node.order_id = id;
            node.price = price;
            node.quantity = remaining;
            node.side = side;

            if (!order_index_.insert(id, idx)) {
                pool_.deallocate(idx);
                return BookStatus::RejectedPoolFull;
            }

            PriceLadder& own = ladder(side);
            const std::size_t lvl_idx = own.find_or_insert_level_index(price);
            own.append_node(lvl_idx, pool_, idx);
        }

        return BookStatus::Ok;
    }

    // Convenience overload discarding trade events.
    BookStatus add_order(OrderId id, Side side, Price price, Quantity qty,
                         TimeInForce tif = TimeInForce::GTC) {
        return add_order(id, side, price, qty, tif, [](const TradeEvent&) {});
    }

    BookStatus cancel_order(OrderId id) noexcept {
        PoolIndex idx = kNullIndex;
        if (!order_index_.find(id, idx)) {
            return BookStatus::NotFound;
        }
        remove_node(idx);
        return BookStatus::Ok;
    }

    BookStatus reduce_order(OrderId id, Quantity cancel_qty) noexcept {
        if (cancel_qty == 0) {
            return BookStatus::RejectedInvalidQty;
        }
        PoolIndex idx = kNullIndex;
        if (!order_index_.find(id, idx)) {
            return BookStatus::NotFound;
        }
        OrderNode& node = pool_.get(idx);
        if (cancel_qty >= node.quantity) {
            remove_node(idx);
            return BookStatus::Ok;
        }
        PriceLadder& own = ladder(node.side);
        const std::size_t lvl_idx = own.find_level_index(node.price);
        node.quantity -= cancel_qty;
        own.reduce_level_quantity(lvl_idx, cancel_qty);
        return BookStatus::Ok;
    }

    template<typename OnTrade>
    BookStatus execute_resting(OrderId id, Quantity exec_qty, Price exec_price, OnTrade&& on_trade) {
        if (exec_qty == 0) {
            return BookStatus::RejectedInvalidQty;
        }
        PoolIndex idx = kNullIndex;
        if (!order_index_.find(id, idx)) {
            return BookStatus::NotFound;
        }
        OrderNode& node = pool_.get(idx);
        const Quantity traded = std::min(exec_qty, node.quantity);
        const Price px = (exec_price != 0 && exec_price != kInvalidPrice) ? exec_price : node.price;
        const Side aggressor = (node.side == Side::Buy) ? Side::Sell : Side::Buy;

        on_trade(TradeEvent{node.order_id, 0, px, traded, aggressor});

        if (traded >= node.quantity) {
            remove_node(idx);
        } else {
            PriceLadder& own = ladder(node.side);
            const std::size_t lvl_idx = own.find_level_index(node.price);
            node.quantity -= traded;
            own.reduce_level_quantity(lvl_idx, traded);
        }
        return BookStatus::Ok;
    }

    template<typename OnTrade>
    BookStatus replace_order(OrderId old_id, OrderId new_id, Price new_price,
                             Quantity new_qty, OnTrade&& on_trade) {
        if (new_qty == 0) {
            return BookStatus::RejectedInvalidQty;
        }
        if (new_price == 0 || new_price == kInvalidPrice) {
            return BookStatus::RejectedInvalidPrice;
        }
        PoolIndex idx = kNullIndex;
        if (!order_index_.find(old_id, idx)) {
            return BookStatus::NotFound;
        }
        if (new_id != old_id && order_index_.contains(new_id)) {
            return BookStatus::RejectedDuplicateId;
        }

        const OrderNode old_copy = pool_.get(idx);
        if (new_id == old_id && new_price == old_copy.price && new_qty <= old_copy.quantity) {
            const Quantity delta = old_copy.quantity - new_qty;
            return delta == 0 ? BookStatus::Ok : reduce_order(old_id, delta);
        }

        remove_node(idx);
        return add_order(new_id, old_copy.side, new_price, new_qty,
                         TimeInForce::GTC, std::forward<OnTrade>(on_trade));
    }

    BookStatus replace_order(OrderId old_id, OrderId new_id, Price new_price, Quantity new_qty) {
        return replace_order(old_id, new_id, new_price, new_qty, [](const TradeEvent&) {});
    }

    [[nodiscard]] Price best_bid() const noexcept { return bids_.best_price(); }
    [[nodiscard]] Price best_ask() const noexcept { return asks_.best_price(); }

    [[nodiscard]] Quantity best_bid_quantity() const noexcept {
        return bids_.empty() ? 0 : bids_.best_level().total_quantity;
    }

    [[nodiscard]] Quantity best_ask_quantity() const noexcept {
        return asks_.empty() ? 0 : asks_.best_level().total_quantity;
    }

    [[nodiscard]] std::size_t active_order_count() const noexcept { return pool_.active_count(); }
    [[nodiscard]] std::size_t bid_level_count() const noexcept { return bids_.level_count(); }
    [[nodiscard]] std::size_t ask_level_count() const noexcept { return asks_.level_count(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return pool_.capacity(); }

    [[nodiscard]] std::vector<LevelSummary> top_levels(Side side, std::size_t depth) const {
        const PriceLadder& side_ladder = (side == Side::Buy) ? bids_ : asks_;
        const auto& lvls = side_ladder.levels();
        const std::size_t take = std::min(depth, lvls.size());
        std::vector<LevelSummary> out;
        out.reserve(take);
        for (std::size_t i = 0; i < take; ++i) {
            const PriceLevel& lvl = lvls[lvls.size() - 1 - i];
            out.push_back(LevelSummary{lvl.price, lvl.total_quantity, lvl.order_count});
        }
        return out;
    }

    [[nodiscard]] std::uint64_t state_hash() const noexcept {
        std::uint64_t h = 14695981039346656037ULL;
        auto mix = [&](std::uint64_t val) noexcept {
            h ^= val;
            h *= 1099511628211ULL;
        };
        auto hash_side = [&](const PriceLadder& side_ladder, std::uint64_t tag) noexcept {
            mix(tag);
            const auto& lvls = side_ladder.levels();
            for (auto it = lvls.rbegin(); it != lvls.rend(); ++it) {
                mix(it->price);
                mix(it->total_quantity);
                mix(it->order_count);
                PoolIndex cur = it->head;
                while (cur != kNullIndex) {
                    const OrderNode& node = pool_.get(cur);
                    mix(node.order_id);
                    mix(node.quantity);
                    cur = node.next;
                }
            }
        };
        hash_side(bids_, 0xB1D0000000000001ULL);
        hash_side(asks_, 0xA5C0000000000002ULL);
        return h;
    }

    [[nodiscard]] bool verify_invariants(std::string* error = nullptr) const {
        if (!bids_.empty() && !asks_.empty() && bids_.best_price() >= asks_.best_price()) {
            return fail(error, "Crossed book state detected");
        }
        std::size_t total_nodes = 0;
        if (!verify_ladder(bids_, Side::Buy, total_nodes, error)) {
            return false;
        }
        if (!verify_ladder(asks_, Side::Sell, total_nodes, error)) {
            return false;
        }
        if (total_nodes != order_index_.size()) {
            return fail(error, "Order index count diverges from ladder node count");
        }
        if (total_nodes != pool_.active_count()) {
            return fail(error, "SlabPool active count diverges from ladder node count");
        }
        return true;
    }

private:
    PriceLadder& ladder(Side side) noexcept { return side == Side::Buy ? bids_ : asks_; }
    const PriceLadder& ladder(Side side) const noexcept { return side == Side::Buy ? bids_ : asks_; }

    static bool crosses(Side aggressor_side, Price limit, Price level_price) noexcept {
        return aggressor_side == Side::Buy ? (limit >= level_price) : (limit <= level_price);
    }

    [[nodiscard]] bool can_fully_fill(Side aggressor_side, Price limit, Quantity required) const noexcept {
        const PriceLadder& opp = ladder(aggressor_side == Side::Buy ? Side::Sell : Side::Buy);
        const auto& lvls = opp.levels();
        Quantity avail = 0;
        for (auto it = lvls.rbegin(); it != lvls.rend(); ++it) {
            if (!crosses(aggressor_side, limit, it->price)) {
                break;
            }
            avail += it->total_quantity;
            if (avail >= required) {
                return true;
            }
        }
        return false;
    }

    template<typename OnTrade>
    Quantity match_against_opposite(OrderId aggressor_id, Side aggressor_side,
                                    Price limit, Quantity qty, OnTrade&& on_trade) {
        PriceLadder& opp = ladder(aggressor_side == Side::Buy ? Side::Sell : Side::Buy);
        Quantity remaining = qty;

        while (remaining > 0 && !opp.empty()) {
            const Price level_price = opp.best_level().price;
            if (!crosses(aggressor_side, limit, level_price)) {
                break;
            }

            while (remaining > 0) {
                PriceLevel& best = opp.best_level();
                if (best.price != level_price || best.head == kNullIndex) {
                    break;
                }
                const PoolIndex resting_idx = best.head;
                OrderNode& resting = pool_.get(resting_idx);
                const Quantity fill_qty = std::min(remaining, resting.quantity);

                on_trade(TradeEvent{
                    resting.order_id,
                    aggressor_id,
                    level_price,
                    fill_qty,
                    aggressor_side,
                });

                remaining -= fill_qty;
                if (fill_qty == resting.quantity) {
                    const OrderId filled_id = resting.order_id;
                    opp.unlink_node(opp.level_count() - 1, pool_, resting_idx);
                    order_index_.erase(filled_id);
                    pool_.deallocate(resting_idx);
                    if (opp.empty() || opp.best_price() != level_price) {
                        break;
                    }
                } else {
                    resting.quantity -= fill_qty;
                    best.total_quantity -= fill_qty;
                }
            }
        }

        return remaining;
    }

    void remove_node(PoolIndex idx) noexcept {
        const OrderNode& node = pool_.get(idx);
        const OrderId id = node.order_id;
        PriceLadder& own = ladder(node.side);
        const std::size_t lvl_idx = own.find_level_index(node.price);
        own.unlink_node(lvl_idx, pool_, idx);
        order_index_.erase(id);
        pool_.deallocate(idx);
    }

    static bool fail(std::string* error, const char* msg) {
        if (error != nullptr) {
            *error = msg;
        }
        return false;
    }

    bool verify_ladder(const PriceLadder& side_ladder, Side expected_side,
                       std::size_t& total_nodes, std::string* error) const {
        const auto& lvls = side_ladder.levels();
        for (std::size_t i = 0; i < lvls.size(); ++i) {
            const PriceLevel& lvl = lvls[i];
            if (lvl.order_count == 0 || lvl.total_quantity == 0 ||
                lvl.head == kNullIndex || lvl.tail == kNullIndex) {
                return fail(error, "Empty price level left inside ladder");
            }
            if (i > 0 && !side_ladder.comes_before(lvls[i - 1].price, lvl.price)) {
                return fail(error, "Price ladder ordering violated");
            }

            Quantity sum_qty = 0;
            std::uint32_t forward_count = 0;
            PoolIndex prev = kNullIndex;
            PoolIndex cur = lvl.head;

            while (cur != kNullIndex) {
                if (forward_count >= pool_.capacity()) {
                    return fail(error, "Cycle detected in FIFO order list");
                }
                if (!pool_.is_allocated(cur)) {
                    return fail(error, "Unallocated node referenced inside price level");
                }
                const OrderNode& node = pool_.get(cur);
                if (node.side != expected_side || node.price != lvl.price ||
                    node.quantity == 0 || node.prev != prev) {
                    return fail(error, "Order node metadata or prev-link mismatch");
                }
                PoolIndex mapped_idx = kNullIndex;
                if (!order_index_.find(node.order_id, mapped_idx) || mapped_idx != cur) {
                    return fail(error, "Order index mapping mismatch");
                }
                sum_qty += node.quantity;
                ++forward_count;
                ++total_nodes;
                prev = cur;
                cur = node.next;
            }

            if (prev != lvl.tail || forward_count != lvl.order_count || sum_qty != lvl.total_quantity) {
                return fail(error, "Price level aggregate count/tail/quantity mismatch");
            }
        }
        return true;
    }

    SlabPool<OrderNode> pool_;
    FlatOrderMap order_index_;
    PriceLadder bids_;
    PriceLadder asks_;
};

} // namespace l3
