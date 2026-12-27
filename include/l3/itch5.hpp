#pragma once

#include "order_book.hpp"
#include "types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

namespace l3::itch5 {

enum class DecodeStatus : std::uint8_t {
    Ok = 0,
    NeedMoreData = 1,
    UnknownMessage = 2,
    InvalidField = 3,
};

struct AddOrderMsg {
    std::uint16_t stock_locate{0};
    std::uint16_t tracking_number{0};
    Timestamp timestamp{0};
    OrderId order_ref{0};
    Side side{Side::Buy};
    std::uint32_t shares{0};
    std::array<char, 8> stock{};
    std::uint32_t price{0}; // Fixed-point 1e-4 units
    std::array<char, 4> attribution{};
    bool has_attribution{false};
};

struct OrderExecutedMsg {
    std::uint16_t stock_locate{0};
    std::uint16_t tracking_number{0};
    Timestamp timestamp{0};
    OrderId order_ref{0};
    std::uint32_t executed_shares{0};
    std::uint64_t match_number{0};
    bool has_price{false};
    bool printable{true};
    std::uint32_t execution_price{0};
};

struct OrderCancelMsg {
    std::uint16_t stock_locate{0};
    std::uint16_t tracking_number{0};
    Timestamp timestamp{0};
    OrderId order_ref{0};
    std::uint32_t cancelled_shares{0};
};

struct OrderDeleteMsg {
    std::uint16_t stock_locate{0};
    std::uint16_t tracking_number{0};
    Timestamp timestamp{0};
    OrderId order_ref{0};
};

struct OrderReplaceMsg {
    std::uint16_t stock_locate{0};
    std::uint16_t tracking_number{0};
    Timestamp timestamp{0};
    OrderId orig_order_ref{0};
    OrderId new_order_ref{0};
    std::uint32_t shares{0};
    std::uint32_t price{0};
};

using ItchMessage = std::variant<
    AddOrderMsg,
    OrderExecutedMsg,
    OrderCancelMsg,
    OrderDeleteMsg,
    OrderReplaceMsg>;

namespace detail {

[[nodiscard]] inline std::uint8_t byte_u8(const std::byte* p, std::size_t off) noexcept {
    return std::to_integer<std::uint8_t>(p[off]);
}

[[nodiscard]] inline std::uint16_t read_be16(const std::byte* p) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(byte_u8(p, 0)) << 8) |
        static_cast<std::uint16_t>(byte_u8(p, 1)));
}

[[nodiscard]] inline std::uint32_t read_be32(const std::byte* p) noexcept {
    return (static_cast<std::uint32_t>(byte_u8(p, 0)) << 24) |
           (static_cast<std::uint32_t>(byte_u8(p, 1)) << 16) |
           (static_cast<std::uint32_t>(byte_u8(p, 2)) << 8) |
           static_cast<std::uint32_t>(byte_u8(p, 3));
}

[[nodiscard]] inline std::uint64_t read_be48(const std::byte* p) noexcept {
    return (static_cast<std::uint64_t>(byte_u8(p, 0)) << 40) |
           (static_cast<std::uint64_t>(byte_u8(p, 1)) << 32) |
           (static_cast<std::uint64_t>(byte_u8(p, 2)) << 24) |
           (static_cast<std::uint64_t>(byte_u8(p, 3)) << 16) |
           (static_cast<std::uint64_t>(byte_u8(p, 4)) << 8) |
           static_cast<std::uint64_t>(byte_u8(p, 5));
}

[[nodiscard]] inline std::uint64_t read_be64(const std::byte* p) noexcept {
    return (static_cast<std::uint64_t>(byte_u8(p, 0)) << 56) |
           (static_cast<std::uint64_t>(byte_u8(p, 1)) << 48) |
           (static_cast<std::uint64_t>(byte_u8(p, 2)) << 40) |
           (static_cast<std::uint64_t>(byte_u8(p, 3)) << 32) |
           (static_cast<std::uint64_t>(byte_u8(p, 4)) << 24) |
           (static_cast<std::uint64_t>(byte_u8(p, 5)) << 16) |
           (static_cast<std::uint64_t>(byte_u8(p, 6)) << 8) |
           static_cast<std::uint64_t>(byte_u8(p, 7));
}

inline void write_be16(std::vector<std::byte>& out, std::uint16_t v) {
    out.push_back(static_cast<std::byte>((v >> 8) & 0xFFU));
    out.push_back(static_cast<std::byte>(v & 0xFFU));
}

inline void write_be32(std::vector<std::byte>& out, std::uint32_t v) {
    out.push_back(static_cast<std::byte>((v >> 24) & 0xFFU));
    out.push_back(static_cast<std::byte>((v >> 16) & 0xFFU));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xFFU));
    out.push_back(static_cast<std::byte>(v & 0xFFU));
}

inline void write_be48(std::vector<std::byte>& out, std::uint64_t v) {
    for (unsigned shift = 40;; shift -= 8) {
        out.push_back(static_cast<std::byte>((v >> shift) & 0xFFU));
        if (shift == 0) {
            break;
        }
    }
}

inline void write_be64(std::vector<std::byte>& out, std::uint64_t v) {
    for (unsigned shift = 56;; shift -= 8) {
        out.push_back(static_cast<std::byte>((v >> shift) & 0xFFU));
        if (shift == 0) {
            break;
        }
    }
}

template<std::size_t N>
inline void read_chars(const std::byte* p, std::array<char, N>& dst) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
        dst[i] = static_cast<char>(byte_u8(p, i));
    }
}

template<std::size_t N>
inline void write_chars(std::vector<std::byte>& out, const std::array<char, N>& src) {
    for (std::size_t i = 0; i < N; ++i) {
        out.push_back(static_cast<std::byte>(static_cast<unsigned char>(src[i])));
    }
}

inline void write_header(std::vector<std::byte>& out, char msg_type,
                         std::uint16_t stock_locate, std::uint16_t tracking, Timestamp ts) {
    out.push_back(static_cast<std::byte>(static_cast<unsigned char>(msg_type)));
    write_be16(out, stock_locate);
    write_be16(out, tracking);
    write_be48(out, ts);
}

} // namespace detail

// Exact NASDAQ TotalView-ITCH 5.0 wire sizes for order lifecycle messages.
[[nodiscard]] inline std::size_t expected_message_size(char type) noexcept {
    switch (type) {
        case 'A': return 36;
        case 'F': return 40;
        case 'E': return 31;
        case 'C': return 36;
        case 'X': return 23;
        case 'D': return 19;
        case 'U': return 35;
        default: return 0;
    }
}

[[nodiscard]] inline DecodeStatus decode_one(std::span<const std::byte> data,
                                             ItchMessage& out,
                                             std::size_t& bytes_consumed) noexcept {
    bytes_consumed = 0;
    if (data.empty()) {
        return DecodeStatus::NeedMoreData;
    }
    const char type = static_cast<char>(detail::byte_u8(data.data(), 0));
    const std::size_t msg_size = expected_message_size(type);
    if (msg_size == 0) {
        return DecodeStatus::UnknownMessage;
    }
    if (data.size() < msg_size) {
        return DecodeStatus::NeedMoreData;
    }

    const std::byte* p = data.data();
    const std::uint16_t locate = detail::read_be16(p + 1);
    const std::uint16_t tracking = detail::read_be16(p + 3);
    const Timestamp ts = detail::read_be48(p + 5);

    switch (type) {
        case 'A':
        case 'F': {
            const char side_ch = static_cast<char>(detail::byte_u8(p, 19));
            if (side_ch != 'B' && side_ch != 'S') {
                return DecodeStatus::InvalidField;
            }
            AddOrderMsg msg{};
            msg.stock_locate = locate;
            msg.tracking_number = tracking;
            msg.timestamp = ts;
            msg.order_ref = detail::read_be64(p + 11);
            msg.side = (side_ch == 'B') ? Side::Buy : Side::Sell;
            msg.shares = detail::read_be32(p + 20);
            detail::read_chars(p + 24, msg.stock);
            msg.price = detail::read_be32(p + 32);
            if (type == 'F') {
                msg.has_attribution = true;
                detail::read_chars(p + 36, msg.attribution);
            }
            out = msg;
            break;
        }
        case 'E':
        case 'C': {
            OrderExecutedMsg msg{};
            msg.stock_locate = locate;
            msg.tracking_number = tracking;
            msg.timestamp = ts;
            msg.order_ref = detail::read_be64(p + 11);
            msg.executed_shares = detail::read_be32(p + 19);
            msg.match_number = detail::read_be64(p + 23);
            if (type == 'C') {
                const char print_ch = static_cast<char>(detail::byte_u8(p, 31));
                if (print_ch != 'Y' && print_ch != 'N') {
                    return DecodeStatus::InvalidField;
                }
                msg.has_price = true;
                msg.printable = (print_ch == 'Y');
                msg.execution_price = detail::read_be32(p + 32);
            }
            out = msg;
            break;
        }
        case 'X': {
            OrderCancelMsg msg{};
            msg.stock_locate = locate;
            msg.tracking_number = tracking;
            msg.timestamp = ts;
            msg.order_ref = detail::read_be64(p + 11);
            msg.cancelled_shares = detail::read_be32(p + 19);
            out = msg;
            break;
        }
        case 'D': {
            OrderDeleteMsg msg{};
            msg.stock_locate = locate;
            msg.tracking_number = tracking;
            msg.timestamp = ts;
            msg.order_ref = detail::read_be64(p + 11);
            out = msg;
            break;
        }
        case 'U': {
            OrderReplaceMsg msg{};
            msg.stock_locate = locate;
            msg.tracking_number = tracking;
            msg.timestamp = ts;
            msg.orig_order_ref = detail::read_be64(p + 11);
            msg.new_order_ref = detail::read_be64(p + 19);
            msg.shares = detail::read_be32(p + 27);
            msg.price = detail::read_be32(p + 31);
            out = msg;
            break;
        }
        default:
            return DecodeStatus::UnknownMessage;
    }

    bytes_consumed = msg_size;
    return DecodeStatus::Ok;
}

inline void encode_message(const ItchMessage& msg, std::vector<std::byte>& out) {
    if (const auto* a = std::get_if<AddOrderMsg>(&msg)) {
        const char tag = a->has_attribution ? 'F' : 'A';
        detail::write_header(out, tag, a->stock_locate, a->tracking_number, a->timestamp);
        detail::write_be64(out, a->order_ref);
        out.push_back(static_cast<std::byte>(a->side == Side::Buy ? 'B' : 'S'));
        detail::write_be32(out, a->shares);
        detail::write_chars(out, a->stock);
        detail::write_be32(out, a->price);
        if (a->has_attribution) {
            detail::write_chars(out, a->attribution);
        }
    } else if (const auto* e = std::get_if<OrderExecutedMsg>(&msg)) {
        const char tag = e->has_price ? 'C' : 'E';
        detail::write_header(out, tag, e->stock_locate, e->tracking_number, e->timestamp);
        detail::write_be64(out, e->order_ref);
        detail::write_be32(out, e->executed_shares);
        detail::write_be64(out, e->match_number);
        if (e->has_price) {
            out.push_back(static_cast<std::byte>(e->printable ? 'Y' : 'N'));
            detail::write_be32(out, e->execution_price);
        }
    } else if (const auto* x = std::get_if<OrderCancelMsg>(&msg)) {
        detail::write_header(out, 'X', x->stock_locate, x->tracking_number, x->timestamp);
        detail::write_be64(out, x->order_ref);
        detail::write_be32(out, x->cancelled_shares);
    } else if (const auto* d = std::get_if<OrderDeleteMsg>(&msg)) {
        detail::write_header(out, 'D', d->stock_locate, d->tracking_number, d->timestamp);
        detail::write_be64(out, d->order_ref);
    } else if (const auto* u = std::get_if<OrderReplaceMsg>(&msg)) {
        detail::write_header(out, 'U', u->stock_locate, u->tracking_number, u->timestamp);
        detail::write_be64(out, u->orig_order_ref);
        detail::write_be64(out, u->new_order_ref);
        detail::write_be32(out, u->shares);
        detail::write_be32(out, u->price);
    }
}

inline void append_framed_message(const ItchMessage& msg, std::vector<std::byte>& out) {
    const std::size_t len_pos = out.size();
    detail::write_be16(out, 0);
    const std::size_t payload_start = out.size();
    encode_message(msg, out);
    const std::uint16_t payload_len = static_cast<std::uint16_t>(out.size() - payload_start);
    out[len_pos] = static_cast<std::byte>((payload_len >> 8) & 0xFFU);
    out[len_pos + 1] = static_cast<std::byte>(payload_len & 0xFFU);
}

template<typename OnMessage>
[[nodiscard]] inline DecodeStatus decode_framed_stream(std::span<const std::byte> stream,
                                                       OnMessage&& on_message) {
    std::size_t offset = 0;
    while (offset < stream.size()) {
        if (stream.size() - offset < 2) {
            return DecodeStatus::NeedMoreData;
        }
        const std::size_t frame_len = detail::read_be16(stream.data() + offset);
        offset += 2;
        if (frame_len == 0) {
            return DecodeStatus::InvalidField;
        }
        if (stream.size() - offset < frame_len) {
            return DecodeStatus::NeedMoreData;
        }
        ItchMessage msg{};
        std::size_t consumed = 0;
        const DecodeStatus status = decode_one(stream.subspan(offset, frame_len), msg, consumed);
        if (status != DecodeStatus::Ok) {
            return status;
        }
        if (consumed != frame_len) {
            return DecodeStatus::InvalidField;
        }
        on_message(msg);
        offset += frame_len;
    }
    return DecodeStatus::Ok;
}

template<typename OnTrade>
inline BookStatus apply_message(OrderBook& book, const ItchMessage& msg, OnTrade&& on_trade) {
    if (const auto* a = std::get_if<AddOrderMsg>(&msg)) {
        return book.add_order(a->order_ref, a->side, a->price, a->shares,
                              TimeInForce::GTC, std::forward<OnTrade>(on_trade));
    }
    if (const auto* e = std::get_if<OrderExecutedMsg>(&msg)) {
        return book.execute_resting(e->order_ref, e->executed_shares,
                                    e->has_price ? e->execution_price : 0,
                                    std::forward<OnTrade>(on_trade));
    }
    if (const auto* x = std::get_if<OrderCancelMsg>(&msg)) {
        return book.reduce_order(x->order_ref, x->cancelled_shares);
    }
    if (const auto* d = std::get_if<OrderDeleteMsg>(&msg)) {
        return book.cancel_order(d->order_ref);
    }
    if (const auto* u = std::get_if<OrderReplaceMsg>(&msg)) {
        return book.replace_order(u->orig_order_ref, u->new_order_ref, u->price,
                                  u->shares, std::forward<OnTrade>(on_trade));
    }
    return BookStatus::NotFound;
}

} // namespace l3::itch5
