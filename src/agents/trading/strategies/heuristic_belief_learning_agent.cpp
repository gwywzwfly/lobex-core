#include "lobex/agents/trading/strategies/heuristic_belief_learning_agent.hpp"

#include "hbl_spline_pricing.hpp"
#include "price_utils.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>

namespace lobex {

namespace {

Price sampleHblFallbackPrice(
    Side side, Price valuation, HblFallbackSurplusRangeConfig range, std::mt19937_64& rng)
{
    const Surplus surplus = std::uniform_int_distribution<Surplus>(
        range.alphaMin, range.alphaMax)(rng);
    return boundedPrice(valuation, side == Side::Buy ? -surplus : surplus);
}

}

HeuristicBeliefLearningAgent::HeuristicBeliefLearningAgent(
    AgentId id,
    std::string name,
    Symbol symbol,
    std::unique_ptr<AgentValuation> agentValuation,
    Quantity quantity,
    std::size_t historyLength,
    Position inventoryLimit,
    WakeScheduleConfig wakeSchedule,
    HblFallbackSurplusRangeConfig surplusRange,
    HblBeliefWeighting beliefWeighting)
    : TradingAgent(id, std::move(name), "HeuristicBeliefLearningAgent"),
      symbol_(std::move(symbol)),
      quantity_(quantity),
      historyLength_(historyLength),
      inventoryLimit_(inventoryLimit),
      surplusRange_(surplusRange),
      beliefWeighting_(beliefWeighting)
{
    requireSymbol(symbol_);
    setWakeModel(makeWakeModel(wakeSchedule));
    if (!agentValuation) {
        throw std::invalid_argument("HeuristicBeliefLearningAgent requires an AgentValuation");
    }
    if (surplusRange_.alphaMax < surplusRange_.alphaMin) {
        throw std::invalid_argument("surplus bounds must be ordered");
    }
    if (surplusRange_.alphaMin == std::numeric_limits<Surplus>::min()) {
        throw std::invalid_argument("HBL surplus range minimum is unsupported");
    }

    setRandomStreamNamespace(agentValuation->privateValueSchedule()
        ? "HeuristicBeliefLearningAgent" : "FundamentalHeuristicBeliefLearningAgent");
    setValuation(std::move(agentValuation));
    rejectionGracePeriod_ = std::max(1.0, wakeSchedule.model == WakeModelType::ExponentialDelay
        ? wakeSchedule.meanDelay
        : 0.5 * static_cast<double>(wakeSchedule.minDelay) +
            0.5 * static_cast<double>(wakeSchedule.maxDelay));
}

void HeuristicBeliefLearningAgent::onSimulationStarting(Timestamp startTime)
{
    TradingAgent::onSimulationStarting(startTime);
    for (const auto& market : this->subscribedMarkets()) {
        this->subscribeMarketDataFeed(market,
            symbol_,
            MarketDataFeedType::OrderHistory,
            1,
            false);
    }
    scheduleInitialWake(startTime);
}

void HeuristicBeliefLearningAgent::wake(Timestamp timestamp)
{
    this->cancelAllOrders();
    const auto marketId = this->singleTradingMarket();
    const auto requestId = nextRequestId_++;
    if (this->requestMarketData(marketId, symbol_, requestId)) {
        pendingRequestId_ = requestId;
        pendingMarketId_ = marketId;
    }
    scheduleNextWake(timestamp);
}

void HeuristicBeliefLearningAgent::onOrderHistory(const OrderHistoryMessage& message)
{
    if (historyLength_ == 0 ||
        message.header.symbol != symbol_) return;
    auto& history = histories_.try_emplace(message.header.marketId, historyLength_).first->second;
    std::visit([&](const auto& event) {
        using T = std::decay_t<decltype(event)>;
        if constexpr (std::is_same_v<T, OrderAccepted>) history.accept(event);
        else if constexpr (std::is_same_v<T, Trade>) history.trade(event);
        else if constexpr (std::is_same_v<T, OrderCanceled>) history.cancel(event);
    }, message.event);
}

void HeuristicBeliefLearningAgent::onMarketDataReceived(const MarketData& data)
{
    if (data.symbol != symbol_ ||
        data.marketId != pendingMarketId_ ||
        !pendingRequestId_ || data.requestId != *pendingRequestId_) {
        return;
    }
    pendingRequestId_.reset();
    const auto side = chooseSide(data.symbol);
    const auto value = this->observedEconomicUnitValue(data.symbol, side, quantity_, this->currentTime());
    const auto& history = histories_.try_emplace(data.marketId, historyLength_).first->second;
    const auto price = !history.lowerBound() || !data.hasBestBid || !data.hasBestAsk
        ? std::optional<Price>{sampleHblFallbackPrice(side, value, surplusRange_, this->rng())}
        : orderHistoryPrice(side, value, data);
    if (price) {
        this->placeLimitOrder(
            data.marketId, data.symbol, side, quantity_, *price, TimeInForce::Day, value);
    }
}

Side HeuristicBeliefLearningAgent::chooseSide(const Symbol& symbol)
{
    const auto inventory = this->holdings(symbol);
    if (inventory >= inventoryLimit_) {
        return Side::Sell;
    }
    if (inventory <= -inventoryLimit_) {
        return Side::Buy;
    }
    return std::uniform_int_distribution<int>(0, 1)(this->rng()) == 0 ? Side::Buy : Side::Sell;
}

std::optional<Price> HeuristicBeliefLearningAgent::surplusUnitValue(
    const Symbol& symbol, Side side, Quantity quantity, Price limitPrice, Timestamp timestamp) const
{
    (void)limitPrice;
    return this->economicSurplusUnitValue(symbol, side, quantity, timestamp);
}

std::optional<Price> HeuristicBeliefLearningAgent::orderHistoryPrice(
    Side side, Price valuation, const MarketData& data)
{
    auto& history = histories_.at(data.marketId);
    return detail::bestGuHblPrice(
        side,
        valuation,
        history.aggregatedEvidence(this->currentTime(), rejectionGracePeriod_, beliefWeighting_),
        data.bestBidPrice,
        data.bestAskPrice);
}


}
