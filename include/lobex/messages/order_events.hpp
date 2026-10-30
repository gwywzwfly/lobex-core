#pragma once

#include "lobex/core/order.hpp"

#include <optional>
#include <variant>

namespace lobex {

struct OrderAccepted {
    Timestamp timestamp{};
    OrderId orderId{};
    AgentId agentId{};
    UserRef userRef{};
    Symbol symbol;
    Side side{};
    Quantity quantity{};
    std::optional<Price> price;
    TimeInForce tif{};
    OrderType type{OrderType::Limit};
};

struct OrderRejected {
    Timestamp timestamp{};
    AgentId agentId{};
    UserRef userRef{};
    std::optional<OrderId> orderId;
    RejectReason reason{};
};

struct OrderExecuted {
    Timestamp timestamp{};
    OrderId orderId{};
    AgentId agentId{};
    UserRef userRef{};
    TradeId tradeId{};
    OrderId contraOrderId{};
    AgentId contraAgentId{};
    Quantity quantity{};
    Price price{};
    LiquidityFlag liquidityFlag{};
};

struct OrderCanceled {
    Timestamp timestamp{};
    OrderId orderId{};
    AgentId agentId{};
    UserRef userRef{};
    Quantity canceledQuantity{};
    CancelReason reason{};
};

using OrderEvent = std::variant<OrderAccepted, OrderRejected, OrderExecuted, OrderCanceled>;

}
