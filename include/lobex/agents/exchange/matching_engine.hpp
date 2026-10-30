#pragma once

#include "lobex/core/order.hpp"

#include <optional>

namespace lobex {

class Exchange;

class MatchingEngine {
public:
    virtual ~MatchingEngine() = default;

    [[nodiscard]] virtual EngineType engineType() const = 0;

    virtual void processOrder(Exchange& exchange, Order incoming) = 0;
    virtual bool cancelPending(Exchange& exchange, OrderId orderId, AgentId agentId,
        UserRef userRef, Quantity remainingQuantity);
    virtual std::optional<Order> extractPendingForReplace(
        Exchange& exchange, OrderId orderId, AgentId agentId);
    virtual void onOrderRemoved(OrderId orderId);
    virtual void onAdvance(Exchange& exchange);
    virtual void onClose(Exchange& exchange);
    virtual void runUntilIdle(Exchange& exchange);
};

}
