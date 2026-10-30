#include "lobex/agents/exchange/matching_engine.hpp"

namespace lobex {

bool MatchingEngine::cancelPending(Exchange& exchange, OrderId orderId, AgentId agentId,
    UserRef userRef, Quantity remainingQuantity)
{
    (void)exchange;
    (void)orderId;
    (void)agentId;
    (void)userRef;
    (void)remainingQuantity;
    return false;
}

std::optional<Order> MatchingEngine::extractPendingForReplace(
    Exchange& exchange, OrderId orderId, AgentId agentId)
{
    (void)exchange;
    (void)orderId;
    (void)agentId;
    return std::nullopt;
}

void MatchingEngine::onOrderRemoved(OrderId orderId)
{
    (void)orderId;
}

void MatchingEngine::onAdvance(Exchange& exchange)
{
    (void)exchange;
}

void MatchingEngine::runUntilIdle(Exchange& exchange)
{
    (void)exchange;
}

void MatchingEngine::onClose(Exchange& exchange)
{
    (void)exchange;
}

}
