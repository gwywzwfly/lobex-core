#pragma once

#include "lobex/agents/exchange/limit_order_book.hpp"

#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

namespace lobex {

enum class MarketDataFeedType : std::uint8_t {
    OrderMutations,
    AggregateDepth,
    Trades,
    VenueBbo,
    MarketStatus,
    BatchAuction,
    SampledSnapshots,
    // Research feed: accepted offers, trades and cancellations, including orders
    // that execute immediately and never become resting-book mutations.
    OrderHistory,
};

struct PublicOrder {
    OrderId orderId{};
    Side side{};
    Price price{};
    Quantity quantity{};
    Timestamp receivedAt{};
    Sequence prioritySequence{};
};

struct MarketData {
    MarketId marketId;
    Symbol symbol;
    std::uint64_t requestId{};
    Timestamp timestamp{};
    Sequence sourceSequence{};
    ExchangeSessionState sessionState{ExchangeSessionState::Open};
    bool hasBestBid{};
    MarketId bestBidMarketId;
    OrderId bestBidOrderId{};
    Price bestBidPrice{};
    Quantity bestBidQuantity{};
    bool hasBestAsk{};
    MarketId bestAskMarketId;
    OrderId bestAskOrderId{};
    Price bestAskPrice{};
    Quantity bestAskQuantity{};
    bool hasLastTrade{};
    Price lastTradePrice{};
    std::vector<DepthLevel> bidDepth;
    std::vector<DepthLevel> askDepth;
    std::vector<PublicOrder> bidOrders;
    std::vector<PublicOrder> askOrders;
};

struct MarketDataHeader {
    MarketId marketId;
    MarketDataFeedType channel{MarketDataFeedType::OrderMutations};
    Symbol symbol;
    Sequence feedSequence{};
    Sequence sourceMutationSequence{};
    Timestamp exchangeTimestamp{};
};

struct PublicOrderAdded {
    OrderId orderId{};


    AgentId ownerAgentId{};
    Side side{};
    Quantity quantity{};
    Price price{};
    Timestamp receivedAt{};
    Sequence prioritySequence{};
};

struct PublicOrderExecuted {
    TradeId executionId{};
    OrderId orderId{};
    OrderId contraOrderId{};

    AgentId ownerAgentId{};
    Side side{};
    Quantity executedQuantity{};
    Quantity remainingQuantity{};
    Price price{};
    bool tradePrimary{true};
};

struct PublicOrderCancelled {
    OrderId orderId{};
    AgentId ownerAgentId{};
    Side side{};
    Quantity cancelledQuantity{};
    Quantity remainingQuantity{};
    Price price{};
};

struct PublicOrderDeleted {
    OrderId orderId{};
    AgentId ownerAgentId{};
    Side side{};
    Quantity removedQuantity{};
    Price price{};
};

struct PublicOrderReplaced {
    OrderId oldOrderId{};
    OrderId newOrderId{};
    Side side{};
    Quantity quantity{};
    Price price{};
};

struct PublicOrderRefreshed {
    OrderId orderId{};
    Side side{};
    Quantity displayedQuantity{};
    Price price{};
};

using BookMutation = std::variant<
    PublicOrderAdded,
    PublicOrderExecuted,
    PublicOrderCancelled,
    PublicOrderDeleted,
    PublicOrderReplaced,
    PublicOrderRefreshed>;

struct LevelUpdated {
    Side side{};
    Price price{};
    Quantity totalQuantity{};
    std::size_t orderCount{};
};

struct TradePrint {
    TradeId executionId{};
    OrderId buyOrderId{};
    OrderId sellOrderId{};
    Price price{};
    Quantity quantity{};
    std::optional<Side> aggressorSide;
};

struct MarketStatusUpdate {
    ExchangeSessionState state{ExchangeSessionState::Open};
};

struct AuctionCurvePoint {
    Price price{};
    Quantity quantity{};
};

struct BatchAuctionReport {
    Timestamp timestamp{};
    Timestamp reportTimestamp{};
    Symbol symbol;
    std::optional<Price> clearingPrice;
    Quantity executedQuantity{};
    std::vector<AuctionCurvePoint> demandCurve;
    std::vector<AuctionCurvePoint> supplyCurve;
    std::vector<AuctionCurvePoint> restingBids;
    std::vector<AuctionCurvePoint> restingAsks;
    bool hasLastTrade{};
    Price lastTradePrice{};
};

}
