#include "lobex/agents/trading/strategies/noise_agent.hpp"
#include "lobex/agents/sip/sip_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/constant_oracle.hpp"
#include "lobex/oracle/oracle.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Function> void invalid(Function&& function)
{
    try { function(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("expected invalid_argument");
}

class CountingOracle final : public Oracle {
public:
    mutable unsigned fundamentals{}, observations{};
    bool supportsSymbol(const Symbol&) const noexcept override { return true; }
    std::optional<Price> fundamentalValue(const Symbol&, Timestamp) const override
    { ++fundamentals; return 100000; }
    std::optional<Price> observedPrice(const Symbol&, Timestamp, AgentId, std::mt19937_64&) const override
    { ++observations; return 100000; }
};

MarketSimulationConfig configuration(Timestamp stop = 40, Timestamp latency = 0)
{
    MarketSimulationConfig config;
    config.kernel.stopTime = stop;
    config.kernel.defaultNetworkLatency.fixedDelay = latency;
    config.markets = {{.id = "A", .exchangeId = 100000, .exchange = {.symbols = {"XYZ"}}}};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    return config;
}

NoiseAgent* addNoise(MarketOrchestrator& simulation, AgentId id, NoiseAgentConfig config)
{
    auto agent = std::make_unique<NoiseAgent>(id, "noise-" + std::to_string(id), "XYZ", config);
    auto* result = agent.get();
    agent->setTradingMarkets({"A"});
    simulation.addAgent(std::move(agent));
    return result;
}

std::vector<OrderAccepted> accepted(const Exchange& exchange, AgentId id)
{
    std::vector<OrderAccepted> result;
    for (const auto& event : exchange.events()) {
        if (const auto* order = std::get_if<OrderAccepted>(&event); order && order->agentId == id)
            result.push_back(*order);
    }
    return result;
}

void decision_cases(std::ostream* output)
{
    if (output) *output << "case,side,quantity,bid,ask,submitted,price,type,tif\n";
    unsigned buys{}, sells{}, skipped{};
    for (unsigned mask = 0; mask < 4; ++mask) {
        for (AgentId id = 1; id <= 64; ++id) {
            auto config = configuration(40, 2);
            auto oracle = std::make_shared<CountingOracle>();
            config.oracle = oracle;
            MarketOrchestrator simulation(config);
            auto* agent = addNoise(simulation, id, {.minQuantity = 30, .maxQuantity = 30, .activationTime = 10});
            simulation.schedule(1, [&] {
                if (mask & 1) simulation.exchange("A").submit({.agentId = 900001, .symbol = "XYZ",
                    .side = Side::Buy, .quantity = 100, .price = 99});
                if (mask & 2) simulation.exchange("A").submit({.agentId = 900002, .symbol = "XYZ",
                    .side = Side::Sell, .quantity = 100, .price = 101});
            });

            simulation.scheduleWake(id, 3);
            simulation.scheduleWake(id, 11);
            simulation.scheduleWake(id, 25);
            simulation.runUntil(13);
            require(agent->hasActivated() && !agent->chosenSide(), "local agent must wait for the delayed quote response");
            require(accepted(simulation.exchange("A"), id).empty(), "no order before quote delivery");
            require(oracle->fundamentals == 0 && oracle->observations == 0,
                "initialization, wake and quote request must not access the oracle");
            simulation.run();
            const auto side = agent->chosenSide();
            require(side.has_value(), "one side draw even when the opposite quote is missing");
            const bool buy = *side == Side::Buy;
            buy ? ++buys : ++sells;
            const bool shouldSubmit = buy ? (mask & 2) != 0 : (mask & 1) != 0;
            const auto orders = accepted(simulation.exchange("A"), id);
            require(orders.size() == static_cast<std::size_t>(shouldSubmit), "exactly one order iff the chosen opposite quote exists");
            if (!shouldSubmit) ++skipped;
            if (shouldSubmit) {
                const auto& order = orders.front();
                require(order.side == *side && order.quantity == 30 && !order.price &&
                    order.type == OrderType::Market && order.tif == TimeInForce::ImmediateOrCancel && order.timestamp == 16,
                    "ABIDES-like side, size and quote eligibility; native IOC market through ordinary latency");
                require(agent->holdings("XYZ") == (buy ? 30 : -30), "native private reports must update inventory");
            }
            require(agent->orderQuantity() == 30 && oracle->observations == 0 &&
                oracle->fundamentals == 0,
                "neither the noise agent nor exchange trade reporting may query fundamentals");
            if (output) *output << mask << '-' << id << ',' << (buy ? "B" : "S") << ",30,"
                << ((mask & 1) ? 99 : 0) << ',' << ((mask & 2) ? 101 : 0) << ',' << shouldSubmit << ','
                << "0,market,ioc\n";
        }
    }
    require(buys > 0 && sells > 0 && skipped > 0, "fixtures must exercise both sides and skips");
    std::cout << "256 native decision cases passed, including missing quotes and duplicate wakes.\n";
}

void partial_fills_and_stale_quotes(std::ostream* output)
{
    if (output) *output << "case,scenario,side,requested,filled,rested,cash_change\n";
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        unsigned buys{}, sells{};
        for (AgentId id = 1; id <= 24; ++id) {
            MarketOrchestrator simulation(configuration(40, 2));
            auto* agent = addNoise(simulation, id, {.minQuantity = 30, .maxQuantity = 30, .activationTime = 10});
            OrderId bid{}, ask{}, deepBid{}, deepAsk{};
            simulation.schedule(1, [&] {
                bid = simulation.exchange("A").submit({.agentId = 900001, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = 5, .price = 99});
                ask = simulation.exchange("A").submit({.agentId = 900002, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = 5, .price = 101});
                const Quantity depth = scenario == 2 ? 7 : 100;
                deepBid = simulation.exchange("A").submit({.agentId = 900003, .userRef = 1, .symbol = "XYZ", .side = Side::Buy, .quantity = depth, .price = 95});
                deepAsk = simulation.exchange("A").submit({.agentId = 900004, .userRef = 1, .symbol = "XYZ", .side = Side::Sell, .quantity = depth, .price = 105});
            });
            if (scenario == 1 || scenario == 3) simulation.schedule(15, [&] {
                simulation.exchange("A").cancel({.agentId = 900001, .userRef = 1});
                simulation.exchange("A").cancel({.agentId = 900002, .userRef = 1});
                if (scenario == 3) {
                    simulation.exchange("A").cancel({.agentId = 900003, .userRef = 1});
                    simulation.exchange("A").cancel({.agentId = 900004, .userRef = 1});
                }
            });
            simulation.runUntil(20);
            const bool buy = agent->chosenSide() == Side::Buy;
            buy ? ++buys : ++sells;
            const auto orders = accepted(simulation.exchange("A"), id);
            require(orders.size() == 1 && !orders.front().price && orders.front().type == OrderType::Market,
                "noise request must be a genuinely unpriced native market order");
            require(agent->openOrderCount() == 0 && agent->pendingOrderCount() == 0,
                "market remainder must be cancelled, never rested");
            const Position filled = scenario == 2 ? 12 : scenario == 3 ? 0 : 30;
            require(agent->holdings("XYZ") == (buy ? filled : -filled), "market must sweep available live depth despite stale quotes");
            const Cash cashChange = scenario == 3 ? 0 : scenario == 1 ? (buy ? -3150 : 2850)
                : scenario == 2 ? (buy ? -1240 : 1160) : (buy ? -3130 : 2870);
            require(agent->cash() == agent->startingCash() + cashChange, "market fill cash matches each execution level");
            if (output) *output << scenario << '-' << id << ',' << scenario << ',' << (buy ? 'B' : 'S')
                << ",30," << filled << ",0," << agent->cash() - agent->startingCash() << '\n';
            simulation.run();
        }
        require(buys && sells, "sweep/stale/partial/empty fixtures must exercise both directions");
    }
}

void sip_quotes_are_delivered_not_read_from_live_books()
{
    unsigned buys{}, sells{};
    for (AgentId id = 1; id <= 24; ++id) {
        auto config = configuration(40, 1);
        config.markets.push_back({.id = "B", .exchangeId = 100001, .exchange = {.symbols = {"XYZ"}}});
        MarketOrchestrator simulation(config);
        auto sip = std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.nbboMarketId = "CONSOLIDATED",
            .symbols = {"XYZ"}, .nbboComputationDelay = 3});
        simulation.addAgent(std::move(sip));
        auto* agent = addNoise(simulation, id, {.minQuantity = 30, .maxQuantity = 30,
            .quoteSource = NoiseQuoteSource::SipNbbo, .sipAgentId = 50,
            .nbboMarketId = "CONSOLIDATED", .activationTime = 10});
        simulation.schedule(1, [&] {
            simulation.exchange("A").submit({.agentId = 900002, .symbol = "XYZ", .side = Side::Sell, .quantity = 100, .price = 101});
            simulation.exchange("B").submit({.agentId = 900003, .symbol = "XYZ", .side = Side::Buy, .quantity = 100, .price = 105});
            simulation.exchange("B").submit({.agentId = 900004, .symbol = "XYZ", .side = Side::Sell, .quantity = 100, .price = 106});
        });

        simulation.schedule(9, [&] {
            simulation.exchange("B").submit({.agentId = 900005, .symbol = "XYZ", .side = Side::Buy, .quantity = 101, .price = 107});
        });
        simulation.scheduleWake(id, 20);
        simulation.run();
        const auto orders = accepted(simulation.exchange("A"), id);
        const bool buy = agent->chosenSide() == Side::Buy;
        buy ? ++buys : ++sells;
        require(orders.size() == 1 && !orders.front().price && orders.front().type == OrderType::Market,
            "delivered NBBO must allow both sides even though local bid is absent; order is unpriced");
        require(agent->holdings("XYZ") == (buy ? 30 : 0) && agent->openOrderCount() == 0,
            "SIP quote gates submission, but market executes only local live liquidity unless routing is configured");
    }
    require(buys && sells, "SIP fixtures must exercise both directions");

    MarketOrchestrator empty(configuration());
    empty.addAgent(std::make_unique<SipAgent>(50, "sip", SipAgentConfig{.symbols = {"XYZ"}, .nbboComputationDelay = 20}));
    auto* agent = addNoise(empty, 1, {.quoteSource = NoiseQuoteSource::SipNbbo, .sipAgentId = 50, .activationTime = 10});
    empty.schedule(1, [&] {
        empty.exchange("A").submit({.agentId = 900001, .symbol = "XYZ", .side = Side::Buy, .quantity = 100, .price = 99});
        empty.exchange("A").submit({.agentId = 900002, .symbol = "XYZ", .side = Side::Sell, .quantity = 100, .price = 101});
    });
    empty.run();
    require(agent->hasActivated() && agent->chosenSide() && accepted(empty.exchange("A"), 1).empty(),
        "missing delivered NBBO consumes the single opportunity");
}

void quote_validation_and_close()
{
    MarketOrchestrator simulation(configuration(12, 2));
    auto* agent = addNoise(simulation, 1, {.activationTime = 10});
    simulation.runUntil(10);
    agent->onMarketData({.marketId = "WRONG", .symbol = "XYZ", .requestId = 1, .timestamp = 10,
        .hasBestBid = true, .bestBidPrice = 99, .hasBestAsk = true, .bestAskPrice = 101});
    agent->onMarketData({.marketId = "A", .symbol = "WRONG", .requestId = 1, .timestamp = 10});
    agent->onMarketData({.marketId = "A", .symbol = "XYZ", .requestId = 2, .timestamp = 10});
    agent->onMarketData({.marketId = "A", .symbol = "XYZ", .requestId = 1, .timestamp = 9});
    agent->onMarketData({.marketId = "A", .symbol = "XYZ", .requestId = 1, .timestamp = 11});
    require(!agent->chosenSide(), "wrong source/symbol/request, old and future quotes must not trigger decisions");
    simulation.run();
    agent->onMarketData({.marketId = "A", .symbol = "XYZ", .requestId = 1, .timestamp = 12,
        .hasBestBid = true, .bestBidPrice = 99, .hasBestAsk = true, .bestAskPrice = 101});
    require(!agent->chosenSide() && accepted(simulation.exchange("A"), 1).empty(), "response arriving after close cannot submit an order");
}

void population(std::ostream* output)
{
    constexpr AgentId trials = 10000;
    auto config = configuration(1000100);
    config.kernel.startTime = 100;
    MarketOrchestrator simulation(config);
    std::vector<NoiseAgent*> agents;
    for (AgentId id = 1; id <= trials; ++id) agents.push_back(addNoise(simulation, id, {}));
    simulation.schedule(100, [&] {
        simulation.exchange("A").submit({.agentId = 900001, .symbol = "XYZ", .side = Side::Buy, .quantity = 1000000, .price = 99});
        simulation.exchange("A").submit({.agentId = 900002, .symbol = "XYZ", .side = Side::Sell, .quantity = 1000000, .price = 101});
    });
    simulation.run();
    std::map<AgentId, unsigned> orderCounts;
    for (const auto& event : simulation.exchange("A").events())
        if (const auto* order = std::get_if<OrderAccepted>(&event); order && order->agentId <= trials) ++orderCounts[order->agentId];
    double timeMean{}, quantityMean{};
    unsigned outer{}, buys{};
    if (output) *output << "id,quantity,activation_time,normalized_time,side\n";
    for (const auto* agent : agents) {
        const auto time = *agent->activationTime();
        const auto normalized = static_cast<double>(time - 100) / 1000000.0;
        require(time >= 100 && time <= 1000100 && agent->orderQuantity() >= 20 && agent->orderQuantity() < 50,
            "activation and quantity remain within configured bounds");
        require(agent->hasActivated() && agent->chosenSide() && orderCounts[agent->id()] == 1,
            "population agents each submit exactly once when both sides exist");
        timeMean += normalized;
        quantityMean += agent->orderQuantity();
        if (normalized < 0.25 || normalized > 0.75) ++outer;
        const bool buy = agent->chosenSide() == Side::Buy;
        if (buy) ++buys;
        if (output) *output << agent->id() << ',' << agent->orderQuantity() << ',' << time << ',' << normalized << ',' << (buy ? 'B' : 'S') << '\n';
    }
    require(std::abs(timeMean / trials - 0.5) < 0.02 && std::abs(static_cast<double>(outer) / trials - 0.875) < 0.025,
        "U-quadratic regression: mean 0.5 and 87.5% in outer quarters");
    require(std::abs(quantityMean / trials - 34.5) < 0.5 && std::abs(static_cast<double>(buys) / trials - 0.5) < 0.025,
        "uniform fixed sizes and equally likely sides");
    std::cout << "Population n=10000: normalized activation mean=" << timeMean / trials
        << ", outer-quarter share=" << static_cast<double>(outer) / trials << ", size mean=" << quantityMean / trials
        << ", buy share=" << static_cast<double>(buys) / trials << '\n';
}

void seeded_initialization_and_validation()
{
    std::optional<Timestamp> expectedTime;
    Quantity expectedQuantity{};
    for (bool extraAgent : {false, true}) {
        MarketOrchestrator simulation(configuration(100));
        if (extraAgent) addNoise(simulation, 9, {});
        auto* agent = addNoise(simulation, 1, {});
        simulation.runUntil(0);
        if (!extraAgent) { expectedTime = agent->activationTime(); expectedQuantity = agent->orderQuantity(); }
        else require(expectedTime == agent->activationTime() && expectedQuantity == agent->orderQuantity(),
            "unrelated agents cannot change this agent's initialization draws");
    }
    invalid([] { NoiseAgent(1, "bad", "XYZ", {.minQuantity = 0}); });
    invalid([] { NoiseAgent(1, "bad", "XYZ", {.minQuantity = 50, .maxQuantity = 20}); });
    invalid([] { NoiseAgent(1, "bad", "XYZ", {.quoteSource = NoiseQuoteSource::SipNbbo}); });
    invalid([] { NoiseAgent(1, "bad", "XYZ", {}, -1); });
    invalid([] { MarketOrchestrator simulation(configuration()); addNoise(simulation, 1, {.activationTime = 41}); simulation.runUntil(0); });
    invalid([] { MarketOrchestrator simulation(configuration()); addNoise(simulation, 1,
        {.quoteSource = NoiseQuoteSource::SipNbbo, .sipAgentId = 999}); simulation.runUntil(0); });
    invalid([] {
        MarketOrchestrator simulation(configuration());
        auto agent = std::make_unique<NoiseAgent>(1, "bad", "XYZ");
        agent->setTradingMarkets({}); simulation.addAgent(std::move(agent)); simulation.runUntil(0);
    });
    MarketOrchestrator maximum(configuration(std::numeric_limits<Timestamp>::max()));
    const auto* agent = addNoise(maximum, 1, {});
    maximum.runUntil(0);
    require(agent->activationTime().has_value(), "maximum timestamp horizon must sample without overflowing");
}
}

int main(int argc, char** argv)
{
    try {
        std::ofstream decisions, samples, executions;
        if (argc == 2) {
            const std::filesystem::path directory(argv[1]);
            if (!std::filesystem::is_directory(directory)) throw std::invalid_argument("missing export directory");
            decisions.exceptions(std::ios::failbit | std::ios::badbit);
            samples.exceptions(std::ios::failbit | std::ios::badbit);
            executions.exceptions(std::ios::failbit | std::ios::badbit);
            decisions.open(directory / "lobex_decisions.csv"); samples.open(directory / "lobex_population.csv");
            executions.open(directory / "lobex_executions.csv");
        } else if (argc != 1) throw std::invalid_argument("usage: noise_agent_tests [export_directory]");
        decision_cases(argc == 2 ? &decisions : nullptr);
        partial_fills_and_stale_quotes(argc == 2 ? &executions : nullptr);
        sip_quotes_are_delivered_not_read_from_live_books();
        quote_validation_and_close();
        seeded_initialization_and_validation();
        population(argc == 2 ? &samples : nullptr);
        std::cout << "noise agent tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
