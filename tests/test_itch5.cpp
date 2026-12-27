#include "l3/itch5.hpp"
#include "test_common.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace l3;
using namespace l3::itch5;

namespace {

std::array<char, 8> make_symbol(const char* s) {
    std::array<char, 8> out{};
    out.fill(' ');
    for (std::size_t i = 0; i < 8 && s[i] != '\0'; ++i) {
        out[i] = s[i];
    }
    return out;
}

void test_round_trip_all_message_types() {
    std::vector<ItchMessage> inputs;

    AddOrderMsg add_a{};
    add_a.stock_locate = 12;
    add_a.tracking_number = 34;
    add_a.timestamp = 0x123456789ABCULL;
    add_a.order_ref = 100001ULL;
    add_a.side = Side::Buy;
    add_a.shares = 500;
    add_a.stock = make_symbol("AAPL");
    add_a.price = 1852500;
    inputs.push_back(add_a);

    AddOrderMsg add_f = add_a;
    add_f.order_ref = 100002ULL;
    add_f.side = Side::Sell;
    add_f.price = 1855000;
    add_f.has_attribution = true;
    add_f.attribution = {'N', 'S', 'D', 'Q'};
    inputs.push_back(add_f);

    OrderExecutedMsg exec_e{};
    exec_e.stock_locate = 12;
    exec_e.timestamp = 0x123456789C00ULL;
    exec_e.order_ref = 100001ULL;
    exec_e.executed_shares = 200;
    exec_e.match_number = 9001ULL;
    inputs.push_back(exec_e);

    OrderExecutedMsg exec_c = exec_e;
    exec_c.has_price = true;
    exec_c.printable = false;
    exec_c.execution_price = 1852000;
    exec_c.executed_shares = 100;
    exec_c.match_number = 9002ULL;
    inputs.push_back(exec_c);

    OrderCancelMsg cancel_x{};
    cancel_x.stock_locate = 12;
    cancel_x.timestamp = 0x123456789D00ULL;
    cancel_x.order_ref = 100001ULL;
    cancel_x.cancelled_shares = 50;
    inputs.push_back(cancel_x);

    OrderReplaceMsg repl_u{};
    repl_u.stock_locate = 12;
    repl_u.timestamp = 0x123456789E00ULL;
    repl_u.orig_order_ref = 100002ULL;
    repl_u.new_order_ref = 100003ULL;
    repl_u.shares = 400;
    repl_u.price = 1854000;
    inputs.push_back(repl_u);

    OrderDeleteMsg del_d{};
    del_d.stock_locate = 12;
    del_d.timestamp = 0x123456789F00ULL;
    del_d.order_ref = 100001ULL;
    inputs.push_back(del_d);

    std::vector<std::byte> wire;
    for (const auto& m : inputs) {
        append_framed_message(m, wire);
    }

    std::vector<ItchMessage> decoded;
    const DecodeStatus status = decode_framed_stream(
        wire, [&](const ItchMessage& msg) { decoded.push_back(msg); });
    L3_CHECK(status == DecodeStatus::Ok);
    L3_CHECK(decoded.size() == inputs.size());

    const auto& d_add = std::get<AddOrderMsg>(decoded[0]);
    L3_CHECK(d_add.stock_locate == 12 && d_add.tracking_number == 34);
    L3_CHECK(d_add.timestamp == 0x123456789ABCULL && d_add.order_ref == 100001ULL);
    L3_CHECK(d_add.side == Side::Buy && d_add.shares == 500 && d_add.price == 1852500);
    L3_CHECK(d_add.stock == make_symbol("AAPL"));

    const auto& d_mpid = std::get<AddOrderMsg>(decoded[1]);
    const std::array<char, 4> expected_mpid{'N', 'S', 'D', 'Q'};
    L3_CHECK(d_mpid.has_attribution && d_mpid.attribution == expected_mpid);

    const auto& d_exec_c = std::get<OrderExecutedMsg>(decoded[3]);
    L3_CHECK(d_exec_c.has_price && !d_exec_c.printable && d_exec_c.execution_price == 1852000);

    const auto& d_rep = std::get<OrderReplaceMsg>(decoded[5]);
    L3_CHECK(d_rep.orig_order_ref == 100002ULL && d_rep.new_order_ref == 100003ULL && d_rep.price == 1854000);
}

void test_malformed_and_truncated_buffers() {
    ItchMessage out{};
    std::size_t consumed = 0;

    std::vector<std::byte> empty;
    L3_CHECK(decode_one(empty, out, consumed) == DecodeStatus::NeedMoreData);

    std::vector<std::byte> bad_type{std::byte{'Z'}, std::byte{0}};
    L3_CHECK(decode_one(bad_type, out, consumed) == DecodeStatus::UnknownMessage);

    std::vector<std::byte> truncated{std::byte{'D'}, std::byte{0}, std::byte{1}};
    L3_CHECK(decode_one(truncated, out, consumed) == DecodeStatus::NeedMoreData);

    // Build an AddOrder frame and corrupt side byte to 'Q'.
    std::vector<std::byte> bad_side;
    AddOrderMsg msg{};
    msg.order_ref = 7;
    msg.side = Side::Buy;
    msg.shares = 10;
    msg.price = 100;
    encode_message(msg, bad_side);
    bad_side[19] = std::byte{'Q'};
    L3_CHECK(decode_one(bad_side, out, consumed) == DecodeStatus::InvalidField);
}

void test_deterministic_feed_replay() {
    std::vector<std::byte> wire;
    const auto sym = make_symbol("SPY");

    for (std::uint64_t i = 1; i <= 500; ++i) {
        AddOrderMsg a{};
        a.order_ref = i;
        a.side = (i % 2 == 0) ? Side::Buy : Side::Sell;
        a.shares = static_cast<std::uint32_t>(10 + (i % 25));
        a.stock = sym;
        a.price = static_cast<std::uint32_t>((i % 2 == 0) ? (40000 - (i % 20)) : (40010 + (i % 20)));
        append_framed_message(a, wire);

        if (i % 5 == 0 && i > 5) {
            OrderExecutedMsg e{};
            e.order_ref = i - 3;
            e.executed_shares = 5;
            e.match_number = i;
            append_framed_message(e, wire);
        }
        if (i % 7 == 0 && i > 10) {
            OrderCancelMsg x{};
            x.order_ref = i - 4;
            x.cancelled_shares = 3;
            append_framed_message(x, wire);
        }
        if (i % 11 == 0 && i > 12) {
            OrderDeleteMsg d{};
            d.order_ref = i - 6;
            append_framed_message(d, wire);
        }
    }

    auto replay = [&]() -> std::uint64_t {
        OrderBook book(2048);
        std::size_t trade_count = 0;
        const DecodeStatus st = decode_framed_stream(wire, [&](const ItchMessage& m) {
            (void)apply_message(book, m, [&](const TradeEvent&) { ++trade_count; });
        });
        L3_CHECK(st == DecodeStatus::Ok);
        std::string err;
        L3_CHECK(book.verify_invariants(&err));
        return book.state_hash() ^ trade_count;
    };

    const std::uint64_t h1 = replay();
    const std::uint64_t h2 = replay();
    L3_CHECK(h1 == h2);
}

} // namespace

int main() {
    test_round_trip_all_message_types();
    test_malformed_and_truncated_buffers();
    test_deterministic_feed_replay();
    std::cout << "All ITCH 5.0 decoder & replay tests passed." << std::endl;
    return 0;
}
