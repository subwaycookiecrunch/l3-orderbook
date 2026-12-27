#include "l3/flat_order_map.hpp"
#include "l3/order_book.hpp"
#include "test_common.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

using namespace l3;

namespace {

void test_flat_order_map_churn() {
    FlatOrderMap map(32);
    L3_CHECK(map.insert(0, 100));
    L3_CHECK(map.insert(std::numeric_limits<OrderId>::max(), 200));
    L3_CHECK(!map.insert(0, 300));

    PoolIndex out = kNullIndex;
    L3_CHECK(map.find(0, out) && out == 100);
    L3_CHECK(map.find(std::numeric_limits<OrderId>::max(), out) && out == 200);
    L3_CHECK(map.erase(0));
    L3_CHECK(!map.find(0, out));
    L3_CHECK(map.find(std::numeric_limits<OrderId>::max(), out) && out == 200);
    L3_CHECK(map.erase(std::numeric_limits<OrderId>::max()));
    L3_CHECK(map.size() == 0);

    // Sustained insert/erase churn tests backward-shift deletion without tombstones.
    FlatOrderMap churn(256);
    for (OrderId i = 1; i <= 50000; ++i) {
        L3_CHECK(churn.insert(i, static_cast<PoolIndex>(i)));
        if (i > 100) {
            L3_CHECK(churn.erase(i - 100));
        }
    }
    L3_CHECK(churn.size() == 100);
    for (OrderId i = 49901; i <= 50000; ++i) {
        L3_CHECK(churn.find(i, out) && out == static_cast<PoolIndex>(i));
    }
}

void test_fifo_priority_and_sweep() {
    OrderBook book(64);
    std::vector<TradeEvent> trades;
    auto collect = [&](const TradeEvent& t) { trades.push_back(t); };

    // Resting asks across two price levels, multiple FIFO orders at 10100.
    L3_CHECK(book.add_order(1, Side::Sell, 10100, 10, TimeInForce::GTC, collect) == BookStatus::Ok);
    L3_CHECK(book.add_order(2, Side::Sell, 10100, 15, TimeInForce::GTC, collect) == BookStatus::Ok);
    L3_CHECK(book.add_order(3, Side::Sell, 10200, 20, TimeInForce::GTC, collect) == BookStatus::Ok);
    L3_CHECK(book.best_ask() == 10100);
    L3_CHECK(book.best_ask_quantity() == 25);
    L3_CHECK(book.verify_invariants());

    // Aggressive buy sweeps 10100 in strict FIFO (1 then 2), takes 5 from 3, rests 0.
    L3_CHECK(book.add_order(4, Side::Buy, 10200, 30, TimeInForce::GTC, collect) == BookStatus::Ok);
    L3_CHECK(trades.size() == 3);
    L3_CHECK(trades[0].resting_order_id == 1 && trades[0].quantity == 10 && trades[0].price == 10100);
    L3_CHECK(trades[1].resting_order_id == 2 && trades[1].quantity == 15 && trades[1].price == 10100);
    L3_CHECK(trades[2].resting_order_id == 3 && trades[2].quantity == 5 && trades[2].price == 10200);
    L3_CHECK(book.best_ask() == 10200);
    L3_CHECK(book.best_ask_quantity() == 15);
    L3_CHECK(book.best_bid() == kInvalidPrice);
    L3_CHECK(book.verify_invariants());
}

void test_ioc_and_fok_semantics() {
    OrderBook book(64);
    std::vector<TradeEvent> trades;
    auto collect = [&](const TradeEvent& t) { trades.push_back(t); };

    L3_CHECK(book.add_order(10, Side::Buy, 10000, 20, TimeInForce::GTC, collect) == BookStatus::Ok);
    L3_CHECK(book.add_order(11, Side::Buy, 9900, 20, TimeInForce::GTC, collect) == BookStatus::Ok);

    // FOK requiring 50 at >= 9900 must fail atomically with zero trades emitted.
    L3_CHECK(book.add_order(12, Side::Sell, 9900, 50, TimeInForce::FOK, collect) == BookStatus::UnfilledFok);
    L3_CHECK(trades.empty());
    L3_CHECK(book.best_bid() == 10000 && book.best_bid_quantity() == 20);

    // IOC fills 20 at 10000 and drops remaining 15 without resting on ask side.
    L3_CHECK(book.add_order(13, Side::Sell, 10000, 35, TimeInForce::IOC, collect) == BookStatus::Ok);
    L3_CHECK(trades.size() == 1);
    L3_CHECK(trades[0].resting_order_id == 10 && trades[0].quantity == 20);
    L3_CHECK(book.best_ask() == kInvalidPrice);
    L3_CHECK(book.best_bid() == 9900 && book.best_bid_quantity() == 20);

    // FOK exact fit succeeds cleanly.
    L3_CHECK(book.add_order(14, Side::Sell, 9900, 20, TimeInForce::FOK, collect) == BookStatus::Ok);
    L3_CHECK(trades.size() == 2);
    L3_CHECK(book.active_order_count() == 0);
    L3_CHECK(book.verify_invariants());
}

void test_cancel_reduce_replace_and_rejections() {
    OrderBook book(4);
    std::vector<TradeEvent> trades;
    auto collect = [&](const TradeEvent& t) { trades.push_back(t); };

    // Edge rejections
    L3_CHECK(book.add_order(1, Side::Buy, 10000, 0, TimeInForce::GTC, collect) == BookStatus::RejectedInvalidQty);
    L3_CHECK(book.add_order(1, Side::Buy, 0, 10, TimeInForce::GTC, collect) == BookStatus::RejectedInvalidPrice);
    L3_CHECK(book.add_order(1, Side::Buy, kInvalidPrice, 10, TimeInForce::GTC, collect) == BookStatus::RejectedInvalidPrice);

    // Fill slab pool to capacity=4.
    L3_CHECK(book.add_order(1, Side::Buy, 10000, 10) == BookStatus::Ok);
    L3_CHECK(book.add_order(2, Side::Buy, 10000, 20) == BookStatus::Ok);
    L3_CHECK(book.add_order(3, Side::Buy, 10000, 30) == BookStatus::Ok);
    L3_CHECK(book.add_order(4, Side::Sell, 10500, 10) == BookStatus::Ok);
    L3_CHECK(book.add_order(4, Side::Sell, 10500, 10) == BookStatus::RejectedDuplicateId);
    L3_CHECK(book.add_order(5, Side::Buy, 10100, 10) == BookStatus::RejectedPoolFull);

    // Crossing GTC order that fully sweeps resting order 4 succeeds even at full pool.
    L3_CHECK(book.add_order(5, Side::Buy, 10500, 10, TimeInForce::GTC, collect) == BookStatus::Ok);
    L3_CHECK(trades.size() == 1 && trades[0].resting_order_id == 4);
    L3_CHECK(book.active_order_count() == 3);

    // Partial reduce preserves FIFO priority in middle (order 2 reduced 20 -> 5).
    L3_CHECK(book.reduce_order(2, 15) == BookStatus::Ok);
    L3_CHECK(book.best_bid_quantity() == 10 + 5 + 30);

    // Replace same ID + same price + smaller qty keeps order 2 ahead of order 3.
    L3_CHECK(book.replace_order(2, 2, 10000, 4, collect) == BookStatus::Ok);
    // Aggressive sell for 12 hits order 1 (10) then order 2 (2 out of 4), not order 3.
    L3_CHECK(book.add_order(6, Side::Sell, 10000, 12, TimeInForce::IOC, collect) == BookStatus::Ok);
    L3_CHECK(trades.size() == 3);
    L3_CHECK(trades[1].resting_order_id == 1 && trades[1].quantity == 10);
    L3_CHECK(trades[2].resting_order_id == 2 && trades[2].quantity == 2);

    // Replace order 3 to cross or re-price, then cancel remaining.
    L3_CHECK(book.replace_order(3, 30, 10200, 25, collect) == BookStatus::Ok);
    L3_CHECK(book.cancel_order(3) == BookStatus::NotFound);
    L3_CHECK(book.best_bid() == 10200);
    L3_CHECK(book.cancel_order(30) == BookStatus::Ok);
    L3_CHECK(book.cancel_order(2) == BookStatus::Ok);
    L3_CHECK(book.active_order_count() == 0);
    L3_CHECK(book.verify_invariants());
}

} // namespace

int main() {
    test_flat_order_map_churn();
    test_fifo_priority_and_sweep();
    test_ioc_and_fok_semantics();
    test_cancel_reduce_replace_and_rejections();
    std::cout << "All L3 OrderBook unit tests passed." << std::endl;
    return 0;
}
