#include "l3/itch5.hpp"
#include "l3/order_book.hpp"
#include "l3/stats.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <iostream>
#include <list>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

using namespace l3;

namespace {

class StlBaselineBook {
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

public:
    template<typename OnTrade>
    void add_order(OrderId id, Side side, Price price, Quantity qty, OnTrade&& on_trade) {
        Quantity rem = qty;
        if (side == Side::Buy) {
            while (rem > 0 && !asks_.empty()) {
                auto lvl = asks_.begin();
                if (price < lvl->first) break;
                while (rem > 0 && !lvl->second.empty()) {
                    auto& f = lvl->second.front();
                    const Quantity fill = std::min(rem, f.qty);
                    on_trade(TradeEvent{f.id, id, lvl->first, fill, side});
                    rem -= fill;
                    if (fill == f.qty) {
                        index_.erase(f.id);
                        lvl->second.pop_front();
                    } else {
                        f.qty -= fill;
                    }
                }
                if (lvl->second.empty()) asks_.erase(lvl);
            }
        } else {
            while (rem > 0 && !bids_.empty()) {
                auto lvl = bids_.begin();
                if (price > lvl->first) break;
                while (rem > 0 && !lvl->second.empty()) {
                    auto& f = lvl->second.front();
                    const Quantity fill = std::min(rem, f.qty);
                    on_trade(TradeEvent{f.id, id, lvl->first, fill, side});
                    rem -= fill;
                    if (fill == f.qty) {
                        index_.erase(f.id);
                        lvl->second.pop_front();
                    } else {
                        f.qty -= fill;
                    }
                }
                if (lvl->second.empty()) bids_.erase(lvl);
            }
        }
        if (rem > 0) {
            if (side == Side::Buy) {
                auto& lst = bids_[price];
                lst.push_back(Entry{id, side, price, rem});
                index_[id] = Locator{side, price, std::prev(lst.end())};
            } else {
                auto& lst = asks_[price];
                lst.push_back(Entry{id, side, price, rem});
                index_[id] = Locator{side, price, std::prev(lst.end())};
            }
        }
    }

    void cancel_order(OrderId id) {
        auto it = index_.find(id);
        if (it == index_.end()) return;
        const auto loc = it->second;
        if (loc.side == Side::Buy) {
            auto lvl = bids_.find(loc.price);
            lvl->second.erase(loc.it);
            if (lvl->second.empty()) bids_.erase(lvl);
        } else {
            auto lvl = asks_.find(loc.price);
            lvl->second.erase(loc.it);
            if (lvl->second.empty()) asks_.erase(lvl);
        }
        index_.erase(it);
    }

    [[nodiscard]] Price best_bid() const { return bids_.empty() ? kInvalidPrice : bids_.begin()->first; }
};

struct WorkloadOp {
    enum Kind : std::uint8_t { Add = 0, Cancel = 1 };
    Kind kind{Add};
    OrderId id{0};
    Side side{Side::Buy};
    Price price{0};
    Quantity qty{0};
};

std::vector<WorkloadOp> generate_workload(std::size_t count) {
    std::mt19937_64 rng(0xB34C4A11ULL);
    std::vector<WorkloadOp> ops;
    ops.reserve(count);
    std::vector<OrderId> active_approx;
    active_approx.reserve(count);
    OrderId next_id = 1;

    for (std::size_t i = 0; i < count; ++i) {
        const bool do_cancel = !active_approx.empty() && ((rng() % 10) < 4);
        if (do_cancel && active_approx.size() > 200) {
            const std::size_t pick = rng() % active_approx.size();
            const OrderId target = active_approx[pick];
            active_approx[pick] = active_approx.back();
            active_approx.pop_back();
            ops.push_back(WorkloadOp{WorkloadOp::Cancel, target, Side::Buy, 0, 0});
        } else {
            const Side side = ((rng() & 1ULL) == 0) ? Side::Buy : Side::Sell;
            // Tight spread centered around 10000 with 15% crossing orders.
            const std::uint64_t offset = rng() % 40;
            const Price price = (side == Side::Buy)
                                    ? (9990 + (offset < 6 ? 25 : offset))
                                    : (10005 + (offset < 6 ? 0 : offset));
            const Quantity qty = 5 + (rng() % 50);
            const OrderId id = next_id++;
            active_approx.push_back(id);
            ops.push_back(WorkloadOp{WorkloadOp::Add, id, side, price, qty});
        }
    }
    return ops;
}

void print_row(const char* name, const LatencyStats& s, double throughput_mops) {
    std::cout << std::left << std::setw(34) << name
              << std::right << std::fixed << std::setprecision(1)
              << std::setw(9) << s.min_ns
              << std::setw(9) << s.p50_ns
              << std::setw(9) << s.p95_ns
              << std::setw(9) << s.p99_ns
              << std::setw(9) << s.p999_ns
              << std::setw(10) << s.max_ns
              << std::setprecision(2)
              << std::setw(11) << throughput_mops << " M/s\n";
}

template<typename StepFn>
std::pair<LatencyStats, double> measure_batched(const std::vector<WorkloadOp>& ops,
                                                std::size_t warmup_ops,
                                                std::size_t batch,
                                                StepFn&& fn) {
    for (std::size_t i = 0; i < warmup_ops; ++i) {
        fn(ops[i]);
    }

    const std::size_t measured_count = ops.size() - warmup_ops;
    const std::size_t num_batches = measured_count / batch;
    std::vector<double> samples_ns;
    samples_ns.reserve(num_batches);

    const auto total_t0 = std::chrono::steady_clock::now();
    for (std::size_t b = 0; b < num_batches; ++b) {
        const std::size_t base = warmup_ops + b * batch;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t k = 0; k < batch; ++k) {
            fn(ops[base + k]);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
        samples_ns.push_back(ns / static_cast<double>(batch));
    }
    const auto total_t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(total_t1 - total_t0).count();
    const double mops = static_cast<double>(num_batches * batch) / (secs * 1e6);

    return {compute_latency_stats(samples_ns), mops};
}

} // namespace

int main() {
    constexpr std::size_t kTotalOps = 400000;
    constexpr std::size_t kWarmup = 40000;
    constexpr std::size_t kBatch = 64;

    const auto ops = generate_workload(kTotalOps);

    std::cout << "=== L3 OrderBook & ITCH 5.0 Latency Benchmark ===\n\n";
    std::cout << std::left << std::setw(34) << "Workload (ns/op, batched x64)"
              << std::right
              << std::setw(9) << "min"
              << std::setw(9) << "p50"
              << std::setw(9) << "p95"
              << std::setw(9) << "p99"
              << std::setw(9) << "p99.9"
              << std::setw(10) << "max"
              << std::setw(15) << "Throughput"
              << '\n';
    std::cout << std::string(104, '-') << '\n';

    std::uint64_t l3_sink = 0;
    OrderBook l3_book(524288, 2048);
    auto l3_res = measure_batched(ops, kWarmup, kBatch, [&](const WorkloadOp& op) {
        if (op.kind == WorkloadOp::Add) {
            (void)l3_book.add_order(op.id, op.side, op.price, op.qty, TimeInForce::GTC,
                                    [&](const TradeEvent& t) { l3_sink += t.quantity; });
        } else {
            (void)l3_book.cancel_order(op.id);
        }
        l3_sink ^= l3_book.best_bid();
    });
    print_row("l3::OrderBook (Slab+Flat+Ladder)", l3_res.first, l3_res.second);

    std::uint64_t stl_sink = 0;
    StlBaselineBook stl_book;
    auto stl_res = measure_batched(ops, kWarmup, kBatch, [&](const WorkloadOp& op) {
        if (op.kind == WorkloadOp::Add) {
            stl_book.add_order(op.id, op.side, op.price, op.qty,
                               [&](const TradeEvent& t) { stl_sink += t.quantity; });
        } else {
            stl_book.cancel_order(op.id);
        }
        stl_sink ^= stl_book.best_bid();
    });
    print_row("STL Baseline (map+list+umap)", stl_res.first, stl_res.second);

    // End-to-end framed NASDAQ ITCH 5.0 wire stream decode + apply benchmark.
    std::vector<std::byte> wire;
    wire.reserve(kTotalOps * 40);
    std::array<char, 8> sym{'A', 'A', 'P', 'L', ' ', ' ', ' ', ' '};
    for (const auto& op : ops) {
        if (op.kind == WorkloadOp::Add) {
            itch5::AddOrderMsg m{};
            m.order_ref = op.id;
            m.side = op.side;
            m.shares = static_cast<std::uint32_t>(op.qty);
            m.stock = sym;
            m.price = static_cast<std::uint32_t>(op.price);
            itch5::append_framed_message(m, wire);
        } else {
            itch5::OrderDeleteMsg d{};
            d.order_ref = op.id;
            itch5::append_framed_message(d, wire);
        }
    }

    OrderBook feed_book(524288, 2048);
    std::uint64_t feed_trades = 0;
    const auto f0 = std::chrono::steady_clock::now();
    const auto decode_st = itch5::decode_framed_stream(wire, [&](const itch5::ItchMessage& m) {
        (void)itch5::apply_message(feed_book, m, [&](const TradeEvent& t) {
            feed_trades += t.quantity;
        });
    });
    const auto f1 = std::chrono::steady_clock::now();
    const double feed_secs = std::chrono::duration<double>(f1 - f0).count();
    const double feed_mops = static_cast<double>(kTotalOps) / (feed_secs * 1e6);

    std::cout << "\nSpeedup vs STL Baseline: "
              << std::setprecision(2) << (l3_res.second / stl_res.second) << "x\n";
    std::cout << "ITCH 5.0 Decode + Apply (" << kTotalOps << " wire frames, "
              << (static_cast<double>(wire.size()) / (1024.0 * 1024.0)) << " MiB): "
              << feed_mops << " M msgs/sec"
              << (decode_st == itch5::DecodeStatus::Ok ? "" : " [DECODE ERR]") << "\n";
    std::cout << "Checksums (sink parity): l3=" << l3_sink
              << ", stl=" << stl_sink
              << ", feed_qty=" << feed_trades << "\n";
    return 0;
}
