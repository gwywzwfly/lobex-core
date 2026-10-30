#pragma once

#include "lobex/core/trade.hpp"
#include "lobex/messages/agent_messages.hpp"

#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace lobex {

class Exchange;

struct MarketDataSubscription {
    std::size_t depthLevels{1};
    Timestamp frequency{};
    Sequence startSourceSequence{};
    Sequence startFeedSequence{};
    std::optional<Timestamp> lastSent;
};

struct MarketDataPublication {
    AgentId recipient{};
    // One immutable payload per feed event, shared across its subscribers.
    std::shared_ptr<const MessagePayload> payload;
};




class MarketDataPublisher {
public:
    [[nodiscard]] MarketData snapshot(
        const Exchange& exchange,
        const Symbol& symbol,
        std::uint64_t requestId,
        std::size_t depthLevels) const;
    [[nodiscard]] MarketData subscriptionSnapshot(
        const Exchange& exchange,
        const MarketDataSubscriptionMessage& request) const;

    void releaseBatchReport(const Exchange& exchange, const BatchAuctionReport& report);
    [[nodiscard]] bool apply(const Exchange& exchange, const MarketDataSubscriptionMessage& request);
    void removeSubscriber(AgentId subscriber);

    void recordMutation(Exchange& exchange, const Symbol& symbol, BookMutation mutation);
    void recordTrade(const Exchange& exchange, const Trade& trade, std::optional<Side> aggressorSide);
    void recordOrderEvent(const Exchange& exchange, const OrderEvent& event);
    void sealOrderHistory(const BatchAuctionReport& report);
    void recordMarketStatus(const Exchange& exchange);
    [[nodiscard]] std::vector<MarketDataPublication> duePublications(
        const Exchange& exchange, Timestamp now);

    [[nodiscard]] Sequence mutationSequence(const Symbol& symbol) const;

private:
    struct PendingFeedEvent {
        Symbol symbol;
        MarketDataFeedType feedType{MarketDataFeedType::OrderMutations};
        MessagePayload payload;
        Timestamp availableAt{};
    };

    using FeedSubscriptions = std::map<MarketDataFeedType, MarketDataSubscription>;
    using SymbolSubscriptions = std::map<Symbol, FeedSubscriptions>;

    [[nodiscard]] MarketData liveSnapshot(
        const Exchange& exchange,
        const Symbol& symbol,
        std::uint64_t requestId,
        std::size_t depthLevels,
        bool includeOrders) const;
    [[nodiscard]] MarketDataHeader nextHeader(
        const Symbol& symbol, MarketDataFeedType feedType, Sequence sourceSequence, Timestamp timestamp);
    void queueBboIfChanged(const Exchange& exchange, const Symbol& symbol, Sequence sourceSequence);
    void recordOrderHistory(const Exchange& exchange, const Symbol& symbol,
        std::variant<OrderAccepted, OrderCanceled, Trade> event);

    // Cancellations do not carry a symbol. Retain only live physical order
    // identities, including IOC orders that never enter the resting book.
    struct LiveOrder {
        Symbol symbol;
        Quantity quantity{};
    };
    std::map<OrderId, LiveOrder> liveOrders_;

    std::map<AgentId, SymbolSubscriptions> subscriptions_;
    std::map<Symbol, MarketData> publishedFbaMarketData_;
    std::map<Symbol, MarketData> lastVenueBbo_;
    std::map<Symbol, Sequence> mutationSequences_;
    std::map<Symbol, std::map<MarketDataFeedType, Sequence>> feedSequences_;
    std::map<Symbol, std::map<MarketDataFeedType, Sequence>> drainedFeedSequences_;
    std::vector<PendingFeedEvent> pendingFeedEvents_;
};

}
