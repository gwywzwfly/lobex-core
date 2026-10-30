#include "lobex/agents/trading/strategies/market_maker_agent.hpp"
#include "lobex/agents/exchange/exchange_message_handler.hpp"
#include "lobex/agents/sip/sip_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/oracle.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace lobex;

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void publish(Exchange& exchange)
{
    exchange.messageHandler().publishMarketData();
}

class CountingOracle final : public Oracle {
public:
    mutable unsigned observations{};
    bool supportsSymbol(const Symbol&) const noexcept override { return true; }
    std::optional<Price> fundamentalValue(const Symbol&, Timestamp) const override { return 999999; }
    std::optional<Price> observedPrice(const Symbol&, Timestamp, AgentId, std::mt19937_64&) const override
    { ++observations; return 999999; }
};

class CountingEstimator final : public FundamentalEstimator {
public:
    unsigned observations{};
    void observe(Timestamp, double) override { ++observations; }
    FundamentalEstimate posterior() const override { return {0, 888888, 0}; }
    FundamentalEstimate forecast(Timestamp time) const override { return {time, 888888, 0}; }
};

class Maker final : public MarketMakerAgent {
public:
    using MarketMakerAgent::MarketMakerAgent;
    using BaseAgent::rng;
    std::vector<OrderAccepted> accepted;
    std::vector<Timestamp> acceptedTimes;
    unsigned cancellations{};
    unsigned rejections{};
    void onOrderEvent(const MarketId& market, const OrderEvent& event) override
    {
        if (const auto* order = std::get_if<OrderAccepted>(&event)) {
            accepted.push_back(*order);
            acceptedTimes.push_back(currentTime());
        }
        if (std::holds_alternative<OrderCanceled>(event)) ++cancellations;
        if (std::holds_alternative<OrderRejected>(event)) ++rejections;
        MarketMakerAgent::onOrderEvent(market, event);
    }
};

MarketSimulationConfig simulationConfig(std::shared_ptr<Oracle> oracle, Timestamp delay = 0)
{
    MarketSimulationConfig config;
    config.kernel.stopTime = 100;
    config.kernel.defaultNetworkLatency.fixedDelay = delay;
    config.oracle = std::move(oracle);
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
    return config;
}

struct Fixture {
    std::shared_ptr<CountingOracle> oracle = std::make_shared<CountingOracle>();
    MarketOrchestrator simulation;
    Maker* maker{};
    explicit Fixture(Timestamp delay = 0, bool estimator = false, Price spread = 16, Price spacing = 10)
        : simulation(simulationConfig(oracle, delay))
    {
        auto agent = std::make_unique<Maker>(1, "mm", "XYZ", MarketMakerAgentConfig{
            .quantity = 1, .levels = 3, .spacing = spacing, .spread = spread, .wakeSchedule = {}});
        maker = agent.get();
        require(!maker->valuation(), "market maker must not attach an unused valuation by default");
        if (estimator) {
            auto value = std::make_unique<AgentValuation>();
            value->setFundamentalEstimator("XYZ", std::make_unique<CountingEstimator>(),
                FundamentalForecastPolicy::terminal());
            maker->setValuation(std::move(value));
        }
        maker->setTradingMarkets({"A"});
        maker->setSubscribedMarkets({"A"});
        simulation.addAgent(std::move(agent));
        simulation.runUntil(0);
    }
};

void adaptiveAndFallbackPricing()
{
    struct Case {
        bool bid, ask, trade;
        Price bidPrice, askPrice, tradePrice;
        std::optional<Price> centre;
        std::vector<Price> buys, sells;
    };
    const auto cashMax = static_cast<Price>(std::numeric_limits<Cash>::max());
    const auto priceMax = std::numeric_limits<Price>::max();
    const std::vector<Case> cases{
        {true, true, true, 99, 102, 999, 100, {99, 89, 79}, {101, 111, 121}},
        {true, true, false, 99, 103, 0, 101, {99, 89, 79}, {103, 113, 123}},
        {true, true, false, 95, 107, 0, 101, {95, 85, 75}, {107, 117, 127}},
        {true, true, false, 99, 100, 0, 99, {99, 89, 79}, {109, 119}},
        {false, true, true, 0, 105, 100, 100, {92, 82, 72}, {108, 118, 128}},
        {true, false, true, 118, 0, 100, 100, {92, 82, 72}, {128}},
        {false, false, true, 0, 0, 100, 100, {92, 82, 72}, {108, 118, 128}},
        {false, true, false, 0, 105, 0, std::nullopt, {}, {}},
        {false, false, false, 0, 0, 0, std::nullopt, {}, {}},
        {false, false, true, 0, 0, 0, std::nullopt, {}, {}},
        {true, true, false, 100, 100, 0, 100, {90, 80}, {110, 120}},
        {true, true, true, 0, 102, 100, std::nullopt, {}, {}},
        {true, true, true, 103, 102, 100, std::nullopt, {}, {}},
        {true, true, false, 1, 3, 0, 2, {1}, {3, 13, 23}},
        {true, true, false, 1, cashMax, 0, 1 + (cashMax - 1) / 2, {1}, {cashMax}},
        {true, true, false, cashMax - 6, cashMax - 3, 0, cashMax - 5,
            {cashMax - 6, cashMax - 16}, {cashMax - 4}},
        {true, true, false, priceMax - 2, priceMax, 0, priceMax - 1,
            {priceMax - 2, priceMax - 12}, {priceMax}},
    };
    for (const auto& test : cases) {
        Fixture f(2, true);
        const auto randomState = f.maker->rng();
        f.maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 0,
            .hasBestBid = test.bid, .bestBidPrice = test.bidPrice,
            .hasBestAsk = test.ask, .bestAskPrice = test.askPrice,
            .hasLastTrade = test.trade, .lastTradePrice = test.tradePrice});
        f.maker->wake(0);
        require(f.maker->rng() == randomState, "quote construction must not draw fundamental observation noise");
        f.simulation.runUntil(15);
        std::vector<Price> buys, sells;
        for (const auto& order : f.maker->accepted) {
            require(order.price && order.quantity == 1, "rung quantity and limit-order type retained");
            (order.side == Side::Buy ? buys : sells).push_back(*order.price);
        }
        require(f.maker->lastMidpoint() == test.centre, "midpoint must take precedence, with latest-trade fallback only");
        if (buys != test.buys || sells != test.sells) {
            std::cerr << "Unexpected rungs for bid=" << test.bidPrice << " ask=" << test.askPrice
                << " trade=" << test.tradePrice << ": buys";
            for (const auto price : buys) std::cerr << ' ' << price;
            std::cerr << "; sells";
            for (const auto price : sells) std::cerr << ' ' << price;
            std::cerr << '\n';
        }
        require(buys == test.buys && sells == test.sells,
            "observed half-spread, configured missing-side fallback/spacing and strict truncation must be respected");
        const auto* estimator = static_cast<const CountingEstimator*>(f.maker->valuation()->fundamentalEstimator("XYZ"));
        require(f.oracle->observations == 0 && estimator->observations == 0,
            "even an explicitly attached estimator must not affect market-maker quote construction");
    }
}

void adaptiveSpreadWithUnitSpacing()
{

    Fixture f(2, false, 200, 1);
    f.maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 0, .sourceSequence = 1000,
        .hasBestBid = true, .bestBidPrice = 99, .hasBestAsk = true, .bestAskPrice = 103});
    f.maker->wake(0);
    f.simulation.runUntil(15);
    require(f.maker->accepted.size() == 6 && f.maker->lastMidpoint() == 101,
        "populated BBO must override the configured fallback width");
    const std::vector<Price> first{99, 103, 98, 104, 97, 105};
    for (std::size_t i = 0; i < first.size(); ++i)
        require(f.maker->accepted[i].price == first[i], "unit-spacing prices must match ABIDES/Ratliff's observed formula");
    f.maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 15, .sourceSequence = 2000,
        .hasBestBid = true, .bestBidPrice = 95, .hasBestAsk = true, .bestAskPrice = 107});
    require(f.maker->accepted.size() == 6, "wider spread update must only refresh memory until the next wake");
    f.maker->wake(15);
    f.simulation.runUntil(30);
    require(f.maker->accepted.size() == 12 && f.maker->lastMidpoint() == 101,
        "spread must widen even when the midpoint is unchanged");
    const std::vector<Price> second{95, 107, 94, 108, 93, 109};
    for (std::size_t i = 0; i < second.size(); ++i)
        require(f.maker->accepted[i + first.size()].price == second[i], "wider observed half-spread must adapt both anchors");
    f.maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 30, .sourceSequence = 3000,
        .hasLastTrade = true, .lastTradePrice = 100});
    f.maker->wake(30);
    f.simulation.runUntil(45);
    require(f.maker->accepted.size() == 15 && f.maker->lastMidpoint() == 100 &&
        f.maker->accepted[12].price == 200 && f.maker->accepted[13].price == 201 && f.maker->accepted[14].price == 202,
        "missing-side data must use configured fallback width, not retain the previous observed half-spread");
}

void observedTradesAndRefresh()
{
    Fixture f;
    auto& exchange = f.simulation.exchange("A");
    exchange.submit({.agentId = 9, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 100});
    exchange.submit({.agentId = 10, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 100});
    require(exchange.lastTradePrice("XYZ") == 100, "test must establish an actual trade");
    const auto bid = exchange.submit({.agentId = 9, .userRef = 2, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 199});
    const auto ask = exchange.submit({.agentId = 10, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 203});
    publish(exchange);
    f.simulation.scheduleWake(1, 1);
    f.simulation.runUntil(1);
    require(f.maker->lastMidpoint() == 201 && f.maker->accepted.front().price == 199,
        "cached midpoint must override its older reported trade");
    exchange.cancel({.agentId = 9, .userRef = 2});
    exchange.cancel({.agentId = 10, .userRef = 2});
    f.maker->cancelAllOrders();
    f.simulation.runUntil(2);
    f.simulation.scheduleWake(1, 3);
    f.simulation.scheduleWake(1, 3);
    f.simulation.runUntil(3);
    require(f.maker->cancellations == 6 && f.maker->accepted.size() == 12 &&
        f.maker->lastMidpoint() == 100 && f.maker->accepted[6].price == 92,
        "empty streamed book uses latest trade; duplicate wakes cannot stack ladders");
    require(f.oracle->observations == 0, "refreshes must never observe fundamentals");
    f.maker->cancelAllOrders();
    f.simulation.runUntil(4);
    exchange.submit({.agentId = 9, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 106});
    exchange.submit({.agentId = 10, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 106});
    publish(exchange);
    f.simulation.scheduleWake(1, 5);
    f.simulation.runUntil(5);
    require(f.maker->lastMidpoint() == 106 && f.maker->accepted[12].price == 98,
        "fallback must advance to the latest reported trade, not retain the previous midpoint or trade");

    Fixture empty;
    empty.simulation.scheduleWake(1, 1);
    empty.simulation.runUntil(1);
    require(empty.maker->accepted.empty() && !empty.maker->lastMidpoint(),
        "no initial market price means no invented quote centre");
    empty.simulation.exchange("A").submit({.agentId = 9, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    empty.simulation.exchange("A").submit({.agentId = 10, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 102});
    publish(empty.simulation.exchange("A"));
    empty.simulation.scheduleWake(1, 2);
    empty.simulation.runUntil(2);
    require(empty.maker->accepted.size() == 6 && empty.maker->lastMidpoint() == 100,
        "a skipped refresh must not leave the maker stuck awaiting market data");
}

void streamGuards()
{
    Fixture f(3);
    f.simulation.runUntil(10);
    MarketData data{.marketId = "A", .symbol = "XYZ", .timestamp = 10,
        .sourceSequence = 5,
        .hasBestBid = true, .bestBidPrice = 99, .hasBestAsk = true, .bestAskPrice = 101};
    auto wrong = data; wrong.marketId = "OTHER"; f.maker->onMarketData(wrong);
    wrong = data; wrong.symbol = "OTHER"; f.maker->onMarketData(wrong);
    wrong = data; wrong.requestId = 2; f.maker->onMarketData(wrong);
    wrong = data; wrong.timestamp = 11; f.maker->onMarketData(wrong);
    require(!f.maker->cachedBestBid(), "wrong venue/symbol/request and future quotes must be ignored");
    f.maker->onMarketData(data);
    f.maker->onMarketData(data);
    wrong = data; wrong.timestamp = 9; wrong.sourceSequence = 6; wrong.bestBidPrice = 80;
    f.maker->onMarketData(wrong);
    wrong = data; wrong.sourceSequence = 4; wrong.bestBidPrice = 81;
    f.maker->onMarketData(wrong);
    require(f.maker->cachedBestBid() == 99 && !f.maker->lastMidpoint() && f.maker->accepted.empty(),
        "streams only update cache; stale time/sequence cannot roll it back");
    f.simulation.scheduleWake(1, 20);
    f.simulation.runUntil(30);
    require(f.maker->accepted.size() == 6 && f.maker->lastMidpoint() == 100,
        "wake uses latest delivered quote even when it predates the wake");
    f.maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 30, .sourceSequence = 999});
    require(!f.maker->cachedBestBid() && !f.maker->cachedBestAsk(),
        "an empty feed view must clear both cached prices rather than preserve stale quotes");
    f.simulation.scheduleWake(1, 40);
    f.simulation.runUntil(50);
    require(f.maker->accepted.size() == 6 && f.maker->openOrderCount() == 0,
        "empty cache without trade fallback cancels old ladder and skips replacement");
    Fixture odd(2, false, 15);
    odd.maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 0,
        .hasLastTrade = true, .lastTradePrice = 100});
    odd.maker->wake(0);
    odd.simulation.runUntil(15);
    require(odd.maker->accepted[0].price == 92 && odd.maker->accepted[1].price == 108,
        "odd configured fallback spreads must still round anchors outward when quote sides are missing");
}

void delayedCacheAndImmediateRefresh()
{
    Fixture f(5);
    auto& exchange = f.simulation.exchange("A");
    exchange.submit({.agentId = 9, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    auto ask = exchange.submit({.agentId = 10, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 105});
    publish(exchange);
    f.simulation.runUntil(15);
    require(f.maker->cachedBestBid() == 99 && f.maker->cachedBestAsk() == 105 && f.maker->accepted.empty(),
        "delivered feed seeds cache without submitting orders");
    f.simulation.scheduleWake(1, 20);
    f.simulation.runUntil(35);
    require(f.maker->accepted.size() == 6 && f.maker->acceptedTimes.front() == 30,
        "first ladder needs only order send/ack latency, not a BBO request round trip");
    f.simulation.scheduleWake(1, 40);
    f.simulation.runUntil(41);
    require(f.maker->pendingOrderCount() == 6 && f.maker->openOrderCount() == 6 && f.maker->cancellations == 0,
        "replacement is submitted during the wake before old-order cancellation acknowledgements");
    exchange.cancel({.agentId = 10, .userRef = 1});
    ask = exchange.submit({.agentId = 10, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 103});
    publish(exchange);
    (void)ask;
    f.simulation.runUntil(60);
    require(f.maker->accepted.size() == 12 && f.maker->acceptedTimes[6] == 50 && f.maker->accepted[6].price == 99 &&
        f.maker->accepted[7].price == 105 && f.maker->lastMidpoint() == 102 && f.maker->cachedBestAsk() == 103,
        "replacement requires no cancel round trip; later feed updates do not trigger another ladder");
    f.simulation.scheduleWake(1, 70);
    f.simulation.runUntil(95);
    require(f.maker->accepted.size() == 18 && f.maker->accepted[12].price == 99 &&
        f.maker->accepted[13].price == 103 && f.maker->lastMidpoint() == 101,
        "next wake adapts its half-spread to the updated stream while preserving configured spacing");
}

void refreshWhileSubmissionsArePending()
{
    Fixture f(5);
    auto& exchange = f.simulation.exchange("A");
    exchange.submit({.agentId = 9, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    exchange.submit({.agentId = 10, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 101});
    publish(exchange);
    f.simulation.runUntil(15);
    f.simulation.scheduleWake(1, 20);
    f.simulation.scheduleWake(1, 22);
    f.simulation.scheduleWake(1, 22);
    f.simulation.runUntil(23);
    require(f.maker->pendingOrderCount() == 12 && f.maker->openOrderCount() == 0,
        "a distinct wake may submit while previous acceptances are pending; duplicate wake cannot stack ladders");
    f.simulation.runUntil(45);
    require(f.maker->accepted.size() == 12 && f.maker->acceptedTimes[6] == 32 &&
        f.maker->cancellations == 6 && f.maker->openOrderCount() == 6 && f.maker->pendingOrderCount() == 0,
        "old pending submissions cancel on acceptance without canceling the new ladder");
}

void cancellationDoesNotReleaseRiskReservations()
{
    Fixture f(5);
    f.maker->setRiskLimits(TradingRiskLimits{.maxLongPosition = 3});
    auto& exchange = f.simulation.exchange("A");
    exchange.submit({.agentId = 9, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    exchange.submit({.agentId = 10, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 101});
    publish(exchange);
    f.simulation.scheduleWake(1, 20);
    f.simulation.runUntil(35);
    f.simulation.scheduleWake(1, 40);
    f.simulation.runUntil(41);
    require(f.maker->pendingOrderCount() == 3 && f.maker->openOrderCount() == 6,
        "unconfirmed cancellations still reserve old buy exposure, preventing unsafe replacement buys");
    f.simulation.runUntil(60);
    require(f.maker->accepted.size() == 9 && f.maker->openOrderCount() == 3,
        "risk-blocked rungs are not retried automatically upon cancellation acknowledgements");
}

void oldOrderCanFillBeforeCancelArrives()
{
    Fixture f(5);
    auto& exchange = f.simulation.exchange("A");
    exchange.submit({.agentId = 9, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    const auto bid = exchange.bestBid("XYZ")->firstOrderId;
    exchange.submit({.agentId = 10, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 101});
    publish(exchange);
    f.simulation.scheduleWake(1, 20);
    f.simulation.runUntil(35);

    exchange.cancel({.agentId = 9, .userRef = 1});
    publish(exchange);
    f.simulation.scheduleWake(1, 40);
    f.simulation.runUntil(42);
    exchange.submit({.agentId = 9, .userRef = 2, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 99});
    f.simulation.runUntil(60);
    require(f.maker->holdings("XYZ") == 1 && f.maker->cancellations == 5 && f.maker->rejections == 1 &&
        f.maker->accepted.size() == 12 && f.maker->openOrderCount() == 6,
        "an old order can fill in flight; its cancel rejection must not block or remove replacement orders");
}

void nbboMode()
{
    auto config = simulationConfig(std::make_shared<CountingOracle>(), 1);
    config.markets.push_back({.id = "B", .exchangeId = 101, .exchange = {.symbols = {"XYZ"}}});
    MarketOrchestrator simulation(config);
    simulation.addAgent(std::make_unique<SipAgent>(50, "sip", SipAgentConfig{
        .nbboMarketId = "CONSOLIDATED", .symbols = {"XYZ"}, .nbboComputationDelay = 3}));
    auto agent = std::make_unique<Maker>(1, "mm", "XYZ", MarketMakerAgentConfig{
        .marketId = "A", .quantity = 1, .levels = 3, .spacing = 10, .spread = 16, .wakeSchedule = {},
        .quoteSource = MarketMakerQuoteSource::SipNbbo, .sipAgentId = 50, .nbboMarketId = "CONSOLIDATED"});
    auto* maker = agent.get();
    maker->setSubscribedMarkets({"A"});
    simulation.addAgent(std::move(agent));
    simulation.runUntil(0);
    simulation.exchange("A").submit({.agentId = 9, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    simulation.exchange("A").submit({.agentId = 10, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 111});
    simulation.exchange("B").submit({.agentId = 9, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 105});
    simulation.exchange("B").submit({.agentId = 10, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 107});
    publish(simulation.exchange("A"));
    publish(simulation.exchange("B"));
    simulation.runUntil(15);
    require(maker->cachedBestBid() == 105 && maker->cachedBestAsk() == 107 && maker->accepted.empty(),
        "NBBO cache consolidates different venues without submitting orders");
    maker->onMarketData({.marketId = "A", .symbol = "XYZ", .timestamp = 15,
        .hasBestBid = true, .bestBidPrice = 1, .hasBestAsk = true, .bestAskPrice = 3});
    simulation.scheduleWake(1, 20);
    simulation.runUntil(25);
    require(maker->lastMidpoint() == 106 && maker->accepted.size() == 6 && maker->accepted[0].price == 105 &&
        maker->accepted[1].price == 107,
        "NBBO mode derives midpoint and half-spread from NBBO, not local quote fields, and executes on A");
}

void orderedTradeFallback()
{
    Fixture f;
    f.maker->onTradePrint({.header = {.marketId = "A", .channel = MarketDataFeedType::Trades,
        .symbol = "XYZ", .feedSequence = 2, .sourceMutationSequence = 20, .exchangeTimestamp = 0},
        .trade = {.price = 106, .quantity = 1}});
    f.maker->onTradePrint({.header = {.marketId = "A", .channel = MarketDataFeedType::Trades,
        .symbol = "XYZ", .feedSequence = 1, .sourceMutationSequence = 19, .exchangeTimestamp = 0},
        .trade = {.price = 100, .quantity = 1}});
    f.maker->wake(0);
    f.simulation.runUntil(1);
    require(f.maker->lastMidpoint() == 106 && f.maker->accepted[0].price == 98,
        "out-of-order trades at the same timestamp cannot regress fallback");
}

class NbboObserver final : public BaseAgent {
public:
    NbboObserver() : BaseAgent(2, "late", "observer") {}
    void wake(Timestamp) override {}
    std::vector<NbboUpdateMessage> updates;
    std::vector<Timestamp> receivedTimes;
protected:
    void onMessage(const Message& message) override
    {
        if (const auto* update = std::get_if<NbboUpdateMessage>(&message.payload)) {
            updates.push_back(*update);
            receivedTimes.push_back(currentTime());
        }
        BaseAgent::onMessage(message);
    }
};

void lateSipSubscription()
{
    MarketOrchestrator simulation(simulationConfig(std::make_shared<CountingOracle>(), 2));
    simulation.addAgent(std::make_unique<SipAgent>(50, "sip", SipAgentConfig{
        .nbboMarketId = "CONSOLIDATED", .symbols = {"XYZ"}, .nbboComputationDelay = 3}));
    auto observer = std::make_unique<NbboObserver>();
    auto* reader = observer.get();
    simulation.addAgent(std::move(observer));
    simulation.runUntil(0);
    simulation.exchange("A").submit({.agentId = 9, .symbol = "XYZ", .side = Side::Buy, .quantity = 1, .price = 99});
    const auto ask = simulation.exchange("A").submit({.agentId = 10, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 101});
    publish(simulation.exchange("A"));
    simulation.runUntil(10);
    simulation.exchange("A").cancel({.agentId = 10, .userRef = 1});
    simulation.exchange("A").submit({.agentId = 10, .symbol = "XYZ", .side = Side::Sell, .quantity = 1, .price = 103});
    publish(simulation.exchange("A"));
    require(!simulation.subscribeSipMarketData(50, 2, "XYZ", 0, "WRONG"),
        "SIP source label must match without exposing other agents' state");
    require(simulation.subscribeSipMarketData(50, 2, "XYZ", 0, "CONSOLIDATED"), "late subscription must succeed");
    simulation.runUntil(13);
    require(reader->updates.empty(), "initial SIP quote must obey subscription and reply network delays");
    simulation.runUntil(14);
    require(reader->updates.size() == 1 && reader->receivedTimes[0] == 14 &&
        reader->updates[0].data.bestBidPrice == 99 && reader->updates[0].data.bestAskPrice == 101 &&
        reader->updates[0].venueQuotes.size() == 1 && reader->updates[0].venueQuotes[0].bestAskPrice == 101,
        "late subscriber receives latest published NBBO and its matching venue view without another mutation");
    simulation.runUntil(17);
    require(reader->updates.back().data.bestAskPrice == 103 && reader->receivedTimes.back() == 17,
        "newer pending SIP view cannot bypass its computation and network delays through bootstrap");
}

void invalidSources()
{
    for (const auto source : {0, 1, 2, 3}) {
        bool rejected = false;
        try {
            MarketOrchestrator simulation(simulationConfig(std::make_shared<CountingOracle>()));
            auto config = MarketMakerAgentConfig{.marketId = "A", .wakeSchedule = {}};
            if (source != 3) {
                config.quoteSource = MarketMakerQuoteSource::SipNbbo;
                config.sipAgentId = source == 0 ? std::nullopt : std::optional<AgentId>{50};
                config.nbboMarketId = source == 2 ? "A" : "WRONG";
                simulation.addAgent(std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.symbols = {"XYZ"}}));
            }
            auto maker = std::make_unique<Maker>(1, "mm", "XYZ", config);
            if (source != 3) maker->setSubscribedMarkets({"A"});
            simulation.addAgent(std::move(maker));
            simulation.runUntil(0);
        } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "missing SIP id, mismatched/colliding label and missing venue permission must be rejected");
    }
}
}

int main()
{
    try {
        adaptiveAndFallbackPricing();
        adaptiveSpreadWithUnitSpacing();
        observedTradesAndRefresh();
        streamGuards();
        delayedCacheAndImmediateRefresh();
        refreshWhileSubmissionsArePending();
        cancellationDoesNotReleaseRiskReservations();
        oldOrderCanFillBeforeCancelArrives();
        nbboMode();
        orderedTradeFallback();
        lateSipSubscription();
        invalidSources();
        std::cout << "Market maker midpoint tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
