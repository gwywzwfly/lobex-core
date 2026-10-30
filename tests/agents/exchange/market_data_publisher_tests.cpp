#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/agents/trading/market_data_book.hpp"
#include "lobex/agents/exchange/market_data_publisher.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

template <typename T>
const T& payload(const MarketDataPublication& publication)
{
    const auto* value = std::get_if<T>(publication.payload.get());
    require(value != nullptr, "publication has the expected native payload type");
    return *value;
}

void broadcast_payload_survives_publication_and_later_book_changes()
{
    Exchange exchange({.symbols = {"XYZ"}, .selfMatchPrevention = false});
    auto& publisher = exchange.marketDataPublisher();
    for (AgentId subscriber : {99, 100}) {
        require(publisher.apply(exchange, {.subscriber = subscriber, .symbol = "XYZ",
            .feedType = MarketDataFeedType::OrderMutations, .sendInitialSnapshot = false}),
            "both recipients subscribe to the mutation stream");
    }
    const auto id = exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell,
        .quantity = 3, .price = 105});
    const auto first = publisher.duePublications(exchange, 0);
    require(first.size() == 2 && first[0].recipient != first[1].recipient &&
        first[0].payload == first[1].payload,
        "one immutable feed payload must serve both independent recipients");
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy,
        .quantity = 1, .price = 105});
    const auto next = publisher.duePublications(exchange, 0);
    require(!next.empty() && first[0].payload != next[0].payload,
        "later mutations must have their own payload lifetime");
    const auto& original = std::get<PublicOrderAdded>(payload<MarketDataIncrementalMessage>(first[0]).mutation);
    require(original.orderId == id && original.quantity == 3,
        "queued publications must preserve their original values after pending records are cleared and the book changes");
}

void cda_snapshot_publishes_aggregate_best_level_quantity()
{
    Exchange exchange({.symbols = {"XYZ"}, .selfMatchPrevention = false});
    const auto oldestAsk = exchange.submit({
        .agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 105});
    exchange.submit({
        .agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 105});

    const auto data = exchange.marketDataPublisher().snapshot(exchange, "XYZ", 7, 1);
    require(data.hasBestAsk && data.bestAskPrice == 105, "snapshot exposes the best ask price");
    require(data.bestAskOrderId == oldestAsk, "snapshot retains the oldest order identifier at the best price");
    require(data.bestAskQuantity == 7, "snapshot publishes aggregate displayed size at the best price");
    require(data.askDepth.size() == 1 && data.askDepth.front().quantity == 7,
        "top-of-book quantity agrees with level-one depth");
    require(data.sourceSequence == 2, "snapshot identifies the last included book mutation");
}

void full_feed_has_one_record_per_book_mutation()
{
    Exchange exchange({.symbols = {"XYZ"}, .selfMatchPrevention = false});
    auto& publisher = exchange.marketDataPublisher();
    require(publisher.apply(exchange, {
        .subscriber = 99,
        .symbol = "XYZ",
        .feedType = MarketDataFeedType::OrderMutations,
        .sendInitialSnapshot = false,
    }), "full mutation subscription is accepted");

    const auto first = exchange.submit({
        .agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 105});
    const auto second = exchange.submit({
        .agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 105});
    exchange.submit({
        .agentId = 3, .symbol = "XYZ", .side = Side::Buy, .quantity = 6, .price = 105});

    const auto publications = publisher.duePublications(exchange, exchange.now());
    require(publications.size() == 4,
        "two adds and two resting-order fills produce exactly four public book mutations");
    for (std::size_t index = 0; index < publications.size(); ++index) {
        const auto& message = payload<MarketDataIncrementalMessage>(publications[index]);
        require(message.header.marketId == exchange.marketId() &&
                message.header.channel == MarketDataFeedType::OrderMutations &&
                message.header.feedSequence == index + 1 &&
                message.header.sourceMutationSequence == index + 1,
            "the full mutation feed is contiguous within its venue and symbol stream");
    }
    require(std::get<PublicOrderAdded>(payload<MarketDataIncrementalMessage>(publications[0]).mutation).orderId == first &&
            std::get<PublicOrderAdded>(payload<MarketDataIncrementalMessage>(publications[1]).mutation).orderId == second,
        "order additions preserve public order identity");
    const auto& finalExecution = std::get<PublicOrderExecuted>(
        payload<MarketDataIncrementalMessage>(publications.back()).mutation);
    require(finalExecution.orderId == second && finalExecution.remainingQuantity == 1,
        "partial execution publishes the precise resting-order remainder");
}

void aggregate_depth_is_absolute_and_emitted_per_mutation()
{
    Exchange exchange({.symbols = {"XYZ"}, .selfMatchPrevention = false});
    auto& publisher = exchange.marketDataPublisher();
    require(publisher.apply(exchange, {
        .subscriber = 7,
        .symbol = "XYZ",
        .depthLevels = 2,
        .feedType = MarketDataFeedType::AggregateDepth,
        .sendInitialSnapshot = false,
    }), "aggregate depth subscription is accepted");

    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 105});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 105});
    const auto publications = publisher.duePublications(exchange, 0);
    require(publications.size() == 2, "same-level mutations are not coalesced");
    const auto& first = payload<DepthUpdateMessage>(publications[0]);
    const auto& second = payload<DepthUpdateMessage>(publications[1]);
    require(first.level.totalQuantity == 3 && first.level.orderCount == 1 &&
            second.level.totalQuantity == 7 && second.level.orderCount == 2,
        "each depth update carries the absolute post-mutation level state");
    require(first.header.sourceMutationSequence == 1 && second.header.sourceMutationSequence == 2,
        "depth projections retain their authoritative source mutation cursor");
}

void executions_have_one_trade_projection()
{
    Exchange exchange({.symbols = {"XYZ"}, .selfMatchPrevention = false});
    auto& publisher = exchange.marketDataPublisher();
    require(publisher.apply(exchange, {
        .subscriber = 4,
        .symbol = "XYZ",
        .feedType = MarketDataFeedType::Trades,
        .sendInitialSnapshot = false,
    }), "trade subscription is accepted");
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 100});
    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    const auto publications = publisher.duePublications(exchange, 0);
    require(publications.size() == 1, "one execution creates one trade print rather than participant duplicates");
    const auto& trade = payload<TradePrintMessage>(publications.front());
    require(trade.trade.executionId == exchange.trades().front().tradeId &&
            trade.trade.quantity == 2 && trade.trade.aggressorSide == Side::Buy,
        "trade projection shares the canonical execution identity and aggressor side");
}

void order_history_includes_immediate_fills_and_nonresting_cancellations_once()
{
    Exchange exchange({.symbols = {"XYZ"}, .selfMatchPrevention = false});
    auto& publisher = exchange.marketDataPublisher();
    require(publisher.apply(exchange, {.subscriber = 99, .symbol = "XYZ",
        .feedType = MarketDataFeedType::OrderHistory, .sendInitialSnapshot = false}),
        "HBL can subscribe to the complete accepted-offer history");
    require(publisher.apply(exchange, {.subscriber = 98, .symbol = "XYZ",
        .feedType = MarketDataFeedType::OrderMutations, .sendInitialSnapshot = false}),
        "book reconstruction remains a separate feed");
    exchange.submit({.agentId = 1, .userRef = 10, .symbol = "XYZ", .side = Side::Sell,
        .quantity = 2, .price = 100});
    const auto immediate = exchange.submit({.agentId = 2, .userRef = 20, .symbol = "XYZ",
        .side = Side::Buy, .quantity = 1, .price = 101});
    const auto partial = exchange.submit({.agentId = 3, .userRef = 30, .symbol = "XYZ",
        .side = Side::Buy, .quantity = 3, .price = 100});
    const auto ioc = exchange.submit({.agentId = 4, .userRef = 40, .symbol = "XYZ",
        .side = Side::Buy, .quantity = 4, .price = 90, .tif = TimeInForce::ImmediateOrCancel});
    exchange.cancel({.agentId = 3, .userRef = 30, .remainingQuantity = 1});
    exchange.cancel({.agentId = 3, .userRef = 30});
    std::vector<OrderHistoryMessage> history;
    std::vector<MarketDataIncrementalMessage> mutations;
    for (const auto& publication : publisher.duePublications(exchange, 0)) {
        if (publication.recipient == 99) history.push_back(payload<OrderHistoryMessage>(publication));
        else mutations.push_back(payload<MarketDataIncrementalMessage>(publication));
    }
    require(history.size() == 9 && mutations.size() == 6,
        "complete offer history has four acceptances, two trades and three cancellations; book feed stays unchanged");
    for (std::size_t i = 0; i < history.size(); ++i) {
        require(history[i].header.feedSequence == i + 1 && history[i].header.symbol == "XYZ" &&
            history[i].header.channel == MarketDataFeedType::OrderHistory,
            "offer-history sequence is contiguous independently of book mutation cursors");
    }
    require(std::get<OrderAccepted>(history[1].event).orderId == immediate &&
        std::get<Trade>(history[2].event).quantity == 1,
        "an aggressive order is observed at its submitted limit before its immediate fill");
    const auto& accepted = std::get<OrderAccepted>(history[3].event);
    require(accepted.orderId == partial && accepted.quantity == 3 && accepted.userRef == 0,
        "partial aggressors retain their original offer quantity without publishing private client references");
    require(std::get<OrderCanceled>(history[6].event).orderId == ioc &&
        std::get<OrderCanceled>(history[6].event).canceledQuantity == 4 &&
        std::get<OrderCanceled>(history[6].event).userRef == 0,
        "a nonresting IOC cancellation is visible exactly once");
    require(publisher.duePublications(exchange, 0).empty(), "drained history is not redelivered");
}

void history_subscription_cursor_handles_events_without_book_mutations()
{
    Exchange exchange({.symbols = {"XYZ"}});
    auto& publisher = exchange.marketDataPublisher();
    exchange.submit({.agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy,
        .quantity = 1, .price = 90, .tif = TimeInForce::ImmediateOrCancel});
    require(publisher.apply(exchange, {.subscriber = 99, .symbol = "XYZ",
        .feedType = MarketDataFeedType::OrderHistory, .sendInitialSnapshot = false}),
        "history-only subscription is accepted");
    require(publisher.duePublications(exchange, 0).empty(),
        "new subscriptions do not receive queued history from before the subscription");
    exchange.submit({.agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Buy,
        .quantity = 1, .price = 90, .tif = TimeInForce::ImmediateOrCancel});
    const auto publications = publisher.duePublications(exchange, 0);
    require(publications.size() == 2 && publisher.mutationSequence("XYZ") == 0 &&
        payload<OrderHistoryMessage>(publications.front()).header.feedSequence == 3 &&
        payload<OrderHistoryMessage>(publications.back()).header.feedSequence == 4,
        "history is delivered even when accept/cancel events produce no book mutations");
}

void sampled_snapshots_are_explicit_and_throttled()
{
    Exchange exchange({.symbols = {"XYZ"}});
    auto& publisher = exchange.marketDataPublisher();
    require(publisher.apply(exchange, {
        .subscriber = 5,
        .symbol = "XYZ",
        .depthLevels = 1,
        .frequency = 5,
        .feedType = MarketDataFeedType::SampledSnapshots,
    }), "sampled snapshot subscription is accepted");
    require(!publisher.apply(exchange, {
        .subscriber = 6,
        .symbol = "XYZ",
        .frequency = 5,
        .feedType = MarketDataFeedType::AggregateDepth,
    }), "mutation feeds reject throttling");

    const auto initial = publisher.subscriptionSnapshot(exchange, {
        .subscriber = 5,
        .symbol = "XYZ",
        .depthLevels = 1,
        .frequency = 5,
        .feedType = MarketDataFeedType::SampledSnapshots,
    });
    exchange.submit({.agentId = 90, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 100});
    const auto first = publisher.duePublications(exchange, 0);
    exchange.submit({.agentId = 91, .symbol = "XYZ", .side = Side::Sell, .quantity = 4, .price = 100});
    const auto suppressed = publisher.duePublications(exchange, 1);
    const auto due = publisher.duePublications(exchange, 5);
    require(!initial.hasBestAsk && first.empty() && suppressed.empty() && due.size() == 1,
        "the initial image starts the explicit sampled-product frequency window");
    require(payload<MarketDataMessage>(due.front()).data.bestAskQuantity == 6,
        "the next sampled image contains the current book state");
}

void subscriptions_are_typed_unique_and_removable()
{
    Exchange exchange({.symbols = {"XYZ"}});
    auto& publisher = exchange.marketDataPublisher();
    require(publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::OrderMutations}) &&
            publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::AggregateDepth}),
        "one participant may select multiple independent feed products");
    require(publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::OrderMutations, .subscribe = false}) &&
            !publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::OrderMutations, .subscribe = false}) &&
            publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::AggregateDepth, .subscribe = false}),
        "unsubscribing one product preserves the others");
    require(publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::AggregateDepth}),
        "removed products may be subscribed again");
    publisher.removeSubscriber(9);
    require(!publisher.apply(exchange, {.subscriber = 9, .symbol = "XYZ",
                .feedType = MarketDataFeedType::AggregateDepth, .subscribe = false}),
        "disconnect removes every product for the participant");
}

void venue_scoped_sequences_may_overlap_safely()
{
    Exchange first(MarketVenueConfig{.id = "A", .exchangeId = 100,
        .exchange = ExchangeConfig{.symbols = {"XYZ"}}});
    Exchange second(MarketVenueConfig{.id = "B", .exchangeId = 101,
        .exchange = ExchangeConfig{.symbols = {"XYZ"}}});
    require(first.marketDataPublisher().apply(first, {.subscriber = 1, .symbol = "XYZ",
                .feedType = MarketDataFeedType::OrderMutations, .sendInitialSnapshot = false}) &&
            second.marketDataPublisher().apply(second, {.subscriber = 1, .symbol = "XYZ",
                .feedType = MarketDataFeedType::OrderMutations, .sendInitialSnapshot = false}),
        "both venue-scoped subscriptions are accepted");
    first.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    second.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    const auto a = payload<MarketDataIncrementalMessage>(
        first.marketDataPublisher().duePublications(first, 0).front());
    const auto b = payload<MarketDataIncrementalMessage>(
        second.marketDataPublisher().duePublications(second, 0).front());
    require(a.header.sourceMutationSequence == 1 && b.header.sourceMutationSequence == 1 &&
            a.header.marketId == "A" && b.header.marketId == "B",
        "equal numeric sequences are unambiguous because venue is part of the stream identity");
}

void subscription_snapshot_is_an_atomic_cursor()
{
    Exchange exchange({.symbols = {"XYZ"}});
    auto& publisher = exchange.marketDataPublisher();
    exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    const MarketDataSubscriptionMessage request{
        .subscriber = 7,
        .symbol = "XYZ",
        .feedType = MarketDataFeedType::AggregateDepth,
    };
    require(publisher.apply(exchange, request), "late aggregate subscription is accepted");
    const auto initial = publisher.subscriptionSnapshot(exchange, request);
    require(initial.sourceSequence == 1 && initial.bestBidPrice == 99,
        "initial snapshot includes the mutation at its advertised cursor");
    require(publisher.duePublications(exchange, 0).empty(),
        "queued deltas already represented by the initial snapshot are not replayed");

    exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    const auto next = publisher.duePublications(exchange, 0);
    require(next.size() == 1 &&
            payload<DepthUpdateMessage>(next.front()).header.sourceMutationSequence == 2,
        "the first post-snapshot delta is the next mutation cursor");
}

void aggregate_book_reconstruction_reveals_the_next_level()
{
    Exchange exchange({.symbols = {"XYZ"}});
    const auto best = exchange.submit({
        .agentId = 1, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    exchange.submit({
        .agentId = 2, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 3, .price = 99});
    auto& publisher = exchange.marketDataPublisher();
    const MarketDataSubscriptionMessage request{
        .subscriber = 7,
        .symbol = "XYZ",
        .depthLevels = 1,
        .feedType = MarketDataFeedType::AggregateDepth,
    };
    require(publisher.apply(exchange, request), "aggregate reconstruction subscription is accepted");
    MarketDataBook reconstructed;
    reconstructed.reset(publisher.subscriptionSnapshot(exchange, request));
    (void)publisher.duePublications(exchange, 0);

    exchange.cancel({.agentId = 1, .userRef = 1});
    const auto updates = publisher.duePublications(exchange, 0);
    require(updates.size() == 1 && reconstructed.apply(payload<DepthUpdateMessage>(updates.front())),
        "the absolute removal delta applies after the snapshot cursor");
    const auto top = reconstructed.view(1);
    require(top.hasBestBid && top.bestBidPrice == 99 && top.bidDepth.size() == 1 &&
            top.bidDepth.front().quantity == 3,
        "the full reconstructed state exposes the next level without another snapshot");
}

}

int main()
{
    broadcast_payload_survives_publication_and_later_book_changes();
    cda_snapshot_publishes_aggregate_best_level_quantity();
    full_feed_has_one_record_per_book_mutation();
    aggregate_depth_is_absolute_and_emitted_per_mutation();
    executions_have_one_trade_projection();
    order_history_includes_immediate_fills_and_nonresting_cancellations_once();
    history_subscription_cursor_handles_events_without_book_mutations();
    sampled_snapshots_are_explicit_and_throttled();
    subscriptions_are_typed_unique_and_removable();
    venue_scoped_sequences_may_overlap_safely();
    subscription_snapshot_is_an_atomic_cursor();
    aggregate_book_reconstruction_reveals_the_next_level();
    std::cout << "lobex market data publisher tests passed\n";
    return 0;
}
