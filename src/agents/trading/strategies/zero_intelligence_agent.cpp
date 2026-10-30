#include "lobex/agents/trading/strategies/zero_intelligence_agent.hpp"

#include "price_utils.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>

namespace lobex {

ZeroIntelligenceAgent::ZeroIntelligenceAgent(
    AgentId id,
    std::string name,
    Symbol symbol,
    std::unique_ptr<AgentValuation> agentValuation,
    Quantity maxQuantity,
    WakeScheduleConfig wakeSchedule,
    SurplusRange surplusRange,
    Quantity minQuantity)
    : ZeroIntelligenceAgent(id, std::move(name), std::move(symbol), std::move(agentValuation),
          maxQuantity, wakeSchedule, surplusRange, minQuantity, "ZeroIntelligenceAgent")
{
}

ZeroIntelligenceAgent::ZeroIntelligenceAgent(
    AgentId id,
    std::string name,
    Symbol symbol,
    std::unique_ptr<AgentValuation> agentValuation,
    Quantity maxQuantity,
    WakeScheduleConfig wakeSchedule,
    SurplusRange surplusRange,
    Quantity minQuantity,
    std::string type)
    : TradingAgent(id, std::move(name), std::move(type)),
      symbol_(std::move(symbol)),
      maxQuantity_(maxQuantity),
      minQuantity_(minQuantity),
      surplusRange_(surplusRange)
{
    requireSymbol(symbol_);
    if (minQuantity_ == 0 || maxQuantity_ < minQuantity_) {
        throw std::invalid_argument("ZI quantity range must be positive and ordered");
    }
    if (surplusRange_.max < surplusRange_.min) {
        throw std::invalid_argument("surplus bounds must be ordered");
    }
    if (surplusRange_.min == std::numeric_limits<Surplus>::min()) {
        throw std::invalid_argument("ZI surplus range minimum is unsupported");
    }
    setWakeModel(makeWakeModel(wakeSchedule));
    if (!agentValuation) {
        throw std::invalid_argument("ZeroIntelligenceAgent requires an AgentValuation");
    }

    setRandomStreamNamespace(agentValuation->privateValueSchedule()
        ? this->type() : "Fundamental" + this->type());
    setValuation(std::move(agentValuation));
}

void ZeroIntelligenceAgent::onSimulationStarting(Timestamp startTime)
{
    (void)this->singleTradingMarket();
    TradingAgent::onSimulationStarting(startTime);
    scheduleInitialWake(startTime);
}

void ZeroIntelligenceAgent::wake(Timestamp timestamp)
{
    this->cancelAllOrders();

    std::uniform_int_distribution<int> sideDist(0, 1);
    std::uniform_int_distribution<Quantity> quantityDist(minQuantity_, maxQuantity_);
    const Side side = sideDist(this->rng()) == 0 ? Side::Buy : Side::Sell;
    const Quantity quantity = quantityDist(this->rng());
    const Price valuation = this->observedEconomicUnitValue(symbol_, side, quantity, timestamp);
    const Surplus surplus = std::uniform_int_distribution<Surplus>(
        surplusRange_.min, surplusRange_.max)(this->rng());
    const Price adjustment = side == Side::Buy ? -surplus : surplus;
    const Price price = boundedPrice(valuation, adjustment);
    this->placeLimitOrder(
        this->singleTradingMarket(), symbol_, side, quantity, price, TimeInForce::Day, valuation);
    scheduleNextWake(timestamp);
}
}
