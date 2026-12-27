# l3-orderbook

[![CI](https://github.com/subwaycookiecrunch/l3-orderbook/actions/workflows/ci.yml/badge.svg)](https://github.com/subwaycookiecrunch/l3-orderbook/actions/workflows/ci.yml)

Deterministic C++20 Level-3 limit order book matching engine and zero-copy NASDAQ ITCH 5.0 wire protocol decoder, built for predictable tail latency without hot-path heap allocations.

## Design Highlights

- **Zero-Allocation Hot Path (`SlabPool<OrderNode>`)**: Pre-allocated contiguous node pool managed via an intrusive free list with 32-bit `PoolIndex` handles (`kNullIndex = UINT32_MAX`), avoiding per-order `malloc`/`free` jitter.
- **Intrusive FIFO Queues + `.back()` BBO Price Ladder (`PriceLadder`)**: Price levels are kept in contiguous sorted storage with the inside price (`best_bid` for bids, `best_ask` for asks) always at `.back()`, making BBO lookups and inside-level exhaustions `O(1)` (`pop_back()`) without element shifting. Each price level embeds a doubly-linked intrusive FIFO queue for `O(1)` middle cancel and tail insert.
- **Tombstone-Free `O(1)` Order Lookup (`FlatOrderMap`)**: Power-of-2 open-addressed hash table using SplitMix64 mixing and linear-probing backward-shift deletion so sustained cancel/replace churn never accumulates tombstones.
- **Safe Big-Endian NASDAQ ITCH 5.0 Codec (`itch5.hpp`)**: Bounds-checked decoder over `std::span<const std::byte>` supporting `A`, `F`, `E`, `C`, `X`, `D`, and `U` messages plus `uint16_be`-framed stream replay without unaligned pointer casts or strict-aliasing UB.
- **Full Correctness & Determinism Tooling**:
  - `OrderBook::verify_invariants()`: audits sortedness, uncrossed BBO, forward/backward FIFO link integrity, exact `order_count` / `total_quantity` sums, hash map bijectivity, and zero slab leaks.
  - `test_differential_oracle`: cross-checks 200,000 randomized operations (GTC, IOC, FOK, partial cancel `'X'`, cancel `'D'`, replace `'U'`, duplicate/invalid rejections) step-by-step against a naive STL reference model.
  - `OrderBook::state_hash()`: FNV-1a canonical digest over all resting levels and FIFO orders for deterministic feed replay checks.

## Building & Testing

```bash
# Release build + CTest + latency benchmark
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/benchmark_l3

# ASan + UBSan verification
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DENABLE_ASAN_UBSAN=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

Compiles cleanly under `-Wall -Wextra -Werror -Wpedantic -Wconversion -Wsign-conversion` (Clang/GCC) and `/W4 /WX` (MSVC).

## Benchmarks

Measured in Release (`-O3`, AppleClang 21.0.0, Apple Silicon `arm64`) over 400,000 mixed Add/Cancel/Match operations (40k warmup + 360k measured across 64-op batches) comparing `l3::OrderBook` against an STL `std::map` + `std::list` + `std::unordered_map` baseline on the identical workload:

| Workload | min | p50 | p95 | p99 | p99.9 | max | Throughput |
|---|---:|---:|---:|---:|---:|---:|---:|
| `l3::OrderBook` (Slab + FlatMap + Ladder) | 28.6 ns | 39.7 ns | 53.4 ns | 57.3 ns | 78.1 ns | 287.1 ns | 23.71 M ops/sec |
| STL Baseline (`map` + `list` + `unordered_map`) | 40.4 ns | 60.5 ns | 72.3 ns | 86.6 ns | 169.9 ns | 3600.3 ns | 16.06 M ops/sec |

- **Speedup vs STL baseline**: `1.48x` overall throughput, `2.2x` lower `p99.9` tail latency, and `12.5x` lower worst-case spike (`287.1 ns` vs `3600.3 ns`).
- **End-to-end NASDAQ ITCH 5.0 wire replay** (`400,000` framed binary messages, `11.89 MiB`): `32.97 M msgs/sec` decoded and applied.

## Repository Layout

```text
include/l3/
  types.hpp           Core fixed-point price/qty aliases, TIF, and TradeEvent types
  slab_pool.hpp       Fixed-capacity intrusive slab allocator with 32-bit handles
  flat_order_map.hpp  Open-addressed order-ID map with backward-shift deletion
  order_book.hpp      L3 PriceLadder, OrderBook matching engine, invariants, state hash
  itch5.hpp           Zero-copy big-endian ITCH 5.0 decoder, encoder, and feed adapter
  stats.hpp           Latency percentile helper (p50/p95/p99/p99.9)
tests/
  test_order_book.cpp         Unit tests for FIFO, IOC/FOK, replace, and slab exhaustion
  test_itch5.cpp              Round-trip wire codec, malformed input, and replay tests
  test_differential_oracle.cpp 200k-op differential fuzz against naive STL reference book
benchmarks/
  benchmark_l3.cpp            Tail latency, STL baseline comparison, and wire replay bench
```

## License

MIT
