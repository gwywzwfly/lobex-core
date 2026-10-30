#include "lobex/agents/trading/strategies/giveaway_agent.hpp"
#include "lobex/agents/trading/strategies/zero_intelligence_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/constant_oracle.hpp"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace {
using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

OrderAccepted submitWithFixedSurplus(Surplus surplus, AgentId id)
{
    MarketSimulationConfig config;
    config.kernel.stopTime = 1;
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);

    MarketOrchestrator simulation(config);
    auto agent = std::make_unique<ZeroIntelligenceAgent>(id, "zi", "XYZ",
        std::make_unique<AgentValuation>(), 1, WakeScheduleConfig{},
        SurplusRange{.min = surplus, .max = surplus});
    agent->setTradingMarkets({"A"});
    simulation.addAgent(std::move(agent));
    simulation.scheduleWake(id, 0);
    simulation.runUntil(0);

    for (const auto& event : simulation.exchange("A").events()) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->agentId == id) {
            return *accepted;
        }
    }
    throw std::runtime_error("ZI order was not accepted");
}

void signedSurplusMovesQuotesInBothDirections()
{
    static_assert(std::is_signed_v<Price>);
    static_assert(std::is_signed_v<Surplus>);

    const auto positive = submitWithFixedSurplus(10, 1);
    require(positive.price.has_value(), "ZI limit order must have a price");
    require(*positive.price == (positive.side == Side::Buy ? 90 : 110),
        "positive surplus must make the quote less aggressive");

    const auto negative = submitWithFixedSurplus(-10, 2);
    require(negative.price.has_value(), "ZI limit order must have a price");
    require(*negative.price == (negative.side == Side::Buy ? 110 : 90),
        "negative surplus must make the quote more aggressive");
}

void giveawayPricesAtValuation()
{
    MarketSimulationConfig config;
    config.kernel.stopTime = 1;
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);

    MarketOrchestrator simulation(config);
    auto agent = std::make_unique<GiveawayAgent>(3, "giveaway", "XYZ",
        std::make_unique<AgentValuation>(), 1);
    require(agent->type() == "GiveawayAgent", "giveaway must expose its own runtime type");
    agent->setTradingMarkets({"A"});
    simulation.addAgent(std::move(agent));
    simulation.scheduleWake(3, 0);
    simulation.runUntil(0);

    for (const auto& event : simulation.exchange("A").events()) {
        if (const auto* accepted = std::get_if<OrderAccepted>(&event); accepted && accepted->agentId == 3) {
            require(accepted->price == 100, "giveaway must submit at its valuation");
            return;
        }
    }
    throw std::runtime_error("giveaway order was not accepted");
}

}

int main()
{
    try {
        signedSurplusMovesQuotesInBothDirections();
        giveawayPricesAtValuation();
        std::cout << "zero intelligence agent tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
