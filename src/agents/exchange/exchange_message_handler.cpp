#include "lobex/agents/exchange/exchange_message_handler.hpp"

#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/agents/exchange/market_data_publisher.hpp"
#include "lobex/agents/exchange/order_router.hpp"
#include "lobex/kernel/event_fields.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace lobex {

ExchangeMessageHandler::ExchangeMessageHandler(Exchange& exchange)
    : exchange_(exchange)
{
}

void ExchangeMessageHandler::handle(const Message& message)
{
    std::visit(
        [this, &message](const auto& payload) {
            using T = std::decay_t<decltype(payload)>;
            if constexpr (std::is_same_v<T, SubmitOrderMessage>) {
                if (payload.marketId != exchange_.marketId()) {
                    return;
                }
                if (payload.routingContext) {
                    const auto& context = *payload.routingContext;
                    if (context.destinationMarketId != exchange_.marketId() ||
                        context.routeId == 0 || context.parentOrderId == 0 ||
                        context.ownerAgentId != payload.request.agentId ||
                        payload.request.routing != RoutingInstruction::DoNotRoute ||
                        payload.request.intermarketSweepEligibility !=
                            IntermarketSweepEligibility::Eligible ||
                        !sentByExchange(context.homeMarketId, message.source)) {
                        return;
                    }
                    exchange_.orderRouter().registerInbound(
                        context, payload.request.userRef, payload.request.quantity);
                    const auto childOrderId = exchange_.submit(payload.request);
                    exchange_.orderRouter().bindInboundOrder(context.routeId, childOrderId);
                } else if (message.source == payload.request.agentId &&
                           exchange_.venueAccess().canTrade(message.source)) {
                    if (!exchange_.acceptsOrders() || !exchange_.orderRouter().tryRoute(payload.request)) {
                        exchange_.submit(payload.request);
                    }
                }
            } else if constexpr (std::is_same_v<T, CancelOrderMessage>) {
                if (payload.marketId != exchange_.marketId()) {
                    return;
                }
                if (payload.routingContext) {
                    const auto& context = *payload.routingContext;
                    if (context.destinationMarketId == exchange_.marketId() &&
                        context.ownerAgentId == payload.request.agentId &&
                        sentByExchange(context.homeMarketId, message.source)) {
                        exchange_.cancel(payload.request);
                    }
                } else if (message.source == payload.request.agentId &&
                           exchange_.venueAccess().canTrade(message.source)) {
                    if (!exchange_.acceptsOrders() || !exchange_.orderRouter().cancel(payload.request)) {
                        exchange_.cancel(payload.request);
                    }
                }
            } else if constexpr (std::is_same_v<T, ReplaceOrderMessage>) {
                if (payload.marketId != exchange_.marketId()) {
                    return;
                }
                if (payload.routingContext) {
                    const auto& context = *payload.routingContext;
                    if (context.destinationMarketId == exchange_.marketId() &&
                        context.ownerAgentId == payload.request.agentId &&
                        sentByExchange(context.homeMarketId, message.source)) {
                        exchange_.replace(payload.request);
                    }
                } else if (message.source == payload.request.agentId &&
                           exchange_.venueAccess().canTrade(message.source)) {
                    if (!exchange_.acceptsOrders() || !exchange_.orderRouter().replace(payload.request)) {
                        exchange_.replace(payload.request);
                    }
                }
            } else if constexpr (std::is_same_v<T, MarketDataRequestMessage>) {
                if (payload.marketId == exchange_.marketId() && message.source == payload.requester &&
                    exchange_.venueAccess().isAdmitted(payload.requester) && exchange_.isKnownSymbol(payload.symbol)) {
                    sendMarketData(
                        payload.requester,
                        exchange_.marketDataPublisher().snapshot(
                            exchange_, payload.symbol, payload.requestId, payload.depthLevels));
                }
            } else if constexpr (std::is_same_v<T, MarketDataSubscriptionMessage>) {
                if (payload.marketId == exchange_.marketId() && message.source == payload.subscriber &&
                    exchange_.venueAccess().canReceiveMarketData(payload.subscriber) &&
                    exchange_.isKnownSymbol(payload.symbol)) {
                    const auto applied = exchange_.marketDataPublisher().apply(exchange_, payload);
                    if (applied && payload.subscribe && payload.sendInitialSnapshot) {
                        sendMarketData(payload.subscriber,
                            exchange_.marketDataPublisher().subscriptionSnapshot(exchange_, payload));
                    }
                }
            } else if constexpr (std::is_same_v<T, NbboUpdateMessage>) {
                if (exchange_.config_.routing.enabled && message.source == exchange_.config_.routing.sipAgentId) {
                    exchange_.orderRouter().onProtectedQuoteUpdate(payload.venueQuotes);
                }
            } else if constexpr (std::is_same_v<T, RoutedOrderEventMessage>) {
                const auto& context = payload.routingContext;
                if (context.homeMarketId == exchange_.marketId() &&
                    sentByExchange(context.destinationMarketId, message.source)) {
                    exchange_.orderRouter().onRoutedEvent(context, payload.event);
                }
            }
        },
        message.payload);
}

void ExchangeMessageHandler::sendMarketData(AgentId recipient, MarketData data)
{
    if (!exchange_.venueAccess().isAdmitted(recipient)) {
        return;
    }
    exchange_.gateway().send(recipient, MarketDataMessage{.data = std::move(data)}, "market_data");
}

void ExchangeMessageHandler::sendMarketDataPayload(
    AgentId recipient, std::shared_ptr<const MessagePayload> payload, std::string label)
{
    if (!exchange_.venueAccess().isAdmitted(recipient)) return;
    exchange_.gateway().send(recipient, std::move(payload), std::move(label));
}

void ExchangeMessageHandler::sendOrderEvent(AgentId recipient, OrderEvent event)
{
    if (!exchange_.venueAccess().isAdmitted(recipient)) {
        return;
    }
    exchange_.gateway().send(
        recipient,
        OrderEventMessage{.marketId = exchange_.marketId(), .event = std::move(event)},
        "order_event");
}

void ExchangeMessageHandler::deliverOrderEvent(const OrderEvent& event)
{
    if (const auto context = exchange_.orderRouter().routingContextFor(event)) {
        exchange_.gateway().send(
            exchange_.orchestrator().exchange(context->homeMarketId).id(),
            RoutedOrderEventMessage{.routingContext = *context, .event = event},
            "routed_order_event");
        return;
    }
    std::visit([this, &event](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, OrderAccepted> || std::is_same_v<T, OrderRejected> ||
                      std::is_same_v<T, OrderCanceled> || std::is_same_v<T, OrderExecuted>) {
            sendOrderEvent(value.agentId, event);
        }
    }, event);
}

void ExchangeMessageHandler::publishMarketData()
{
    if (!exchange_.hasOrchestrator()) {
        return;
    }
    for (auto& publication : exchange_.marketDataPublisher().duePublications(exchange_, exchange_.now())) {
        sendMarketDataPayload(publication.recipient, std::move(publication.payload), "market_data_feed");
    }
}

bool ExchangeMessageHandler::subscribeToSip(AgentId sipAgentId, const Symbol& symbol, Timestamp frequency)
{
    return exchange_.hasOrchestrator() &&
        exchange_.orchestrator().subscribeSipMarketData(sipAgentId, exchange_.id(), symbol, frequency);
}

bool ExchangeMessageHandler::sentByExchange(const MarketId& sourceMarketId, AgentId source) const
{
    try {
        return exchange_.orchestrator().exchange(sourceMarketId).id() == source;
    } catch (const std::out_of_range&) {
        return false;
    }
}

}
