#include "lobex/agents/exchange/cda_matching_engine.hpp"

#include "lobex/agents/exchange/exchange.hpp"

namespace lobex {

EngineType CdaMatchingEngine::engineType() const
{
    return EngineType::ContinuousDoubleAuction;
}

void CdaMatchingEngine::processOrder(Exchange& exchange, Order incoming)
{
    match(exchange, incoming.symbol, incoming);
    if (incoming.quantity == 0) {
        return;
    }

    if (incoming.type == OrderType::Market || incoming.tif == TimeInForce::ImmediateOrCancel) {
        exchange.push(OrderCanceled{.timestamp = exchange.now(), .orderId = incoming.id, .agentId = incoming.agentId, .userRef = incoming.userRef, .canceledQuantity = incoming.quantity, .reason = CancelReason::ImmediateOrCancel});
        return;
    }

    auto& book = exchange.mutableBook(incoming.symbol);
    book.addOrder(incoming);
    exchange.activeOrders_[incoming.id] = incoming.symbol;
    exchange.recordBookMutation(incoming.symbol, PublicOrderAdded{
        .orderId = incoming.id,
        .ownerAgentId = incoming.agentId,
        .side = incoming.side,
        .quantity = incoming.quantity,
        .price = *incoming.price,
        .receivedAt = incoming.receivedAt,
        .prioritySequence = incoming.sequence,
    });
}

void CdaMatchingEngine::match(Exchange& exchange, const Symbol& symbol, Order& incoming)
{
    auto& book = exchange.mutableBook(symbol);
    while (incoming.quantity > 0) {
        const auto best = book.bestOrder(opposite(incoming.side));
        if (!best || (incoming.type == OrderType::Limit &&
                !Exchange::crosses(incoming.side, *incoming.price, *best->price))) {
            return;
        }
        if (exchange.config_.selfMatchPrevention && best->agentId == incoming.agentId) {
            exchange.push(OrderCanceled{.timestamp = exchange.now(), .orderId = incoming.id, .agentId = incoming.agentId, .userRef = incoming.userRef, .canceledQuantity = incoming.quantity, .reason = CancelReason::SelfMatchPrevention});
            incoming.quantity = 0;
            return;
        }
        exchange.execute(symbol, incoming, *best, *best->price, LiquidityFlag::Removed);
    }
}

}
