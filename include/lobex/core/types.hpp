#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lobex {

using AgentId = std::uint64_t;
using Cash = std::int64_t;
using OrderId = std::uint64_t;
using Price = std::int64_t;
using Position = std::int64_t;
using Quantity = std::uint64_t;
using Sequence = std::uint64_t;
using Surplus = std::int64_t;
using Timestamp = std::uint64_t;
using TradeId = std::uint64_t;
using UserRef = std::uint64_t;
using Symbol = std::string;
using MarketId = std::string;
using Symbols = std::vector<Symbol>;

enum class Side : std::uint8_t {
    Buy,
    Sell,
};

enum class OrderType : std::uint8_t {
    Limit,
    Market,
};

enum class TimeInForce : std::uint8_t {
    Day,
    ImmediateOrCancel,
};

enum class RoutingInstruction : std::uint8_t {
    DoNotRoute,
    Routable,
};

enum class IntermarketSweepEligibility : std::uint8_t {
    NotEligible,
    Eligible,
};

enum class EngineType : std::uint8_t {
    ContinuousDoubleAuction,
    FrequentBatchAuction,
};

enum class BatchIntervalMode : std::uint8_t {
    Fixed,
    UniformRandom,
};

enum class ExchangeSessionState : std::uint8_t {
    PreOpen,
    Open,
    Halted,
    Closed,
};

enum class LiquidityFlag : std::uint8_t {
    Added,
    Removed,
    Batch,
};

enum class CancelReason : std::uint8_t {
    UserRequested,
    ImmediateOrCancel,
    SelfMatchPrevention,
    Closed,
};

enum class RejectReason : std::uint8_t {
    UnknownSymbol,
    InvalidSide,
    InvalidQuantity,
    InvalidPrice,
    UnknownOrder,
    OverCancel,
    NotOpen,
    Halted,
    Closed,
    InvalidOrderType,
    InvalidTimeInForce,
    UnsupportedOrderType,
    DuplicateUserRef,
};

[[nodiscard]] inline Side opposite(Side side)
{
    return side == Side::Buy ? Side::Sell : Side::Buy;
}

}
