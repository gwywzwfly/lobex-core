#pragma once

#include "lobex/core/order.hpp"
#include "lobex/core/trade.hpp"
#include "lobex/messages/order_events.hpp"
#include "lobex/messages/market_data.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>

namespace lobex {

struct RoutingContext {
    std::uint64_t routeId{};
    OrderId parentOrderId{};
    UserRef parentUserRef{};
    AgentId ownerAgentId{};
    MarketId homeMarketId;
    MarketId destinationMarketId;
};

struct SubmitOrderMessage {
    MarketId marketId;
    NewOrderRequest request;
    std::optional<RoutingContext> routingContext;
};

struct CancelOrderMessage {
    MarketId marketId;
    CancelRequest request;
    std::optional<RoutingContext> routingContext;
};

struct ReplaceOrderMessage {
    MarketId marketId;
    ReplaceOrderRequest request;
    std::optional<RoutingContext> routingContext;
};

struct MarketDataRequestMessage {
    MarketId marketId;
    AgentId requester{};
    Symbol symbol;
    std::uint64_t requestId{};
    std::size_t depthLevels{1};
};

struct MarketDataSubscriptionMessage {
    MarketId marketId;
    AgentId subscriber{};
    Symbol symbol;
    std::size_t depthLevels{1};
    Timestamp frequency{};
    MarketDataFeedType feedType{MarketDataFeedType::AggregateDepth};
    bool sendInitialSnapshot{true};
    bool subscribe{true};
};

struct OrderEventMessage {
    MarketId marketId;
    OrderEvent event;
};

struct MarketDataMessage {
    MarketData data;
};

struct MarketDataIncrementalMessage {
    MarketDataHeader header;
    BookMutation mutation;
};

struct OrderHistoryMessage {
    MarketDataHeader header;
    std::variant<OrderAccepted, OrderCanceled, Trade> event;
};

struct DepthUpdateMessage {
    MarketDataHeader header;
    LevelUpdated level;
    MarketData bbo;
};

struct TradePrintMessage {
    MarketDataHeader header;
    TradePrint trade;
};

struct VenueBboUpdateMessage {
    MarketDataHeader header;
    MarketData data;
};

struct MarketStatusMessage {
    MarketDataHeader header;
    MarketStatusUpdate status;
};

struct BatchAuctionMessage {
    MarketDataHeader header;
    BatchAuctionReport report;
};

struct SipMarketDataSubscriptionMessage {
    AgentId subscriber{};
    Symbol symbol;
    Timestamp frequency{};
    bool subscribe{true};
};

struct NbboUpdateMessage {
    MarketData data;
    std::vector<MarketData> venueQuotes;
};

struct RoutedOrderEventMessage {
    RoutingContext routingContext;
    OrderEvent event;
};

using MessagePayload = std::variant<
    SubmitOrderMessage,
    CancelOrderMessage,
    ReplaceOrderMessage,
    MarketDataRequestMessage,
    MarketDataSubscriptionMessage,
    OrderEventMessage,
    MarketDataMessage,
    MarketDataIncrementalMessage,
    DepthUpdateMessage,
    TradePrintMessage,
    VenueBboUpdateMessage,
    MarketStatusMessage,
    BatchAuctionMessage,
    SipMarketDataSubscriptionMessage,
    NbboUpdateMessage,
    RoutedOrderEventMessage,
    OrderHistoryMessage>;

struct Message {
    AgentId source{};
    AgentId destination{};
    Timestamp sentAt{};
    MessagePayload payload;
};

}
