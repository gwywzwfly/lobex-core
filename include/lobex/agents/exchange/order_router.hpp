#pragma once

#include "lobex/messages/agent_messages.hpp"

#include <map>
#include <limits>
#include <optional>
#include <vector>

namespace lobex {

class Exchange;

class OrderRouter {
public:
    explicit OrderRouter(Exchange& exchange);

    void onSimulationStarting();
    void onProtectedQuoteUpdate(const std::vector<MarketData>& venueQuotes);

    [[nodiscard]] bool tryRoute(NewOrderRequest request);
    [[nodiscard]] bool cancel(const CancelRequest& request);
    [[nodiscard]] bool replace(const ReplaceOrderRequest& request);
    void registerInbound(const RoutingContext& context, UserRef childUserRef, Quantity quantity);
    void bindInboundOrder(std::uint64_t routeId, OrderId childOrderId);
    [[nodiscard]] std::optional<RoutingContext> routingContextFor(const OrderEvent& event);
    void onRoutedEvent(const RoutingContext& context, const OrderEvent& event);

private:
    struct QuoteVersion {
        Sequence sourceSequence{};
        Timestamp sourceTimestamp{};
        OrderId orderId{};
        Price price{};
        Quantity quantity{};

        bool operator==(const QuoteVersion&) const = default;
    };

    struct RouteDestination {
        MarketId marketId;
        Quantity quantity{};
        QuoteVersion quoteVersion;
    };

    struct ChildOrder {
        std::uint64_t routeId{};
        UserRef userRef{};
        MarketId destinationMarketId;
        Quantity remaining{};
        std::optional<OrderId> orderId;
    };

    struct ParentOrder {
        NewOrderRequest request;
        OrderId parentOrderId{};
        Quantity remaining{};
        std::map<std::uint64_t, ChildOrder> children;
        std::map<MarketId, QuoteVersion> attemptedQuotes;
        bool cancelPending{};
        std::optional<ReplaceOrderRequest> replacement;
    };

    struct InboundOrder {
        RoutingContext context;
        Quantity remaining{};
        std::optional<OrderId> childOrderId;
    };

    [[nodiscard]] std::vector<RouteDestination> destinationsFor(
        const NewOrderRequest& request,
        const std::map<MarketId, QuoteVersion>& attemptedQuotes,
        Quantity quantity) const;
    [[nodiscard]] MarketData localProtectedQuote(const Symbol& symbol) const;
    [[nodiscard]] static QuoteVersion quoteVersion(const MarketData& data, Side incomingSide);
    void dispatchSweep(OrderId parentOrderId);
    void dispatchChild(ParentOrder& parent, RouteDestination destination);
    void sendChildCancellation(ParentOrder& parent, ChildOrder& child);
    void finishParent(OrderId parentOrderId);
    void sendParentCancellation(
        const ParentOrder& parent,
        Quantity canceledQuantity,
        std::optional<CancelReason> reason = std::nullopt);
    void submitReplacement(const ParentOrder& parent, const ReplaceOrderRequest& replacement);

    Exchange& exchange_;
    std::map<Symbol, std::map<MarketId, MarketData>> venueQuotesBySymbol_;
    std::map<OrderId, ParentOrder> parents_;
    std::map<std::uint64_t, InboundOrder> inboundByRouteId_;
    std::map<OrderId, std::uint64_t> inboundRouteByChildOrder_;
    std::map<UserRef, std::uint64_t> inboundRouteByChildUserRef_;
    std::uint64_t nextRouteId_{1};


    UserRef nextChildUserRef_{std::numeric_limits<UserRef>::max()};
};

}
