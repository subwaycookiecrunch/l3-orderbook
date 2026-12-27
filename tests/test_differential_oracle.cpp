#include "l3/order_book.hpp"
#include "test_common.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <list>
#include <map>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

using namespace l3;

namespace {

// Straightforward STL reference implementation used strictly as a correctness oracle.
class NaiveOracleBook {
    struct Entry {
        OrderId id;
        Side side;
        Price price;
        Quantity qty;
    };

    using BidMap = std::map<Price, std::list<Entry>, std::greater<Price>>;
    using AskMap = std::map<Price, std::list<Entry>, std::less<Price>>;

    struct Locator {
        Side side;
        Price price;
        std::list<Entry>::iterator it;
    };

    BidMap bids_;
    AskMap asks_;
    std::unordered_map<OrderId, Locator> index_;
    std::size_t capacity_{0};

public:
    explicit NaiveOracleBook(std::size_t max_orders) : capacity_(max_orders) {}

    template<typename OnTrade>
    BookStatus add_order(OrderId id, Side side, Price price, Quantity qty,
                         TimeInForce tif, OnTrade&& on_trade) {
        if (qty == 0) return BookStatus::RejectedInvalidQty;
        if (price == 0 || price == kInvalidPrice) return BookStatus::RejectedInvalidPrice;
        if (index_.count(id) != 0) return BookStatus::RejectedDuplicateId;
        if (tif == TimeInForce::FOK && !can_fully_fill(side, price, qty)) {
            return BookStatus::UnfilledFok;
        }
        if (tif == TimeInForce::GTC && index_.size() >= capacity_ && !can_fully_fill(side, price, qty)) {
            return BookStatus::RejectedPoolFull;
        }

        Quantity remaining = qty;
        if (side == Side::Buy) {
            while (remaining > 0 && !asks_.empty()) {
                auto lvl = asks_.begin();
                if (price < lvl->first) break;
                while (remaining > 0 && !lvl->second.empty()) {
                    auto& front = lvl->second.front();
                    const Quantity fill = std::min(remaining, front.qty);
                    on_trade(TradeEvent{front.id, id, lvl->first, fill, side});
                    remaining -= fill;
                    if (fill == front.qty) {
                        index_.erase(front.id);
                        lvl->second.pop_front();
                    } else {
                        front.qty -= fill;
                    }
                }
                if (lvl->second.empty()) asks_.erase(lvl);
            }
        } else {
            while (remaining > 0 && !bids_.empty()) {
                auto lvl = bids_.begin();
                if (price > lvl->first) break;
                while (remaining > 0 && !lvl->second.empty()) {
                    auto& front = lvl->second.front();
                    const Quantity fill = std::min(remaining, front.qty);
                    on_trade(TradeEvent{front.id, id, lvl->first, fill, side});
                    remaining -= fill;
                    if (fill == front.qty) {
                        index_.erase(front.id);
                        lvl->second.pop_front();
                    } else {
                        front.qty -= fill;
                    }
                }
                if (lvl->second.empty()) bids_.erase(lvl);
            }
        }

        if (remaining > 0 && tif == TimeInForce::GTC) {
            if (side == Side::Buy) {
                auto& lst = bids_[price];
                lst.push_back(Entry{id, side, price, remaining});
                index_[id] = Locator{side, price, std::prev(lst.end())};
            } else {
                auto& lst = asks_[price];
                lst.push_back(Entry{id, side, price, remaining});
                index_[id] = Locator{side, price, std::prev(lst.end())};
            }
        }
        return BookStatus::Ok;
    }

    BookStatus cancel_order(OrderId id) {
        auto it = index_.find(id);
        if (it == index_.end()) return BookStatus::NotFound;
        erase_located(it->second);
        index_.erase(it);
        return BookStatus::Ok;
    }

    BookStatus reduce_order(OrderId id, Quantity cancel_qty) {
        if (cancel_qty == 0) return BookStatus::RejectedInvalidQty;
        auto it = index_.find(id);
        if (it == index_.end()) return BookStatus::NotFound;
        if (cancel_qty >= it->second.it->qty) {
            erase_located(it->second);
            index_.erase(it);
        } else {
            it->second.it->qty -= cancel_qty;
        }
        return BookStatus::Ok;
    }

    template<typename OnTrade>
    BookStatus replace_order(OrderId old_id, OrderId new_id, Price new_price,
                             Quantity new_qty, OnTrade&& on_trade) {
        if (new_qty == 0) return BookStatus::RejectedInvalidQty;
        if (new_price == 0 || new_price == kInvalidPrice) return BookStatus::RejectedInvalidPrice;
        auto it = index_.find(old_id);
        if (it == index_.end()) return BookStatus::NotFound;
        if (new_id != old_id && index_.count(new_id) != 0) return BookStatus::RejectedDuplicateId;

        const Entry old = *(it->second.it);
        if (new_id == old_id && new_price == old.price && new_qty <= old.qty) {
            const Quantity delta = old.qty - new_qty;
            return delta == 0 ? BookStatus::Ok : reduce_order(old_id, delta);
        }

        erase_located(it->second);
        index_.erase(it);
        return add_order(new_id, old.side, new_price, new_qty,
                         TimeInForce::GTC, std::forward<OnTrade>(on_trade));
    }

    [[nodiscard]] Price best_bid() const {
        return bids_.empty() ? kInvalidPrice : bids_.begin()->first;
    }

    [[nodiscard]] Price best_ask() const {
        return asks_.empty() ? kInvalidPrice : asks_.begin()->first;
    }

    [[nodiscard]] std::size_t active_order_count() const { return index_.size(); }

    [[nodiscard]] std::vector<LevelSummary> top_levels(Side side, std::size_t depth) const {
        std::vector<LevelSummary> out;
        auto collect = [&](const auto& m) {
            for (const auto& [px, lst] : m) {
                if (out.size() >= depth) break;
                Quantity sum = 0;
                for (const auto& e : lst) sum += e.qty;
                out.push_back(LevelSummary{px, sum, static_cast<std::uint32_t>(lst.size())});
            }
        };
        if (side == Side::Buy) collect(bids_);
        else collect(asks_);
        return out;
    }

private:
    bool can_fully_fill(Side side, Price limit, Quantity required) const {
        Quantity avail = 0;
        if (side == Side::Buy) {
            for (const auto& [px, lst] : asks_) {
                if (limit < px) break;
                for (const auto& e : lst) {
                    avail += e.qty;
                    if (avail >= required) return true;
                }
            }
        } else {
            for (const auto& [px, lst] : bids_) {
                if (limit > px) break;
                for (const auto& e : lst) {
                    avail += e.qty;
                    if (avail >= required) return true;
                }
            }
        }
        return false;
    }

    void erase_located(const Locator& loc) {
        if (loc.side == Side::Buy) {
            auto lvl = bids_.find(loc.price);
            lvl->second.erase(loc.it);
            if (lvl->second.empty()) bids_.erase(lvl);
        } else {
            auto lvl = asks_.find(loc.price);
            lvl->second.erase(loc.it);
            if (lvl->second.empty()) asks_.erase(lvl);
        }
    }
};

void assert_trades_equal(const std::vector<TradeEvent>& a, const std::vector<TradeEvent>& b) {
    L3_CHECK(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        L3_CHECK(a[i].resting_order_id == b[i].resting_order_id);
        L3_CHECK(a[i].aggressor_order_id == b[i].aggressor_order_id);
        L3_CHECK(a[i].price == b[i].price);
        L3_CHECK(a[i].quantity == b[i].quantity);
        L3_CHECK(a[i].aggressor_side == b[i].aggressor_side);
    }
}

void assert_depth_equal(const std::vector<LevelSummary>& a, const std::vector<LevelSummary>& b) {
    L3_CHECK(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        L3_CHECK(a[i].price == b[i].price);
        L3_CHECK(a[i].total_quantity == b[i].total_quantity);
        L3_CHECK(a[i].order_count == b[i].order_count);
    }
}

} // namespace

int main() {
    constexpr std::size_t kPoolCapacity = 512;
    constexpr std::size_t kNumSteps = 200000;

    OrderBook dut(kPoolCapacity);
    NaiveOracleBook oracle(kPoolCapacity);

    std::mt19937_64 rng(0x5EED1234CAFEBEEFULL);
    std::uniform_int_distribution<int> op_dist(0, 99);
    std::uniform_int_distribution<int> tif_dist(0, 9);
    std::uniform_int_distribution<Price> price_dist(990, 1020);
    std::uniform_int_distribution<Quantity> qty_dist(1, 30);

    std::vector<OrderId> candidate_ids;
    candidate_ids.reserve(kNumSteps);
    OrderId next_id = 1;

    std::vector<TradeEvent> dut_trades;
    std::vector<TradeEvent> oracle_trades;

    for (std::size_t step = 0; step < kNumSteps; ++step) {
        dut_trades.clear();
        oracle_trades.clear();

        const int op = op_dist(rng);
        if (op < 50 || candidate_ids.empty()) {
            // Add (GTC, IOC, or FOK)
            const OrderId id = (op % 19 == 0 && !candidate_ids.empty())
                                   ? candidate_ids[rng() % candidate_ids.size()]
                                   : next_id++;
            const Side side = ((rng() & 1ULL) == 0) ? Side::Buy : Side::Sell;
            const Price price = price_dist(rng);
            const Quantity qty = qty_dist(rng);
            const int tif_roll = tif_dist(rng);
            const TimeInForce tif = (tif_roll < 7) ? TimeInForce::GTC
                                  : (tif_roll < 9) ? TimeInForce::IOC
                                                   : TimeInForce::FOK;

            const BookStatus s1 = dut.add_order(id, side, price, qty, tif,
                                                [&](const TradeEvent& t) { dut_trades.push_back(t); });
            const BookStatus s2 = oracle.add_order(id, side, price, qty, tif,
                                                   [&](const TradeEvent& t) { oracle_trades.push_back(t); });
            L3_CHECK(s1 == s2);
            if (s1 == BookStatus::Ok && tif == TimeInForce::GTC) {
                candidate_ids.push_back(id);
            }
        } else if (op < 72) {
            // Cancel existing or stale order ID
            const OrderId target = candidate_ids[rng() % candidate_ids.size()];
            L3_CHECK(dut.cancel_order(target) == oracle.cancel_order(target));
        } else if (op < 86) {
            // Partial quantity cancel
            const OrderId target = candidate_ids[rng() % candidate_ids.size()];
            const Quantity cancel_qty = qty_dist(rng) / 2 + 1;
            L3_CHECK(dut.reduce_order(target, cancel_qty) == oracle.reduce_order(target, cancel_qty));
        } else {
            // Cancel/Replace (sometimes preserving ID, sometimes rotating ID)
            const OrderId old_id = candidate_ids[rng() % candidate_ids.size()];
            const bool keep_id = (op & 1) == 0;
            const OrderId new_id = keep_id ? old_id : next_id++;
            const Price new_price = price_dist(rng);
            const Quantity new_qty = qty_dist(rng);

            const BookStatus s1 = dut.replace_order(old_id, new_id, new_price, new_qty,
                                                    [&](const TradeEvent& t) { dut_trades.push_back(t); });
            const BookStatus s2 = oracle.replace_order(old_id, new_id, new_price, new_qty,
                                                       [&](const TradeEvent& t) { oracle_trades.push_back(t); });
            L3_CHECK(s1 == s2);
            if (s1 == BookStatus::Ok && !keep_id) {
                candidate_ids.push_back(new_id);
            }
        }

        assert_trades_equal(dut_trades, oracle_trades);
        L3_CHECK(dut.best_bid() == oracle.best_bid());
        L3_CHECK(dut.best_ask() == oracle.best_ask());
        L3_CHECK(dut.active_order_count() == oracle.active_order_count());

        if ((step & 15ULL) == 0 || step + 1 == kNumSteps) {
            assert_depth_equal(dut.top_levels(Side::Buy, 5), oracle.top_levels(Side::Buy, 5));
            assert_depth_equal(dut.top_levels(Side::Sell, 5), oracle.top_levels(Side::Sell, 5));
            std::string err;
            L3_CHECK(dut.verify_invariants(&err));
        }
    }

    std::cout << "Differential oracle test passed (" << kNumSteps << " random ops verified)." << std::endl;
    return 0;
}
