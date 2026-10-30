#include "lobex/agents/exchange/market_data_publisher.hpp"

#include "lobex/agents/exchange/exchange.hpp"

#include <algorithm>
#include <limits>
#include <type_traits>
#include <utility>

namespace lobex {
namespace {

[[nodiscard]] bool sameProtectedQuote(const MarketData& lhs, const MarketData& rhs)
{
    return lhs.marketId == rhs.marketId && lhs.symbol == rhs.symbol &&
        lhs.hasBestBid == rhs.hasBestBid && lhs.bestBidMarketId == rhs.bestBidMarketId &&
        lhs.bestBidOrderId == rhs.bestBidOrderId && lhs.bestBidPrice == rhs.bestBidPrice &&
        lhs.bestBidQuantity == rhs.bestBidQuantity && lhs.hasBestAsk == rhs.hasBestAsk &&
        lhs.bestAskMarketId == rhs.bestAskMarketId && lhs.bestAskOrderId == rhs.bestAskOrderId &&
        lhs.bestAskPrice == rhs.bestAskPrice && lhs.bestAskQuantity == rhs.bestAskQuantity;
}

[[nodiscard]] std::pair<Side, Price> affectedLevel(const BookMutation& mutation)
{
    return std::visit([](const auto& value) {
        return std::pair{value.side, value.price};
    }, mutation);
}

[[nodiscard]] const MarketDataHeader* messageHeader(const MessagePayload& payload)
{
    return std::visit([](const auto& value) -> const MarketDataHeader* {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, MarketDataIncrementalMessage> ||
            std::is_same_v<T, DepthUpdateMessage> ||
            std::is_same_v<T, TradePrintMessage> ||
            std::is_same_v<T, VenueBboUpdateMessage> ||
            std::is_same_v<T, MarketStatusMessage> ||
            std::is_same_v<T, BatchAuctionMessage> ||
            std::is_same_v<T, OrderHistoryMessage>) return &value.header;
        return nullptr;
    }, payload);
}

}

MarketData MarketDataPublisher::liveSnapshot(
    const Exchange& exchange,
    const Symbol& symbol,
    std::uint64_t requestId,
    std::size_t depthLevels,
    bool includeOrders) const
{
    const auto levels = std::max<std::size_t>(1, depthLevels);
    const auto bid = exchange.bestBid(symbol);
    const auto ask = exchange.bestAsk(symbol);
    MarketData data{
        .marketId = exchange.marketId(),
        .symbol = symbol,
        .requestId = requestId,
        .timestamp = exchange.now(),
        .sourceSequence = mutationSequence(symbol),
        .sessionState = exchange.sessionState(),
        .hasBestBid = bid.has_value(),
        .bestBidMarketId = bid ? exchange.marketId() : MarketId{},
        .bestBidOrderId = bid ? bid->firstOrderId : 0,
        .bestBidPrice = bid ? bid->price : 0,
        .bestBidQuantity = bid ? bid->quantity : 0,
        .hasBestAsk = ask.has_value(),
        .bestAskMarketId = ask ? exchange.marketId() : MarketId{},
        .bestAskOrderId = ask ? ask->firstOrderId : 0,
        .bestAskPrice = ask ? ask->price : 0,
        .bestAskQuantity = ask ? ask->quantity : 0,
        .bidDepth = exchange.depth(symbol, Side::Buy, levels),
        .askDepth = exchange.depth(symbol, Side::Sell, levels),
        .bidOrders = {},
        .askOrders = {},
    };
    if (const auto lastTrade = exchange.lastTradePrice(symbol)) {
        data.hasLastTrade = true;
        data.lastTradePrice = *lastTrade;
    }
    if (includeOrders) {
        const auto append = [](const std::vector<Order>& orders, std::vector<PublicOrder>& output) {
            output.reserve(orders.size());
            for (const auto& order : orders) {
                output.push_back(PublicOrder{
                    .orderId = order.id,
                    .side = order.side,
                    .price = *order.price,
                    .quantity = order.quantity,
                    .receivedAt = order.receivedAt,
                    .prioritySequence = order.sequence,
                });
            }
        };
        append(exchange.book(symbol).orders(Side::Buy), data.bidOrders);
        append(exchange.book(symbol).orders(Side::Sell), data.askOrders);
    }
    return data;
}

MarketData MarketDataPublisher::snapshot(
    const Exchange& exchange,
    const Symbol& symbol,
    std::uint64_t requestId,
    std::size_t depthLevels) const
{
    if (exchange.engineType() == EngineType::FrequentBatchAuction) {
        const auto published = publishedFbaMarketData_.find(symbol);
        if (published == publishedFbaMarketData_.end()) {
            MarketData data{};
            data.marketId = exchange.marketId();
            data.symbol = symbol;
            data.requestId = requestId;
            data.timestamp = exchange.now();
            data.sessionState = exchange.sessionState();
            return data;
        }
        auto data = published->second;
        data.requestId = requestId;
        const auto levels = std::max<std::size_t>(1, depthLevels);
        if (data.bidDepth.size() > levels) data.bidDepth.resize(levels);
        if (data.askDepth.size() > levels) data.askDepth.resize(levels);
        return data;
    }
    return liveSnapshot(exchange, symbol, requestId, depthLevels, false);
}

MarketData MarketDataPublisher::subscriptionSnapshot(
    const Exchange& exchange,
    const MarketDataSubscriptionMessage& request) const
{
    const auto setFeedCursor = [this, &exchange, &request](MarketData data) {
        if (request.feedType == MarketDataFeedType::VenueBbo) {
            const auto& sequences = exchange.engineType() == EngineType::FrequentBatchAuction
                ? drainedFeedSequences_ : feedSequences_;
            const auto selectedSymbol = sequences.find(request.symbol);
            if (selectedSymbol == sequences.end()) {
                data.sourceSequence = 0;
            } else {
                const auto channel = selectedSymbol->second.find(MarketDataFeedType::VenueBbo);
                data.sourceSequence = channel == selectedSymbol->second.end() ? 0 : channel->second;
            }
        }
        return data;
    };
    if (exchange.engineType() == EngineType::FrequentBatchAuction) {
        const auto fullBook = request.feedType == MarketDataFeedType::OrderMutations ||
            request.feedType == MarketDataFeedType::AggregateDepth;
        return setFeedCursor(snapshot(exchange, request.symbol, 0,
            fullBook ? std::numeric_limits<std::size_t>::max() :
                       request.feedType == MarketDataFeedType::VenueBbo ? 1 : request.depthLevels));
    }
    const auto fullBook = request.feedType == MarketDataFeedType::OrderMutations ||
        request.feedType == MarketDataFeedType::AggregateDepth;
    const auto levels = fullBook ? std::numeric_limits<std::size_t>::max() : request.depthLevels;
    return setFeedCursor(liveSnapshot(exchange, request.symbol, 0, levels,
        request.feedType == MarketDataFeedType::OrderMutations));
}

void MarketDataPublisher::releaseBatchReport(const Exchange& exchange, const BatchAuctionReport& report)
{
    MarketData data{
        .marketId = exchange.marketId(),
        .symbol = report.symbol,
        .timestamp = report.reportTimestamp,
        .sourceSequence = mutationSequence(report.symbol),
        .sessionState = exchange.sessionState(),
        .hasBestBid = !report.restingBids.empty(),
        .bestBidMarketId = report.restingBids.empty() ? MarketId{} : exchange.marketId(),
        .bestBidPrice = report.restingBids.empty() ? 0 : report.restingBids.front().price,
        .bestBidQuantity = report.restingBids.empty() ? 0 : report.restingBids.front().quantity,
        .hasBestAsk = !report.restingAsks.empty(),
        .bestAskMarketId = report.restingAsks.empty() ? MarketId{} : exchange.marketId(),
        .bestAskPrice = report.restingAsks.empty() ? 0 : report.restingAsks.front().price,
        .bestAskQuantity = report.restingAsks.empty() ? 0 : report.restingAsks.front().quantity,
        .hasLastTrade = report.hasLastTrade,
        .lastTradePrice = report.lastTradePrice,
        .bidDepth = {},
        .askDepth = {},
        .bidOrders = {},
        .askOrders = {},
    };
    data.bidDepth.reserve(report.restingBids.size());
    for (const auto& level : report.restingBids) data.bidDepth.push_back({level.price, level.quantity});
    data.askDepth.reserve(report.restingAsks.size());
    for (const auto& level : report.restingAsks) data.askDepth.push_back({level.price, level.quantity});
    const auto append = [](const std::vector<Order>& orders, std::vector<PublicOrder>& output) {
        output.reserve(orders.size());
        for (const auto& order : orders) {
            output.push_back(PublicOrder{
                .orderId = order.id,
                .side = order.side,
                .price = *order.price,
                .quantity = order.quantity,
                .receivedAt = order.receivedAt,
                .prioritySequence = order.sequence,
            });
        }
    };
    append(exchange.book(report.symbol).orders(Side::Buy), data.bidOrders);
    append(exchange.book(report.symbol).orders(Side::Sell), data.askOrders);
    publishedFbaMarketData_[report.symbol] = std::move(data);
    auto header = nextHeader(report.symbol, MarketDataFeedType::BatchAuction,
        mutationSequence(report.symbol), report.reportTimestamp);
    header.marketId = exchange.marketId();
    pendingFeedEvents_.push_back(PendingFeedEvent{
        .symbol = report.symbol,
        .feedType = MarketDataFeedType::BatchAuction,
        .payload = BatchAuctionMessage{.header = header, .report = report},
    });
}

bool MarketDataPublisher::apply(const Exchange& exchange, const MarketDataSubscriptionMessage& request)
{
    if (request.symbol.empty()) return false;
    if (!request.subscribe) {
        const auto subscriber = subscriptions_.find(request.subscriber);
        if (subscriber == subscriptions_.end()) return false;
        const auto symbol = subscriber->second.find(request.symbol);
        if (symbol == subscriber->second.end()) return false;
        const auto changed = symbol->second.erase(request.feedType) != 0;
        if (symbol->second.empty()) subscriber->second.erase(symbol);
        if (subscriber->second.empty()) subscriptions_.erase(subscriber);
        return changed;
    }
    if (request.feedType != MarketDataFeedType::SampledSnapshots && request.frequency != 0) return false;
    const auto initial = request.sendInitialSnapshot
        ? subscriptionSnapshot(exchange, request)
        : liveSnapshot(exchange, request.symbol, 0, 1, false);
    const auto symbolSequences = feedSequences_.find(request.symbol);
    const auto feedSequence = symbolSequences == feedSequences_.end() ? 0 : [&] {
        const auto found = symbolSequences->second.find(request.feedType);
        return found == symbolSequences->second.end() ? Sequence{} : found->second;
    }();
    subscriptions_[request.subscriber][request.symbol][request.feedType] = MarketDataSubscription{
        .depthLevels = std::max<std::size_t>(1, request.depthLevels),
        .frequency = request.frequency,
        .startSourceSequence = initial.sourceSequence,
        .startFeedSequence = request.sendInitialSnapshot && request.feedType == MarketDataFeedType::VenueBbo
            ? initial.sourceSequence : feedSequence,
        .lastSent = request.sendInitialSnapshot && request.feedType == MarketDataFeedType::SampledSnapshots
            ? std::optional<Timestamp>{exchange.now()} : std::nullopt,
    };
    return true;
}

void MarketDataPublisher::removeSubscriber(AgentId subscriber)
{
    subscriptions_.erase(subscriber);
}

MarketDataHeader MarketDataPublisher::nextHeader(
    const Symbol& symbol,
    MarketDataFeedType feedType,
    Sequence sourceSequence,
    Timestamp timestamp)
{
    return MarketDataHeader{
        .marketId = {},
        .channel = feedType,
        .symbol = symbol,
        .feedSequence = ++feedSequences_[symbol][feedType],
        .sourceMutationSequence = sourceSequence,
        .exchangeTimestamp = timestamp,
    };
}

void MarketDataPublisher::recordMutation(
    Exchange& exchange, const Symbol& symbol, BookMutation mutation)
{
    const auto sourceSequence = ++mutationSequences_[symbol];
    auto mutationHeader = nextHeader(
        symbol, MarketDataFeedType::OrderMutations, sourceSequence, exchange.now());
    mutationHeader.marketId = exchange.marketId();
    exchange.recordMarketDataMutation(mutationHeader, mutation);
    pendingFeedEvents_.push_back(PendingFeedEvent{
        .symbol = symbol,
        .feedType = MarketDataFeedType::OrderMutations,
        .payload = MarketDataIncrementalMessage{.header = mutationHeader, .mutation = mutation},
    });

    const auto [side, price] = affectedLevel(mutation);
    auto depthHeader = nextHeader(
        symbol, MarketDataFeedType::AggregateDepth, sourceSequence, exchange.now());
    depthHeader.marketId = exchange.marketId();
    pendingFeedEvents_.push_back(PendingFeedEvent{
        .symbol = symbol,
        .feedType = MarketDataFeedType::AggregateDepth,
        .payload = DepthUpdateMessage{
            .header = depthHeader,
            .level = LevelUpdated{
                .side = side,
                .price = price,
                .totalQuantity = exchange.book(symbol).quantityAt(side, price),
                .orderCount = exchange.book(symbol).orderCountAt(side, price),
            },
            .bbo = liveSnapshot(exchange, symbol, 0, 1, false),
        },
    });
    queueBboIfChanged(exchange, symbol, sourceSequence);
}

void MarketDataPublisher::recordTrade(
    const Exchange& exchange, const Trade& trade, std::optional<Side> aggressorSide)
{
    recordOrderHistory(exchange, trade.symbol, trade);
    for (const auto id : {trade.buyOrderId, trade.sellOrderId}) {
        const auto found = liveOrders_.find(id);
        if (found == liveOrders_.end()) continue;
        if (trade.quantity >= found->second.quantity) liveOrders_.erase(found);
        else found->second.quantity -= trade.quantity;
    }
    auto header = nextHeader(
        trade.symbol, MarketDataFeedType::Trades, mutationSequence(trade.symbol), trade.timestamp);
    header.marketId = exchange.marketId();
    pendingFeedEvents_.push_back(PendingFeedEvent{
        .symbol = trade.symbol,
        .feedType = MarketDataFeedType::Trades,
        .payload = TradePrintMessage{
            .header = header,
            .trade = TradePrint{
                .executionId = trade.tradeId,
                .buyOrderId = trade.buyOrderId,
                .sellOrderId = trade.sellOrderId,
                .price = trade.price,
                .quantity = trade.quantity,
                .aggressorSide = aggressorSide,
            },
        },
    });
}

void MarketDataPublisher::recordOrderEvent(const Exchange& exchange, const OrderEvent& event)
{
    if (const auto* accepted = std::get_if<OrderAccepted>(&event)) {
        liveOrders_.emplace(accepted->orderId, LiveOrder{accepted->symbol, accepted->quantity});
        auto publicEvent = *accepted;
        publicEvent.userRef = 0;
        recordOrderHistory(exchange, accepted->symbol, std::move(publicEvent));
    } else if (const auto* canceled = std::get_if<OrderCanceled>(&event)) {
        const auto found = liveOrders_.find(canceled->orderId);
        if (found == liveOrders_.end()) return;
        auto publicEvent = *canceled;
        publicEvent.userRef = 0;
        recordOrderHistory(exchange, found->second.symbol, std::move(publicEvent));
        if (canceled->canceledQuantity >= found->second.quantity) liveOrders_.erase(found);
        else found->second.quantity -= canceled->canceledQuantity;
    }
}

void MarketDataPublisher::recordOrderHistory(const Exchange& exchange, const Symbol& symbol,
    std::variant<OrderAccepted, OrderCanceled, Trade> event)
{
    const auto timestamp = std::visit([](const auto& value) { return value.timestamp; }, event);
    auto header = nextHeader(symbol, MarketDataFeedType::OrderHistory, mutationSequence(symbol), timestamp);
    header.marketId = exchange.marketId();
    pendingFeedEvents_.push_back(PendingFeedEvent{
        .symbol = symbol,
        .feedType = MarketDataFeedType::OrderHistory,
        .payload = OrderHistoryMessage{.header = header, .event = std::move(event)},
        .availableAt = exchange.engineType() == EngineType::FrequentBatchAuction
            ? std::numeric_limits<Timestamp>::max() : timestamp,
    });
}

void MarketDataPublisher::sealOrderHistory(const BatchAuctionReport& report)
{
    for (auto& pending : pendingFeedEvents_) {
        if (pending.feedType != MarketDataFeedType::OrderHistory || pending.symbol != report.symbol ||
            pending.availableAt != std::numeric_limits<Timestamp>::max()) continue;
        if (messageHeader(pending.payload)->exchangeTimestamp <= report.timestamp) {
            pending.availableAt = report.reportTimestamp;
        }
    }
}

void MarketDataPublisher::recordMarketStatus(const Exchange& exchange)
{
    for (const auto& symbol : exchange.config_.symbols) {
        auto header = nextHeader(symbol, MarketDataFeedType::MarketStatus,
            mutationSequence(symbol), exchange.now());
        header.marketId = exchange.marketId();
        pendingFeedEvents_.push_back(PendingFeedEvent{
            .symbol = symbol,
            .feedType = MarketDataFeedType::MarketStatus,
            .payload = MarketStatusMessage{
                .header = header,
                .status = MarketStatusUpdate{.state = exchange.sessionState()},
            },
        });
    }
}

void MarketDataPublisher::queueBboIfChanged(
    const Exchange& exchange, const Symbol& symbol, Sequence sourceSequence)
{
    auto data = liveSnapshot(exchange, symbol, 0, 1, false);
    const auto previous = lastVenueBbo_.find(symbol);
    if (previous != lastVenueBbo_.end() && sameProtectedQuote(previous->second, data)) return;
    lastVenueBbo_[symbol] = data;
    auto header = nextHeader(symbol, MarketDataFeedType::VenueBbo, sourceSequence, exchange.now());
    header.marketId = exchange.marketId();
    data.sourceSequence = header.feedSequence;
    pendingFeedEvents_.push_back(PendingFeedEvent{
        .symbol = symbol,
        .feedType = MarketDataFeedType::VenueBbo,
        .payload = VenueBboUpdateMessage{.header = header, .data = std::move(data)},
    });
}

std::vector<MarketDataPublication> MarketDataPublisher::duePublications(
    const Exchange& exchange, Timestamp now)
{
    std::vector<MarketDataPublication> result;
    std::vector<PendingFeedEvent> deferred;
    for (auto& pending : pendingFeedEvents_) {
        if (pending.availableAt > now) {
            deferred.push_back(std::move(pending));
            continue;
        }
        std::shared_ptr<const MessagePayload> sharedPayload;
        for (const auto& [subscriber, bySymbol] : subscriptions_) {
            const auto symbol = bySymbol.find(pending.symbol);
            if (symbol == bySymbol.end()) continue;
            const auto subscribedFeed = symbol->second.find(pending.feedType);
            if (subscribedFeed == symbol->second.end()) continue;
            const auto header = messageHeader(pending.payload);
            if (header == nullptr) continue;
            const auto usesFeedCursor = pending.feedType == MarketDataFeedType::VenueBbo ||
                pending.feedType == MarketDataFeedType::MarketStatus ||
                pending.feedType == MarketDataFeedType::BatchAuction ||
                pending.feedType == MarketDataFeedType::OrderHistory;
            if ((usesFeedCursor && header->feedSequence <= subscribedFeed->second.startFeedSequence) ||
                (!usesFeedCursor && header->sourceMutationSequence <= subscribedFeed->second.startSourceSequence)) {
                continue;
            }
            if (!sharedPayload) sharedPayload = std::make_shared<const MessagePayload>(pending.payload);
            result.push_back({.recipient = subscriber, .payload = sharedPayload});
        }
        const auto header = messageHeader(pending.payload);
        if (header != nullptr) drainedFeedSequences_[pending.symbol][pending.feedType] = header->feedSequence;
    }
    pendingFeedEvents_ = std::move(deferred);

    for (auto& [subscriber, bySymbol] : subscriptions_) {
        for (auto& [symbol, byFeed] : bySymbol) {
            const auto sampled = byFeed.find(MarketDataFeedType::SampledSnapshots);
            if (sampled == byFeed.end()) continue;
            auto& subscription = sampled->second;
            if (subscription.lastSent && subscription.frequency != 0 &&
                now < *subscription.lastSent + subscription.frequency) continue;
            subscription.lastSent = now;
            result.push_back({
                .recipient = subscriber,
                .payload = std::make_shared<const MessagePayload>(MarketDataMessage{.data = snapshot(
                    exchange, symbol, 0, subscription.depthLevels)}),
            });
        }
    }
    return result;
}

Sequence MarketDataPublisher::mutationSequence(const Symbol& symbol) const
{
    const auto found = mutationSequences_.find(symbol);
    return found == mutationSequences_.end() ? 0 : found->second;
}

}
