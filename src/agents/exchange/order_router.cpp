#include "lobex/agents/exchange/order_router.hpp"

#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/agents/exchange/exchange_message_handler.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/kernel/event_fields.hpp"

#include <algorithm>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace lobex {

namespace {

UserRef eventUserRef(const OrderEvent& event)
{
    return std::visit([](const auto& value) -> UserRef {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, OrderAccepted> || std::is_same_v<T, OrderRejected> ||
                      std::is_same_v<T, OrderCanceled> || std::is_same_v<T, OrderExecuted>) {
            return value.userRef;
        }
        return 0;
    }, event);
}

}

OrderRouter::OrderRouter(Exchange& exchange)
    : exchange_(exchange)
{
}

void OrderRouter::onSimulationStarting()
{
    const auto& routing = exchange_.config_.routing;
    if (!routing.enabled) {
        return;
    }
    if (exchange_.engineType() != EngineType::ContinuousDoubleAuction) {
        throw std::invalid_argument("lobex smart routing requires a CDA home exchange");
    }
    if (routing.sipAgentId == 0) {
        throw std::invalid_argument("lobex smart routing requires sipAgentId");
    }
    for (const auto& symbol : exchange_.config_.symbols) {
        if (!symbol.empty() && !exchange_.messageHandler().subscribeToSip(
                routing.sipAgentId, symbol, routing.nbboFrequency)) {
            throw std::invalid_argument("lobex exchange could not subscribe to configured SIP");
        }
    }
}

void OrderRouter::onProtectedQuoteUpdate(const std::vector<MarketData>& venueQuotes)
{
    for (const auto& quote : venueQuotes) {
        if (quote.symbol.empty() || quote.marketId.empty()) {
            continue;
        }
        auto& byVenue = venueQuotesBySymbol_[quote.symbol];
        const auto previous = byVenue.find(quote.marketId);
        if (previous != byVenue.end()) {
            const auto previousSequence = previous->second.sourceSequence;
            if (previousSequence != 0 &&
                (quote.sourceSequence == 0 || quote.sourceSequence <= previousSequence)) {
                continue;
            }
            if (quote.sourceSequence == 0 && previousSequence == 0 &&
                quote.timestamp < previous->second.timestamp) {
                continue;
            }
        }
        byVenue[quote.marketId] = quote;
    }
}

std::vector<OrderRouter::RouteDestination> OrderRouter::destinationsFor(
    const NewOrderRequest& request,
    const std::map<MarketId, QuoteVersion>& attemptedQuotes,
    Quantity quantity) const
{
    std::map<MarketId, MarketData> quotes;
    if (const auto found = venueQuotesBySymbol_.find(request.symbol);
        found != venueQuotesBySymbol_.end()) {
        for (const auto& [marketId, quote] : found->second) {
            quotes[marketId] = quote;
        }
    }
    quotes[exchange_.marketId()] = localProtectedQuote(request.symbol);

    struct Candidate {
        RouteDestination destination;
        Price price{};
    };
    std::vector<Candidate> candidates;
    for (const auto& [marketId, quote] : quotes) {
        try {
            if (exchange_.orchestrator().exchange(marketId).engineType() != EngineType::ContinuousDoubleAuction) {
                continue;
            }
        } catch (const std::out_of_range&) {
            continue;
        }

        const auto marketable = request.side == Side::Buy
            ? quote.hasBestAsk && quote.bestAskQuantity != 0 &&
                (request.type == OrderType::Market || (request.price && quote.bestAskPrice <= *request.price))
            : quote.hasBestBid && quote.bestBidQuantity != 0 &&
                (request.type == OrderType::Market || (request.price && quote.bestBidPrice >= *request.price));
        if (!marketable) {
            continue;
        }
        const auto version = quoteVersion(quote, request.side);
        if (const auto attempted = attemptedQuotes.find(marketId);
            attempted != attemptedQuotes.end() && attempted->second == version) {
            continue;
        }
        candidates.push_back(Candidate{
            .destination = RouteDestination{
                .marketId = marketId,
                .quantity = request.side == Side::Buy ? quote.bestAskQuantity : quote.bestBidQuantity,
                .quoteVersion = version,
            },
            .price = request.side == Side::Buy ? quote.bestAskPrice : quote.bestBidPrice,
        });
    }

    std::sort(candidates.begin(), candidates.end(), [&](const Candidate& lhs, const Candidate& rhs) {
        if (lhs.price != rhs.price) {
            return request.side == Side::Buy ? lhs.price < rhs.price : lhs.price > rhs.price;
        }
        const auto lhsHome = lhs.destination.marketId == exchange_.marketId();
        const auto rhsHome = rhs.destination.marketId == exchange_.marketId();
        if (lhsHome != rhsHome) {
            return lhsHome;
        }
        return lhs.destination.marketId < rhs.destination.marketId;
    });

    std::vector<RouteDestination> result;
    for (auto& candidate : candidates) {
        if (quantity == 0) {
            break;
        }
        candidate.destination.quantity = std::min(quantity, candidate.destination.quantity);
        quantity -= candidate.destination.quantity;
        result.push_back(std::move(candidate.destination));
    }
    return result;
}

MarketData OrderRouter::localProtectedQuote(const Symbol& symbol) const
{
    const auto bid = exchange_.bestBid(symbol);
    const auto ask = exchange_.bestAsk(symbol);
    return MarketData{
        .marketId = exchange_.marketId(),
        .symbol = symbol,
        .timestamp = exchange_.now(),
        .hasBestBid = bid.has_value(),
        .bestBidMarketId = bid ? exchange_.marketId() : MarketId{},
        .bestBidOrderId = bid ? bid->firstOrderId : 0,
        .bestBidPrice = bid ? bid->price : 0,
        .bestBidQuantity = bid ? bid->quantity : 0,
        .hasBestAsk = ask.has_value(),
        .bestAskMarketId = ask ? exchange_.marketId() : MarketId{},
        .bestAskOrderId = ask ? ask->firstOrderId : 0,
        .bestAskPrice = ask ? ask->price : 0,
        .bestAskQuantity = ask ? ask->quantity : 0,
        .bidDepth = {},
        .askDepth = {},
        .bidOrders = {},
        .askOrders = {},
    };
}

OrderRouter::QuoteVersion OrderRouter::quoteVersion(const MarketData& data, Side incomingSide)
{
    if (incomingSide == Side::Buy) {
        return QuoteVersion{
            .sourceSequence = data.sourceSequence,
            .sourceTimestamp = data.timestamp,
            .orderId = data.bestAskOrderId,
            .price = data.bestAskPrice,
            .quantity = data.bestAskQuantity,
        };
    }
    return QuoteVersion{
        .sourceSequence = data.sourceSequence,
        .sourceTimestamp = data.timestamp,
        .orderId = data.bestBidOrderId,
        .price = data.bestBidPrice,
        .quantity = data.bestBidQuantity,
    };
}

bool OrderRouter::tryRoute(NewOrderRequest request)
{
    if (!exchange_.config_.routing.enabled || request.routing != RoutingInstruction::Routable ||
        exchange_.engineType() != EngineType::ContinuousDoubleAuction) {
        return false;
    }
    const auto initialDestinations = destinationsFor(request, {}, request.quantity);
    const auto hasAwayDestination = std::any_of(
        initialDestinations.begin(), initialDestinations.end(),
        [this](const RouteDestination& destination) {
            return destination.marketId != exchange_.marketId();
        });
    if (!hasAwayDestination) {
        return false;
    }

    const auto parentOrderId = exchange_.acceptRoutedParent(request);
    if (parentOrderId == 0) {
        return true;
    }
    const auto quantity = request.quantity;
    parents_.emplace(parentOrderId, ParentOrder{
        .request = std::move(request),
        .parentOrderId = parentOrderId,
        .remaining = quantity,
        .children = {},
        .attemptedQuotes = {},
        .cancelPending = false,
        .replacement = std::nullopt,
    });
    dispatchSweep(parentOrderId);
    return true;
}

void OrderRouter::dispatchSweep(OrderId parentOrderId)
{
    const auto found = parents_.find(parentOrderId);
    if (found == parents_.end() || !found->second.children.empty()) {
        return;
    }
    auto& parent = found->second;
    if (parent.remaining == 0 || parent.cancelPending || !exchange_.acceptsOrders()) {
        finishParent(parentOrderId);
        return;
    }

    auto destinations = destinationsFor(parent.request, parent.attemptedQuotes, parent.remaining);
    if (destinations.empty()) {
        finishParent(parentOrderId);
        return;
    }
    for (auto& destination : destinations) {
        dispatchChild(parent, std::move(destination));
    }
}

void OrderRouter::dispatchChild(ParentOrder& parent, RouteDestination destination)
{
    const auto routeId = nextRouteId_++;
    const auto childUserRef = nextChildUserRef_--;
    const auto destinationMarketId = destination.marketId;
    parent.attemptedQuotes[destinationMarketId] = destination.quoteVersion;
    parent.children.emplace(routeId, ChildOrder{
        .routeId = routeId,
        .userRef = childUserRef,
        .destinationMarketId = destinationMarketId,
        .remaining = destination.quantity,
        .orderId = std::nullopt,
    });
    auto child = parent.request;
    child.userRef = childUserRef;
    child.quantity = destination.quantity;
    child.tif = TimeInForce::ImmediateOrCancel;
    child.routing = RoutingInstruction::DoNotRoute;
    child.intermarketSweepEligibility = IntermarketSweepEligibility::Eligible;
    const RoutingContext context{
        .routeId = routeId,
        .parentOrderId = parent.parentOrderId,
        .parentUserRef = parent.request.userRef,
        .ownerAgentId = parent.request.agentId,
        .homeMarketId = exchange_.marketId(),
        .destinationMarketId = destinationMarketId,
    };
    exchange_.gateway().send(
        exchange_.orchestrator().exchange(destinationMarketId).id(),
        SubmitOrderMessage{
            .marketId = destinationMarketId,
            .request = std::move(child),
            .routingContext = context,
        },
        "routed_submit_order");
}

bool OrderRouter::cancel(const CancelRequest& request)
{
    const auto orderId = exchange_.resolveClientOrder(request.agentId, request.userRef);
    if (!orderId) {
        return false;
    }
    const auto found = parents_.find(*orderId);
    if (found == parents_.end() || found->second.request.agentId != request.agentId) {
        return false;
    }
    auto& parent = found->second;
    parent.cancelPending = true;
    if (parent.children.empty()) {
        finishParent(parent.parentOrderId);
        return true;
    }
    for (auto& [routeId, child] : parent.children) {
        (void)routeId;
        if (child.orderId) {
            sendChildCancellation(parent, child);
        }
    }
    return true;
}

void OrderRouter::sendChildCancellation(ParentOrder& parent, ChildOrder& child)
{
    if (!child.orderId) {
        return;
    }
    const RoutingContext context{
        .routeId = child.routeId,
        .parentOrderId = parent.parentOrderId,
        .parentUserRef = parent.request.userRef,
        .ownerAgentId = parent.request.agentId,
        .homeMarketId = exchange_.marketId(),
        .destinationMarketId = child.destinationMarketId,
    };
    exchange_.gateway().send(
        exchange_.orchestrator().exchange(child.destinationMarketId).id(),
        CancelOrderMessage{
            .marketId = child.destinationMarketId,
            .request = CancelRequest{
                .agentId = parent.request.agentId,
                .userRef = child.userRef,
            },
            .routingContext = context,
        },
        "routed_cancel_order");
}

bool OrderRouter::replace(const ReplaceOrderRequest& request)
{
    const auto orderId = exchange_.resolveClientOrder(request.agentId, request.originalUserRef);
    if (!orderId) {
        return false;
    }
    const auto found = parents_.find(*orderId);
    if (found == parents_.end() || found->second.request.agentId != request.agentId) {
        return false;
    }
    if (found->second.request.type == OrderType::Market || request.price <= 0 || request.quantity == 0 ||
        (request.tif != TimeInForce::Day && request.tif != TimeInForce::ImmediateOrCancel)) {
        exchange_.messageHandler().sendOrderEvent(request.agentId, OrderEvent{OrderRejected{
            .timestamp = exchange_.now(), .agentId = request.agentId, .userRef = request.replacementUserRef,
            .orderId = *orderId, .reason = found->second.request.type == OrderType::Market
                ? RejectReason::UnsupportedOrderType : request.quantity == 0 ? RejectReason::InvalidQuantity
                : request.price <= 0 ? RejectReason::InvalidPrice : RejectReason::InvalidTimeInForce}});
        return true;
    }
    found->second.replacement = request;
    return cancel(CancelRequest{
        .agentId = request.agentId,
        .userRef = request.originalUserRef,
    });
}

void OrderRouter::registerInbound(
    const RoutingContext& context, UserRef childUserRef, Quantity quantity)
{
    inboundByRouteId_[context.routeId] = InboundOrder{
        .context = context, .remaining = quantity, .childOrderId = std::nullopt};
    inboundRouteByChildUserRef_[childUserRef] = context.routeId;
}

void OrderRouter::bindInboundOrder(std::uint64_t routeId, OrderId childOrderId)
{
    const auto found = inboundByRouteId_.find(routeId);
    if (found == inboundByRouteId_.end() || childOrderId == 0) {
        return;
    }
    found->second.childOrderId = childOrderId;
    inboundRouteByChildOrder_[childOrderId] = routeId;
}

std::optional<RoutingContext> OrderRouter::routingContextFor(const OrderEvent& event)
{
    auto routeId = std::uint64_t{};
    const auto orderId = eventOrderId(event);
    if (orderId != 0) {
        const auto found = inboundRouteByChildOrder_.find(orderId);
        if (found != inboundRouteByChildOrder_.end()) {
            routeId = found->second;
        }
    }
    if (routeId == 0 && std::holds_alternative<OrderRejected>(event)) {
        const auto found = inboundRouteByChildUserRef_.find(eventUserRef(event));
        if (found != inboundRouteByChildUserRef_.end()) {
            routeId = found->second;
        }
    }
    const auto found = inboundByRouteId_.find(routeId);
    if (found == inboundByRouteId_.end()) {
        return std::nullopt;
    }
    const auto context = found->second.context;
    if (const auto* execution = std::get_if<OrderExecuted>(&event)) {
        found->second.remaining = execution->quantity >= found->second.remaining
            ? 0
            : found->second.remaining - execution->quantity;
    }
    const auto terminal = std::holds_alternative<OrderRejected>(event) ||
        std::holds_alternative<OrderCanceled>(event) || found->second.remaining == 0;
    if (terminal) {
        if (found->second.childOrderId) {
            inboundRouteByChildOrder_.erase(*found->second.childOrderId);
        }
        inboundRouteByChildUserRef_.erase(eventUserRef(event));
        inboundByRouteId_.erase(found);
    }
    return context;
}

void OrderRouter::onRoutedEvent(const RoutingContext& context, const OrderEvent& event)
{
    const auto found = parents_.find(context.parentOrderId);
    if (found == parents_.end()) {
        return;
    }
    auto& parent = found->second;
    const auto foundChild = parent.children.find(context.routeId);
    if (foundChild == parent.children.end()) {
        return;
    }
    auto& child = foundChild->second;

    if (const auto* accepted = std::get_if<OrderAccepted>(&event)) {
        child.orderId = accepted->orderId;
        if (parent.cancelPending) {
            sendChildCancellation(parent, child);
        }
        return;
    }

    auto terminal = false;
    if (const auto* execution = std::get_if<OrderExecuted>(&event)) {
        auto translated = *execution;
        translated.orderId = parent.parentOrderId;
        translated.userRef = parent.request.userRef;
        exchange_.messageHandler().sendOrderEvent(parent.request.agentId, OrderEvent{translated});
        parent.remaining = execution->quantity >= parent.remaining ? 0 : parent.remaining - execution->quantity;
        child.remaining = execution->quantity >= child.remaining ? 0 : child.remaining - execution->quantity;
        terminal = child.remaining == 0;
    } else if (std::holds_alternative<OrderCanceled>(event) ||
               std::holds_alternative<OrderRejected>(event)) {
        terminal = true;
    }

    if (!terminal) {
        return;
    }
    parent.children.erase(foundChild);
    if (parent.children.empty()) {
        dispatchSweep(parent.parentOrderId);
    }
}

void OrderRouter::finishParent(OrderId parentOrderId)
{
    const auto found = parents_.find(parentOrderId);
    if (found == parents_.end() || !found->second.children.empty()) {
        return;
    }
    auto parent = std::move(found->second);
    parents_.erase(found);

    if (parent.remaining == 0) {
        if (parent.replacement) {
            exchange_.messageHandler().sendOrderEvent(parent.request.agentId, OrderEvent{OrderRejected{
                .timestamp = exchange_.now(),
                .agentId = parent.request.agentId,
                .userRef = parent.replacement->replacementUserRef,
                .orderId = parent.parentOrderId,
                .reason = RejectReason::UnknownOrder,
            }});
        }
        return;
    }

    if (!exchange_.acceptsOrders()) {
        sendParentCancellation(parent, parent.remaining, CancelReason::Closed);
    } else if (parent.cancelPending || parent.request.tif == TimeInForce::ImmediateOrCancel) {
        sendParentCancellation(parent, parent.remaining);
    } else {
        auto request = parent.request;
        request.quantity = parent.remaining;
        request.routing = RoutingInstruction::DoNotRoute;
        exchange_.processAcceptedRoutedParent(parent.parentOrderId, std::move(request));
    }
    if (parent.replacement && exchange_.acceptsOrders()) {
        submitReplacement(parent, *parent.replacement);
    }
}

void OrderRouter::sendParentCancellation(
    const ParentOrder& parent,
    Quantity canceledQuantity,
    std::optional<CancelReason> reason)
{
    if (canceledQuantity == 0) {
        return;
    }
    exchange_.messageHandler().sendOrderEvent(parent.request.agentId, OrderEvent{OrderCanceled{
        .timestamp = exchange_.now(),
        .orderId = parent.parentOrderId,
        .agentId = parent.request.agentId,
        .userRef = parent.request.userRef,
        .canceledQuantity = canceledQuantity,
        .reason = reason.value_or(parent.request.tif == TimeInForce::ImmediateOrCancel
                ? CancelReason::ImmediateOrCancel
                : CancelReason::UserRequested),
    }});
}

void OrderRouter::submitReplacement(const ParentOrder& parent, const ReplaceOrderRequest& replacement)
{
    auto request = parent.request;
    request.userRef = replacement.replacementUserRef;
    request.quantity = replacement.quantity;
    request.price = replacement.price;
    request.tif = replacement.tif;
    if (!tryRoute(request)) {
        exchange_.submit(std::move(request));
    }
}

}
