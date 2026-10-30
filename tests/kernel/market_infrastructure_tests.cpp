#include "lobex/agents/base_agent.hpp"
#include "lobex/agents/sip/sip_agent.hpp"
#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/agents/trading/strategies/heuristic_belief_learning_agent.hpp"
#include "lobex/agents/trading/strategies/zip_agent.hpp"
#include "lobex/agents/exchange/venue_access_registry.hpp"
#include "lobex/agents/exchange/market_data_publisher.hpp"
#include "lobex/agents/exchange/order_router.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/constant_oracle.hpp"
#include "lobex/oracle/oracle.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <utility>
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

class CountingOracle final : public Oracle {
public:
    bool supportsSymbol(const Symbol&) const noexcept override { return true; }
    std::optional<Price> fundamentalValue(const Symbol&, Timestamp) const override
    {
        ++queries;
        return 100;
    }

    mutable std::size_t queries{};
};

class TradeRecordProbe final : public SimulationDataSink {
public:
    void record(const SimulationRecord& record) override
    {
        if (const auto* trade = std::get_if<TradeRecord>(&record.payload)) {
            trades.push_back(*trade);
        }
    }

    std::vector<TradeRecord> trades;
};

void exchange_executions_do_not_query_fundamentals()
{
    for (const auto engine : {EngineType::ContinuousDoubleAuction, EngineType::FrequentBatchAuction}) {
        auto oracle = std::make_shared<CountingOracle>();
        MarketSimulationConfig config;
        config.kernel.stopTime = 10;
        config.markets = {{.id = "A", .exchangeId = 100,
            .exchange = {.engine = engine, .symbols = {"XYZ"}, .batchInterval = 5}}};
        config.oracle = oracle;
        config.recording.enabled = false;
        MarketOrchestrator simulation(config);
        auto sink = std::make_unique<TradeRecordProbe>();
        auto* records = sink.get();
        simulation.addDataSink(std::move(sink));
        simulation.runUntil(0);
        auto& exchange = simulation.exchange("A");
        exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 100});
        exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
        simulation.runUntil(5);
        require(oracle->queries == 0, "CDA and FBA executions must not query the fundamental oracle");
        require(records->trades.size() == 1 && records->trades.front().trade.quantity == 2 &&
            records->trades.front().trade.price == 100 && !records->trades.front().fundamentalValue,
            "exchange instrumentation must retain execution facts without fundamental enrichment");
        require(exchange.trades().size() == 1 && exchange.lastTradePrice("XYZ") == 100,
            "removing fundamental enrichment must preserve exchange trade history and last trade");
    }
}

class PassiveProbe final : public BaseAgent {
public:
    explicit PassiveProbe(AgentId id, Timestamp delay = 0)
        : BaseAgent(id, "probe-" + std::to_string(id), "PassiveProbe"), delay_(delay)
    {
    }

    void onSimulationInitializing(MarketOrchestrator& orchestrator) override
    {
        BaseAgent::onSimulationInitializing(orchestrator);
        ++initializations;
    }

    void onSimulationStarting(Timestamp timestamp) override
    {
        ++starts;
        startedAt = timestamp;
    }

    void onSimulationStopping() override
    {
        ++stops;
        stoppedAt = currentTime();
    }

    void onSimulationTerminating() override
    {
        ++terminations;
        terminatedAt = currentTime();
    }

    void wake(Timestamp timestamp) override
    {
        wakes.push_back(timestamp);
    }

    void onMarketEvent(const MarketId& marketId, const OrderEvent& event) override
    {
        privateEvents.emplace_back(marketId, event);
        privateReceivedAt.push_back(currentTime());
    }

    void onMarketData(const MarketData& data) override
    {
        marketData.push_back(data);
        marketDataReceivedAt.push_back(currentTime());
    }

    void onMarketDataMutation(const MarketDataIncrementalMessage& message) override
    {
        mutations.push_back(message);
        mutationReceivedAt.push_back(currentTime());
    }

    void onOrderHistory(const OrderHistoryMessage& message) override
    {
        orderHistory.push_back(message);
        historyReceivedAt.push_back(currentTime());
    }

    void onDepthUpdate(const DepthUpdateMessage& message) override
    {
        depthUpdates.push_back(message);
    }

    void onTradePrint(const TradePrintMessage& message) override
    {
        tradePrints.push_back(message);
    }

    void onVenueBbo(const VenueBboUpdateMessage& message) override
    {
        venueBbo.push_back(message);
        onMarketData(message.data);
    }

    void onBatchAuction(const BatchAuctionMessage& message) override
    {
        batchReports.push_back(message);
        batchReceivedAt.push_back(currentTime());
    }

    void onMessage(const Message& message) override
    {
        sentTimes.push_back(message.sentAt);
        BaseAgent::onMessage(message);
    }

    Timestamp computationDelay() const override
    {
        return delay_;
    }

    void emit(AgentId destination, MessagePayload payload)
    {
        sendMessage(destination, std::move(payload), "probe_message");
    }

    std::uint64_t draw()
    {
        return rng()();
    }

    unsigned initializations{};
    unsigned starts{};
    unsigned stops{};
    unsigned terminations{};
    Timestamp startedAt{};
    Timestamp stoppedAt{};
    Timestamp terminatedAt{};
    std::vector<Timestamp> wakes;
    std::vector<std::pair<MarketId, OrderEvent>> privateEvents;
    std::vector<Timestamp> privateReceivedAt;
    std::vector<MarketData> marketData;
    std::vector<MarketDataIncrementalMessage> mutations;
    std::vector<OrderHistoryMessage> orderHistory;
    std::vector<Timestamp> historyReceivedAt;
    std::vector<DepthUpdateMessage> depthUpdates;
    std::vector<TradePrintMessage> tradePrints;
    std::vector<VenueBboUpdateMessage> venueBbo;
    std::vector<BatchAuctionMessage> batchReports;
    std::vector<Timestamp> marketDataReceivedAt;
    std::vector<Timestamp> mutationReceivedAt;
    std::vector<Timestamp> batchReceivedAt;
    std::vector<Timestamp> sentTimes;

private:
    Timestamp delay_{};
};

class PassiveTrader final : public TradingAgent {
public:
    PassiveTrader(AgentId id, std::vector<MarketId> trading, std::vector<MarketId> marketData)
        : TradingAgent(id, "trader-" + std::to_string(id), "PassiveTrader")
    {
        setTradingMarkets(std::move(trading));
        setSubscribedMarkets(std::move(marketData));
    }

    void wake(Timestamp) override {}
    void onOrderEvent(const MarketId&, const OrderEvent& event) override
    {
        orderEvents.push_back(event);
    }

    std::vector<OrderEvent> orderEvents;
};

MarketSimulationConfig oneVenueConfig(Timestamp stopTime = 20)
{
    MarketSimulationConfig config;
    config.randomSeed = 123;
    config.kernel.stopTime = stopTime;
    config.markets = {{
        .id = "A",
        .exchangeId = 100,
        .exchange = {.symbols = {"XYZ"}},
    }};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    return config;
}

MarketSimulationConfig twoVenueConfig(Timestamp stopTime = 30)
{
    auto config = oneVenueConfig(stopTime);
    config.markets.push_back({
        .id = "B",
        .exchangeId = 101,
        .exchange = {.symbols = {"XYZ"}},
    });
    return config;
}

void orchestrator_requires_oracle()
{
    MarketSimulationConfig config;
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
    try {
        MarketOrchestrator simulation(std::move(config));
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("market orchestrator accepted a missing oracle");
}

PassiveProbe* addProbe(MarketOrchestrator& simulation, AgentId id, Timestamp delay = 0)
{
    auto probe = std::make_unique<PassiveProbe>(id, delay);
    auto* result = probe.get();
    simulation.addAgent(std::move(probe));
    return result;
}

void scheduler_orders_callbacks_and_rejects_inverted_horizons()
{
    auto config = oneVenueConfig(20);
    config.kernel.startTime = 5;
    MarketOrchestrator simulation(config);
    std::vector<int> order;
    simulation.schedule(10, [&] {
        order.push_back(1);
        simulation.schedule(10, [&] { order.push_back(4); });
    });
    simulation.schedule(8, [&] { order.push_back(0); });
    simulation.schedule(10, [&] { order.push_back(2); });
    simulation.schedule(10, [&] { order.push_back(3); });
    simulation.runUntil(10);
    require(order == std::vector<int>({0, 1, 2, 3, 4}) && simulation.now() == 10,
        "orchestrator callbacks must use timestamp priority and FIFO sequence");

    auto unboundedConfig = oneVenueConfig(std::numeric_limits<Timestamp>::max());
    MarketOrchestrator unbounded(unboundedConfig);
    unbounded.schedule(7, [] {});
    unbounded.run();
    require(unbounded.now() == 7, "unbounded execution must stop at its last queued event");

    auto invalid = oneVenueConfig(1);
    invalid.kernel.startTime = 2;
    bool rejected = false;
    try {
        MarketOrchestrator bad(invalid);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "inverted orchestrator horizons must be rejected");
}

void lifecycle_busy_recipient_and_rng_streams_are_deterministic()
{
    auto config = oneVenueConfig(8);
    MarketOrchestrator simulation(config);
    auto* probe = addProbe(simulation, 1, 2);
    simulation.scheduleWake(1, 2);
    simulation.scheduleWake(1, 3);
    simulation.run();

    require(probe->initializations == 1 && probe->starts == 1 && probe->startedAt == 0,
        "agent lifecycle initialization and startup must occur exactly once");
    require(probe->wakes == std::vector<Timestamp>({2, 4}),
        "a busy recipient must requeue a later wake until its computation clock is free");
    require(probe->stops == 1 && probe->terminations == 1 && probe->stoppedAt == 8 && probe->terminatedAt == 8,
        "finite simulations must stop and terminate each participant once at the horizon");
    require(simulation.diagnostics().requeuedMessages == 1,
        "recipient backpressure must be visible in simulator diagnostics");

    MarketOrchestrator first(oneVenueConfig(1));
    auto* firstProbe = addProbe(first, 7);
    const std::vector<std::uint64_t> expected{firstProbe->draw(), firstProbe->draw(), firstProbe->draw()};

    MarketOrchestrator second(oneVenueConfig(1));
    (void)addProbe(second, 99);
    auto* secondProbe = addProbe(second, 7);
    const std::vector<std::uint64_t> actual{secondProbe->draw(), secondProbe->draw(), secondProbe->draw()};
    require(actual == expected, "adding another agent must not perturb an existing agent's random stream");
}

void transport_applies_latency_and_recipient_backpressure()
{
    auto config = oneVenueConfig(12);
    config.kernel.defaultComputationDelay = 1;
    config.kernel.defaultNetworkLatency = {.fixedDelay = 2};
    MarketOrchestrator simulation(config);
    auto* sender = addProbe(simulation, 1);
    auto* receiver = addProbe(simulation, 2, 2);
    simulation.runUntil(0);

    const MarketData payload{.marketId = "TEST", .symbol = "XYZ"};
    sender->emit(2, MarketDataMessage{.data = payload});
    sender->emit(2, MarketDataMessage{.data = payload});
    simulation.runUntil(6);

    require(receiver->marketDataReceivedAt == std::vector<Timestamp>({3, 6}),
        "network delay must apply once and a busy receiver must serialize same-route messages");
    require(receiver->sentTimes == std::vector<Timestamp>({0, 0}),
        "send timestamps must survive network delay and recipient requeueing unchanged");
    require(simulation.diagnostics().scheduledMessages == 2 && simulation.diagnostics().deliveredMessages == 2 &&
            simulation.diagnostics().requeuedMessages == 1,
        "requeued deliveries must retain coherent message diagnostics");
}

void settlement_drains_protocol_outputs_but_not_future_wakes()
{
    auto config = oneVenueConfig(5);
    config.kernel.defaultNetworkLatency = {.fixedDelay = 3};
    MarketOrchestrator simulation(config);
    auto* sender = addProbe(simulation, 1);
    auto* receiver = addProbe(simulation, 2);
    simulation.runUntil(0);
    simulation.schedule(4, [&] {
        sender->emit(2, MarketDataMessage{.data = MarketData{.marketId = "TEST", .symbol = "XYZ"}});
    });
    simulation.scheduleWake(2, 7);
    simulation.run();

    require(receiver->marketDataReceivedAt == std::vector<Timestamp>{7},
        "a protocol output already in flight at close must drain at its original delivery time");
    require(receiver->wakes.empty(), "ordinary future wakes must not restart agents during settlement");
    require(simulation.phase() == SimulationPhase::Finished && simulation.empty(),
        "settlement must finish with no queued work");
}

void market_data_subscription_respects_frequency_and_withdrawals()
{
    MarketOrchestrator simulation(oneVenueConfig(10));
    auto* observer = addProbe(simulation, 1);
    simulation.runUntil(0);
    require(simulation.exchange("A").admitParticipant(
                1, VenuePermissions{.marketData = true}),
        "venue gateway must accept a registered market-data participant");
    require(simulation.subscribeMarketData("A", 1, "XYZ", 2, 5),
        "connected passive participants must be able to subscribe to venue data");
    simulation.runUntil(0);

    const auto original = simulation.exchange("A").submit({
        .agentId = 90, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 3, .price = 99});
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);
    OrderId improved{};
    simulation.schedule(1, [&] {
        improved = simulation.exchange("A").submit({
            .agentId = 91, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 4, .price = 100});
        simulation.deliverExchangeEvents();
    });
    simulation.schedule(5, [&] {
        simulation.exchange("A").cancel({.agentId = 91, .userRef = 1});
        simulation.exchange("A").cancel({.agentId = 90, .userRef = 1});
        simulation.deliverExchangeEvents();
    });
    simulation.runUntil(5);

    require(observer->marketData.size() == 2,
        "the initial image must start the sampling window and suppress intermediate publications");
    require(!observer->marketData.front().hasBestBid && !observer->marketData.back().hasBestBid,
        "the initial and next due images must explicitly represent empty sides");
    require(observer->marketData.front().sourceSequence < observer->marketData.back().sourceSequence,
        "sampled images retain the underlying mutation cursor");
}

void venue_access_registry_owns_permissions_and_public_audience()
{
    MarketOrchestrator simulation(oneVenueConfig(10));
    auto* trader = addProbe(simulation, 1);
    auto* observer = addProbe(simulation, 2);
    simulation.runUntil(0);
    auto& exchange = simulation.exchange("A");

    require(!exchange.admitParticipant(999, VenuePermissions{.trading = true}),
        "venue must reject access for an unknown participant");
    require(exchange.admitParticipant(1, VenuePermissions{.marketData = true}) &&
            exchange.admitParticipant(2, VenuePermissions{.marketData = true}),
        "venue must admit registered participants");
    require(exchange.venueAccess().isAdmitted(1) && !exchange.venueAccess().canTrade(1) &&
            exchange.venueAccess().canReceiveMarketData(1),
        "access registry must own independent trading and market-data permissions");
    require(simulation.subscribeMarketDataFeed("A", 1, "XYZ",
                MarketDataFeedType::OrderMutations, 1, false) &&
            simulation.subscribeMarketDataFeed("A", 2, "XYZ",
                MarketDataFeedType::OrderMutations, 1, false),
        "participants may explicitly select the full mutation product");
    simulation.runUntil(0);
    require(!simulation.submitOrder("A", {
        .agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100}),
        "market-data permission alone must not authorize trading");

    require(exchange.admitParticipant(1, VenuePermissions{.trading = true}),
        "a venue session must support an explicit trading-permission upgrade");
    require(simulation.submitOrder("A", {
        .agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100}),
        "trading permission must authorize order transport");
    simulation.runUntil(0);
    require(!trader->privateEvents.empty() && trader->mutations.size() == 1 && observer->mutations.size() == 1,
        "private outcomes and the owner-inclusive public mutation feed reach their distinct audiences");

    exchange.disconnectParticipant(2);
    const auto mutationsBefore = observer->mutations.size();
    require(simulation.submitOrder("A", {
        .agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99}),
        "remaining trading session must stay active after another participant disconnects");
    simulation.runUntil(0);
    require(observer->mutations.size() == mutationsBefore,
        "disconnect must remove every product for that participant");
}

void trading_agent_establishes_role_specific_venue_sessions()
{
    MarketOrchestrator simulation(twoVenueConfig(1));
    simulation.addAgent(std::make_unique<PassiveTrader>(
        1, std::vector<MarketId>{"A"}, std::vector<MarketId>{"B"}));
    simulation.runUntil(0);

    const auto& tradingAccess = simulation.exchange("A").venueAccess();
    const auto& dataAccess = simulation.exchange("B").venueAccess();
    require(tradingAccess.isAdmitted(1) && tradingAccess.canTrade(1) &&
            !tradingAccess.canReceiveMarketData(1),
        "tradingMarkets must establish only trading permission at that venue");
    require(dataAccess.isAdmitted(1) && !dataAccess.canTrade(1) &&
            dataAccess.canReceiveMarketData(1),
        "subscribedMarkets must establish only market-data permission at that venue");
}

void sip_receives_only_requested_quotes()
{
    auto config = oneVenueConfig(10);
    config.kernel.defaultComputationDelay = 1;
    MarketOrchestrator simulation(config);
    auto agent = std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.symbols = {"XYZ"}});
    auto* sip = agent.get();
    simulation.addAgent(std::move(agent));
    simulation.runUntil(2);
    simulation.exchange("A").submit({
        .agentId = 90, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    simulation.deliverExchangeEvents();
    simulation.runUntil(6);
    require(sip->nbbo("XYZ") && sip->nbbo("XYZ")->timestamp == 3 &&
            simulation.diagnostics().deliveredMessages == 3,
        "initial synchronization and the requested BBO update must not include raw order messages");
}

void sip_consolidates_venues_and_rejects_stale_updates()
{
    MarketOrchestrator simulation(twoVenueConfig(10));
    auto* observer = addProbe(simulation, 1);
    auto sipAgent = std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.symbols = {"XYZ"}});
    auto* sip = sipAgent.get();
    simulation.addAgent(std::move(sipAgent));
    simulation.runUntil(0);
    require(simulation.subscribeSipMarketData(50, 1, "XYZ"), "passive participant must subscribe to SIP NBBO");
    simulation.runUntil(0);

    const auto bidA = simulation.exchange("A").submit({
        .agentId = 80, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
    const auto askA = simulation.exchange("A").submit({
        .agentId = 81, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 106});
    const auto bidB = simulation.exchange("B").submit({
        .agentId = 82, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 4, .price = 101});
    const auto askB = simulation.exchange("B").submit({
        .agentId = 83, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 105});
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);

    const auto nbbo = sip->nbbo("XYZ");
    require(nbbo && nbbo->bestBidMarketId == "B" && nbbo->bestBidPrice == 101 &&
            nbbo->bestAskMarketId == "B" && nbbo->bestAskPrice == 105,
        "SIP must independently select the highest bid and lowest ask across venue quotes");
    require(!observer->marketData.empty() && observer->marketData.back().marketId == "NBBO",
        "SIP subscribers must receive the consolidated NBBO");

    sip->onMarketData(MarketData{
        .marketId = "B", .symbol = "XYZ", .timestamp = 0, .sourceSequence = 1,
        .hasBestBid = true, .bestBidMarketId = "B", .bestBidPrice = 500, .bestBidQuantity = 1});
    require(sip->nbbo("XYZ")->bestBidPrice == 101,
        "SIP must ignore a stale per-venue source sequence");

    simulation.exchange("B").cancel({.agentId = 82, .userRef = 1});
    simulation.exchange("B").cancel({.agentId = 83, .userRef = 1});
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);
    const auto fallback = sip->nbbo("XYZ");
    require(fallback && fallback->bestBidMarketId == "A" && fallback->bestAskMarketId == "A",
        "SIP must fall back to the next venue when the NBBO venue withdraws");

    simulation.exchange("A").cancel({.agentId = 80, .userRef = 1});
    simulation.exchange("A").cancel({.agentId = 81, .userRef = 1});
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);
    const auto empty = sip->nbbo("XYZ");
    require(empty && !empty->hasBestBid && !empty->hasBestAsk,
        "SIP must withdraw both sides when every venue becomes empty");
}

void router_sweeps_multiple_cda_venues_without_strategy_logic()
{
    auto config = twoVenueConfig(10);
    config.markets.front().exchange.routing = {.enabled = true, .sipAgentId = 50};
    MarketOrchestrator simulation(config);
    auto* owner = addProbe(simulation, 1);
    auto* observer = addProbe(simulation, 2);
    simulation.addAgent(std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.symbols = {"XYZ"}}));
    simulation.runUntil(0);
    require(simulation.exchange("A").admitParticipant(
                1, VenuePermissions{.trading = true}),
        "home gateway must grant the order owner trading access");
    require(simulation.exchange("A").admitParticipant(2, VenuePermissions{.marketData = true}) &&
        simulation.subscribeMarketDataFeed("A", 2, "XYZ", MarketDataFeedType::OrderHistory, 1, false),
        "observer subscribes to physical order history at the home venue");
    simulation.runUntil(0);

    simulation.exchange("A").submit({
        .agentId = 80, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 104});
    simulation.exchange("B").submit({
        .agentId = 81, .symbol = "XYZ", .side = Side::Sell, .quantity = 9, .price = 105});
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);

    owner->emit(
        simulation.exchange("A").id(),
        SubmitOrderMessage{
            .marketId = "A",
            .request = {
                .agentId = 1,
                .userRef = 77,
                .symbol = "XYZ",
                .side = Side::Buy,
                .quantity = 12,
                .price = 105,
                .routing = RoutingInstruction::Routable,
            },
        });
    simulation.runUntil(0);
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);

    require(simulation.exchange("A").trades().size() == 1 &&
            simulation.exchange("A").trades().front().quantity == 1,
        "router must consume the best home quotation");
    require(simulation.exchange("B").trades().size() == 1 &&
            simulation.exchange("B").trades().front().quantity == 9,
        "router must continue across the next eligible protected venue quotation");
    std::size_t parentExecutions{};
    OrderId parentOrderId{};
    for (const auto& [market, event] : owner->privateEvents) {
        if (market == "A") {
            if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->userRef == 77) {
                parentOrderId = accepted->orderId;
            }
            if (const auto* execution = std::get_if<OrderExecuted>(&event); execution && execution->userRef == 77) {
                require(parentOrderId == 0 || execution->orderId == parentOrderId,
                    "routed execution must use the accepted parent order id");
                parentExecutions += execution->quantity;
            }
        }
    }
    require(parentOrderId != 0 && parentExecutions == 10,
        "all routed child executions must be translated back to one home parent identity");
    std::size_t remainderOffers = 0;
    for (const auto& message : observer->orderHistory) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&message.event);
            accepted && accepted->orderId == parentOrderId) {
            require(accepted->quantity == 2, "history publishes the physical local remainder, not the logical parent size");
            ++remainderOffers;
        }
    }
    require(remainderOffers == 1, "a routed parent returning to the local book has exactly one physical acceptance");
    owner->emit(simulation.exchange("A").id(), CancelOrderMessage{
        .marketId = "A", .request = {.agentId = 1, .userRef = 77}});
    simulation.runUntil(0);
    const auto* cancellation = std::get_if<OrderCanceled>(&observer->orderHistory.back().event);
    require(cancellation && cancellation->orderId == parentOrderId && cancellation->canceledQuantity == 2,
        "history tracks cancellation of the routed remainder by its physical identity and quantity");

    const auto eventsBefore = simulation.exchange("B").events().size();
    owner->emit(
        simulation.exchange("B").id(),
        SubmitOrderMessage{
            .marketId = "B",
            .request = {.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 200},
            .routingContext = RoutingContext{
                .routeId = 999,
                .parentOrderId = 1,
                .ownerAgentId = 1,
                .homeMarketId = "A",
                .destinationMarketId = "B",
            },
        });
    simulation.runUntil(0);
    require(simulation.exchange("B").events().size() == eventsBefore,
        "an inbound routed child not sent by its home exchange must be ignored");

    const auto homeEventsBefore = simulation.exchange("A").events().size();
    owner->emit(
        simulation.exchange("A").id(),
        SubmitOrderMessage{
            .marketId = "A",
            .request = {.agentId = 999, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 200},
        });
    simulation.runUntil(0);
    require(simulation.exchange("A").events().size() == homeEventsBefore,
        "the gateway must ignore an ordinary order whose sender does not match its owner");
}

void fba_delays_private_outcomes_and_publishes_only_aggregate_report()
{
    auto config = oneVenueConfig(15);
    config.markets.front().exchange.engine = EngineType::FrequentBatchAuction;
    config.markets.front().exchange.batchInterval = 10;
    config.markets.front().exchange.fbaComputationDelay = 3;
    MarketOrchestrator simulation(config);
    auto* buyer = addProbe(simulation, 1);
    auto* seller = addProbe(simulation, 2);
    auto* observer = addProbe(simulation, 3);
    simulation.runUntil(0);
    require(simulation.exchange("A").admitParticipant(1, {}),
        "buyer must establish a venue session for private outcomes");
    require(simulation.exchange("A").admitParticipant(2, {}),
        "seller must establish a venue session for private outcomes");
    require(simulation.exchange("A").admitParticipant(
                3, VenuePermissions{.marketData = true}),
        "observer must establish a public-data venue session");
    require(simulation.subscribeMarketDataFeed("A", 3, "XYZ",
                MarketDataFeedType::BatchAuction, 1, false),
        "FBA observer subscribes to the delayed batch product");
    require(simulation.subscribeMarketDataFeed("A", 3, "XYZ",
                MarketDataFeedType::OrderMutations, 1, false),
        "FBA observer may also request every delayed book mutation");
    require(simulation.subscribeMarketDataFeed("A", 3, "XYZ",
                MarketDataFeedType::OrderHistory, 1, false),
        "HBL history obeys the same FBA disclosure boundary");
    simulation.runUntil(0);
    simulation.schedule(1, [&] {
        simulation.exchange("A").submit({
            .agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 2, .price = 100});
        simulation.exchange("A").submit({
            .agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 90});
        simulation.deliverExchangeEvents();
    });
    simulation.runUntil(10);
    require(simulation.exchange("A").trades().size() == 1 && buyer->privateEvents.size() == 1 &&
            seller->privateEvents.size() == 1 && observer->batchReports.empty() && observer->mutations.empty() &&
            observer->orderHistory.empty(),
        "FBA accepts privately but seals executions and public order flow through computation");
    simulation.runUntil(13);

    require(buyer->privateEvents.size() == 2 && seller->privateEvents.size() == 2,
        "FBA execution outcomes must release to owners with the report without a resting acknowledgement");
    require(observer->batchReports.size() == 1 &&
            observer->batchReports.front().report.executedQuantity == 1 &&
            observer->batchReceivedAt == std::vector<Timestamp>{13},
        "FBA observers must receive one delayed aggregate batch-auction report");
    require(observer->mutations.size() == 4 &&
            observer->mutationReceivedAt == std::vector<Timestamp>({13, 13, 13, 13}),
        "FBA disclosure releases both additions and both fill mutations in original sequence");
    require(observer->orderHistory.size() == 3 &&
            observer->historyReceivedAt == std::vector<Timestamp>({13, 13, 13}),
        "HBL receives both original acceptances and one trade only when the batch report is released");
}

void fba_report_delivery_survives_trading_close()
{
    auto config = oneVenueConfig(10);
    config.kernel.defaultNetworkLatency.fixedDelay = 2;
    config.markets.front().exchange.engine = EngineType::FrequentBatchAuction;
    config.markets.front().exchange.batchInterval = 10;
    config.markets.front().exchange.fbaComputationDelay = 5;
    MarketOrchestrator simulation(config);
    auto* buyer = addProbe(simulation, 1);
    auto* seller = addProbe(simulation, 2);
    auto* observer = addProbe(simulation, 3);
    simulation.runUntil(0);
    require(simulation.exchange("A").admitParticipant(1, {}) &&
            simulation.exchange("A").admitParticipant(2, {}) &&
            simulation.exchange("A").admitParticipant(3, VenuePermissions{.marketData = true}),
        "private and market-data sessions");
    require(simulation.subscribeMarketDataFeed("A", 3, "XYZ",
                MarketDataFeedType::BatchAuction, 1, false),
        "post-close batch report observer subscribes before the auction");
    require(simulation.subscribeMarketDataFeed("A", 3, "XYZ",
                MarketDataFeedType::OrderHistory, 1, false),
        "post-close HBL history observer subscribes before the auction");
    simulation.schedule(1, [&] {
        simulation.exchange("A").submit({.agentId = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
        simulation.exchange("A").submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 90});
        simulation.deliverExchangeEvents();
    });
    simulation.run();
    require(simulation.now() == 17 && simulation.phase() == SimulationPhase::Finished,
        "report completion and network delivery must drain after the trading horizon");
    for (const auto* agent : {buyer, seller}) {
        require(agent->privateEvents.size() == 2 && agent->privateReceivedAt == std::vector<Timestamp>({3, 17}),
            "acceptance arrives immediately, then the execution outcome after report delay");
        require(std::get<OrderExecuted>(agent->privateEvents.back().second).timestamp == 10,
            "delayed execution reports must retain the auction timestamp");
    }
    require(observer->batchReports.size() == 1 && observer->batchReceivedAt == std::vector<Timestamp>{17},
        "typed FBA reports remain settlement-eligible through network delivery");
    require(observer->orderHistory.size() == 1 &&
            observer->historyReceivedAt == std::vector<Timestamp>{17} &&
            std::holds_alternative<Trade>(observer->orderHistory.front().event),
        "history subscribed after the acceptances still delivers the later trade through post-close latency");
}

void hbl_learns_from_other_agents_immediately_executed_offers()
{
    MarketOrchestrator simulation(oneVenueConfig(20));
    auto agent = std::make_unique<HeuristicBeliefLearningAgent>(1, "hbl", "XYZ",
        std::make_unique<AgentValuation>(), 1, 1, 10,
        WakeScheduleConfig{.minDelay = 100, .maxDelay = 100, .initialMinDelay = 10, .initialMaxDelay = 10},
        HblFallbackSurplusRangeConfig{50, 50});
    agent->setTradingMarkets({"A"});
    agent->setSubscribedMarkets({"A"});
    simulation.addAgent(std::move(agent));
    simulation.runUntil(0);
    simulation.schedule(1, [&] {
        auto& exchange = simulation.exchange("A");
        exchange.submit({.agentId = 91, .userRef = 1, .symbol = "XYZ", .side = Side::Sell,
            .quantity = 2, .price = 105});
        exchange.submit({.agentId = 92, .userRef = 1, .symbol = "XYZ", .side = Side::Buy,
            .quantity = 2, .price = 95});
        exchange.submit({.agentId = 93, .userRef = 1, .symbol = "XYZ", .side = Side::Buy,
            .quantity = 1, .price = 105});
        simulation.deliverExchangeEvents();
    });
    simulation.runUntil(10);
    for (const auto& event : simulation.exchange("A").events()) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->agentId == 1) {
            require(accepted->price && *accepted->price != 50 && *accepted->price != 150,
                "HBL must learn from the complete accepted-offer/trade stream instead of using its fixed fallback");
            return;
        }
    }
    throw std::runtime_error("HBL failed to submit a learned quote");
}

}

void native_market_api_uses_live_book_and_preserves_risk()
{
    MarketOrchestrator simulation(oneVenueConfig());
    auto trader = std::make_unique<PassiveTrader>(1, std::vector<MarketId>{"A"}, std::vector<MarketId>{});
    auto* owner = trader.get();
    simulation.addAgent(std::move(trader));
    simulation.runUntil(0);
    require(!owner->canPlaceLimitOrder("XYZ", Side::Buy, 1, -1) &&
        owner->placeLimitOrder("A", "XYZ", Side::Buy, 1, -1) == 0,
        "trading API must reject negative limit prices before submission");
    owner->onMarketData(MarketData{.marketId = "A", .symbol = "XYZ", .hasBestAsk = true,
        .bestAskPrice = 99, .bestAskQuantity = 1, .askDepth = {{.price = 99, .quantity = 1}}});
    simulation.exchange("A").submit({.agentId = 80, .symbol = "XYZ", .side = Side::Sell, .quantity = 2, .price = 101});
    simulation.exchange("A").submit({.agentId = 81, .symbol = "XYZ", .side = Side::Sell, .quantity = 3, .price = 105});
    owner->setRiskLimits({.maxLongPosition = 8});
    const auto reference = owner->placeMarketOrder("A", "XYZ", Side::Buy, 7,
        TimeInForce::ImmediateOrCancel, 110);
    require(reference != 0 && owner->pendingOrderCount() == 1, "market API must queue one native request");
    require(owner->placeMarketOrder("A", "XYZ", Side::Buy, 2) == 0,
        "pending market quantities must count toward inventory limits");
    simulation.runUntil(0);
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);
    const auto acceptedMarket = std::any_of(owner->orderEvents.begin(), owner->orderEvents.end(),
        [reference](const auto& event) {
            const auto* accepted = std::get_if<OrderAccepted>(&event);
            return accepted && accepted->userRef == reference &&
                accepted->type == OrderType::Market && !accepted->price;
        });
    require(acceptedMarket, "native market order must preserve absent price and explicit type");
    require(owner->holdings("XYZ") == 5 && owner->cash() == owner->startingCash() - 517 &&
        owner->executionSurplus("XYZ") == 33, "market fills must update cash, inventory and frozen valuation diagnostics");
    require(owner->openOrderCount() == 0 && owner->pendingOrderCount() == 0,
        "market fill and cancellation must release order tracking");
    const auto& trades = simulation.exchange("A").trades();
    require(trades.size() == 2 && trades[0].buyOrderId == trades[1].buyOrderId && trades[1].price == 105,
        "stale cached depth must not constrain native market execution");
    owner->setRiskLimits({.enforceCash = true, .allowShort = false, .maxOrderQuantity = 5});
    require(owner->placeMarketOrder("A", "XYZ", Side::Buy, 1) == 0,
        "unpriced buy must not bypass cash enforcement");
    require(owner->placeMarketOrder("A", "XYZ", Side::Sell, 6) == 0,
        "market orders must respect quantity and no-short limits");
    owner->setRiskLimits({.allowShort = false});
    require(owner->placeMarketOrder("A", "XYZ", Side::Sell, 6) == 0,
        "native sell must independently respect no-short policy");
    require(owner->placeMarketOrder("A", "XYZ", Side::Sell, 1, TimeInForce::Day) == 0,
        "market API must reject unsupported Day TIF");
    const auto empty = owner->placeMarketOrder("A", "XYZ", Side::Sell, 1);
    require(empty != 0, "market submission requires no cached bid or available liquidity");
    simulation.runUntil(0);
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);
    require(owner->holdings("XYZ") == 5 && owner->openOrderCount() == 0 && owner->pendingOrderCount() == 0,
        "empty-book cancellation must release exposure without altering balances");
}

void router_handles_native_market_remainders(bool deeperAwayLiquidity = false)
{
    auto config = twoVenueConfig(10);
    config.markets.front().exchange.routing = {.enabled = true, .sipAgentId = 50};
    MarketOrchestrator simulation(config);
    auto* owner = addProbe(simulation, 1);
    simulation.addAgent(std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.symbols = {"XYZ"}}));
    simulation.runUntil(0);
    require(simulation.exchange("A").admitParticipant(1, VenuePermissions{.trading = true}), "admit market owner");
    simulation.exchange("A").submit({.agentId = 80, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 104});
    simulation.exchange("B").submit({.agentId = 81, .symbol = "XYZ", .side = Side::Sell,
        .quantity = deeperAwayLiquidity ? Quantity{2} : Quantity{5}, .price = 105});
    if (deeperAwayLiquidity) {
        simulation.exchange("B").submit({.agentId = 82, .symbol = "XYZ", .side = Side::Sell,
            .quantity = 3, .price = 110});
    }
    simulation.deliverExchangeEvents();
    simulation.runUntil(0);
    owner->emit(simulation.exchange("A").id(), SubmitOrderMessage{.marketId = "A", .request = {
        .agentId = 1, .userRef = 77, .symbol = "XYZ", .side = Side::Buy, .quantity = 8,
        .tif = TimeInForce::ImmediateOrCancel, .routing = RoutingInstruction::Routable, .type = OrderType::Market}});
    simulation.runUntil(1);
    simulation.deliverExchangeEvents();
    simulation.runUntil(1);
    OrderId parentId{};
    Quantity filled{}, canceled{};
    for (const auto& [market, event] : owner->privateEvents) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->userRef == 77) {
            parentId = accepted->orderId;
            require(accepted->type == OrderType::Market && !accepted->price, "router acceptance preserves native type");
        }
        if (const auto* execution = std::get_if<OrderExecuted>(&event); execution && execution->userRef == 77) {
            require(parentId && execution->orderId == parentId, "routed market fills retain home parent identity");
            filled += execution->quantity;
        }
        if (const auto* cancellation = std::get_if<OrderCanceled>(&event); cancellation && cancellation->userRef == 77) {
            require(parentId && cancellation->orderId == parentId, "routed market cancellation retains parent identity");
            canceled += cancellation->canceledQuantity;
        }
    }
    require(filled == (deeperAwayLiquidity ? 3 : 6) && canceled == (deeperAwayLiquidity ? 5 : 2),
        "router must sweep eligible venue quotations then cancel unfilled native market quantity");
    if (deeperAwayLiquidity) {
        require(simulation.exchange("B").bestAsk("XYZ")->price == 110,
            "quote-sized routing can finish before a new protected remote quotation reaches home");
    }
    require(!simulation.exchange("A").bestBid("XYZ") && !simulation.exchange("B").bestBid("XYZ"),
        "routed market remainder cannot rest at either venue");
}

void market_data_cache_preserves_stream_and_snapshot_boundaries()
{
    MarketOrchestrator simulation(oneVenueConfig());
    auto trader = std::make_unique<PassiveTrader>(1, std::vector<MarketId>{"A"}, std::vector<MarketId>{"A"});
    auto* agent = trader.get();
    simulation.addAgent(std::move(trader));
    simulation.runUntil(0);
    require(!agent->lastTrade("A", "XYZ") && agent->knownBids("A", "XYZ").empty(),
        "unobserved markets have no last trade or depth");
    require(agent->subscribeMarketDataFeed("A", "XYZ", MarketDataFeedType::AggregateDepth, 2, false),
        "test depth subscription must succeed");
    agent->onMarketData(MarketData{.marketId="A", .symbol="XYZ", .sourceSequence=1,
        .hasLastTrade=true, .lastTradePrice=100,
        .bidDepth={{100, 2}, {99, 3}, {98, 4}}});
    require(agent->knownBids("A", "XYZ").size() == 2 && agent->lastTrade("A", "XYZ") == 100,
        "stream snapshots obey the subscribed depth and retain last trade");
    agent->onMarketData(MarketData{.marketId="A", .symbol="XYZ", .requestId=7, .sourceSequence=90,
        .bidDepth={{110, 1}}});
    require(agent->knownBids("A", "XYZ").front().price == 110,
        "requested snapshot becomes the most recently delivered depth");
    DepthUpdateMessage update{.header={.marketId="A", .symbol="XYZ", .sourceMutationSequence=2},
        .level={.side=Side::Buy, .price=100, .totalQuantity=5}};
    agent->onDepthUpdate(update);
    require(agent->knownBids("A", "XYZ").size() == 2 &&
        agent->knownBids("A", "XYZ")[0].price == 100 && agent->knownBids("A", "XYZ")[0].quantity == 5 &&
        agent->knownBids("A", "XYZ")[1].price == 99,
        "requested snapshot must not overwrite the subscribed book or its source sequence");
    update.level.totalQuantity = 999;
    agent->onDepthUpdate(update);
    require(agent->knownBids("A", "XYZ")[0].quantity == 5, "duplicate stream updates remain ignored");
    agent->onTradePrint(TradePrintMessage{.header={.marketId="A", .symbol="XYZ"}, .trade={.price=103, .quantity=1}});
    agent->onMarketData(MarketData{.marketId="B", .symbol="XYZ", .hasLastTrade=true, .lastTradePrice=200});
    agent->onMarketData(MarketData{.marketId="A", .symbol="OTHER", .hasLastTrade=true, .lastTradePrice=300});
    require(agent->lastTrade("A", "XYZ") == 103 && agent->lastTrade("B", "XYZ") == 200 &&
        agent->lastTrade("A", "OTHER") == 300 && agent->knownBids("A", "XYZ")[0].quantity == 5,
        "trade prints and other market/symbol data must not overwrite delivered depth");
    agent->unsubscribeMarketData("A", "XYZ");
    require(agent->knownBids("A", "XYZ").size() == 2 && agent->lastTrade("A", "XYZ") == 103,
        "unsubscribe preserves observations");
    update.header.sourceMutationSequence = 3;
    update.level.totalQuantity = 6;
    agent->onDepthUpdate(update);
    require(agent->knownBids("A", "XYZ").size() == 1 && agent->knownBids("A", "XYZ")[0].quantity == 6,
        "in-flight updates after unsubscribe use the default delivery depth");
}

int main()
{
    market_data_cache_preserves_stream_and_snapshot_boundaries();
    orchestrator_requires_oracle();
    exchange_executions_do_not_query_fundamentals();
    native_market_api_uses_live_book_and_preserves_risk();
    router_handles_native_market_remainders();
    router_handles_native_market_remainders(true);
    scheduler_orders_callbacks_and_rejects_inverted_horizons();
    lifecycle_busy_recipient_and_rng_streams_are_deterministic();
    transport_applies_latency_and_recipient_backpressure();
    settlement_drains_protocol_outputs_but_not_future_wakes();
    market_data_subscription_respects_frequency_and_withdrawals();
    venue_access_registry_owns_permissions_and_public_audience();
    trading_agent_establishes_role_specific_venue_sessions();
    sip_receives_only_requested_quotes();
    sip_consolidates_venues_and_rejects_stale_updates();
    router_sweeps_multiple_cda_venues_without_strategy_logic();
    fba_delays_private_outcomes_and_publishes_only_aggregate_report();
    fba_report_delivery_survives_trading_close();
    hbl_learns_from_other_agents_immediately_executed_offers();
    std::cout << "market infrastructure tests passed\n";
}
