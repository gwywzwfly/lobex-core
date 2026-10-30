#include "lobex/agents/trading/strategies/value_agent.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>

namespace lobex {

ValueAgent::ValueAgent(AgentId id, std::string name, Symbol symbol, ValueAgentConfig config, Cash startingCash)
    : TradingAgent(id, std::move(name), "ValueAgent", startingCash),
      symbol_(std::move(symbol)), config_(std::move(config))
{
    requireSymbol(symbol_);
    setValuation(std::make_unique<AgentValuation>());
    constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<Cash>::max());
    if (config_.minQuantity == 0 || config_.maxQuantity < config_.minQuantity || config_.maxQuantity > maximum ||
        !std::isfinite(config_.aggressionProbability) || config_.aggressionProbability < 0 ||
        config_.aggressionProbability > 1 || config_.depthSpread == 0 || config_.depthSpread > maximum ||
        startingCash < 0) {
        throw std::invalid_argument("ValueAgent requires positive value/quantity/depth, ordered ranges, probability in [0,1], and nonnegative cash");
    }
    setWakeModel(makeWakeModel(config_.wakeSchedule));
}

void ValueAgent::onSimulationStarting(Timestamp startTime)
{
    (void)singleTradingMarket();
    TradingAgent::onSimulationStarting(startTime);
    quantity_ = std::uniform_int_distribution<Quantity>(config_.minQuantity, config_.maxQuantity)(rng());
    scheduleInitialWake(startTime, 1);
}

void ValueAgent::wake(Timestamp timestamp)
{
    if (timestamp > orchestrator().stopTime() || (lastWakeTime_ && timestamp <= *lastWakeTime_)) return;
    lastWakeTime_ = timestamp;
    scheduleNextWake(timestamp, 1);

    if (state_ != State::Idle) return;
    state_ = State::Canceling;
    cancelAllOrders();
    requestSpreadWhenReady();
}

void ValueAgent::requestSpreadWhenReady()
{
    if (state_ != State::Canceling || pendingOrderCount() != 0 || openOrderCount() != 0) return;
    state_ = State::AwaitingSpread;
    pendingRequestId_ = nextRequestId_++;
    requestTime_ = currentTime();
    if (!requestMarketData(singleTradingMarket(), symbol_, *pendingRequestId_, 1)) {
        pendingRequestId_.reset();
        state_ = State::Idle;
    }
}

void ValueAgent::onOrderEvent(const MarketId& marketId, const OrderEvent&)
{
    if (marketId == singleTradingMarket()) requestSpreadWhenReady();
}

void ValueAgent::onMarketDataReceived(const MarketData& data)
{
    if (state_ != State::AwaitingSpread || !pendingRequestId_ || data.requestId != *pendingRequestId_ ||
        data.marketId != singleTradingMarket() || data.symbol != symbol_ ||
        data.timestamp < requestTime_ || data.timestamp > currentTime() ||
        currentTime() > orchestrator().stopTime()) return;
    pendingRequestId_.reset();
    state_ = State::Idle;
    const auto value = observeFundamentalValue(symbol_, currentTime());
    lastValuation_ = value;
    Side side;
    Price price = value;
    const auto hasBid = !data.bidDepth.empty() && data.bidDepth.front().price > 0 && data.bidDepth.front().quantity > 0;
    const auto hasAsk = !data.askDepth.empty() && data.askDepth.front().price > 0 && data.askDepth.front().quantity > 0;
    if (hasBid && hasAsk) {
        const auto bid = data.bidDepth.front().price, ask = data.askDepth.front().price;
        if (bid > ask) return;
        const auto spread = ask - bid;
        const auto midpoint = bid + spread / 2;
        side = value >= midpoint ? Side::Buy : Side::Sell;
        Price adjustment = 0;
        if (!std::bernoulli_distribution(config_.aggressionProbability)(rng()) && spread != 0) {
            const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<Price>::max());
            const auto unsignedSpread = static_cast<std::uint64_t>(spread);
            if (config_.depthSpread > maximum / unsignedSpread) return;
            const Price range = static_cast<Price>(config_.depthSpread * unsignedSpread);
            adjustment = std::uniform_int_distribution<Price>(0, range - 1)(rng());
        }
        if (side == Side::Buy) {
            if (adjustment >= ask) return;
            price = ask - adjustment;
        } else {
            if (adjustment > std::numeric_limits<Price>::max() - bid) return;
            price = bid + adjustment;
        }
    } else {
        side = std::bernoulli_distribution(0.5)(rng()) ? Side::Buy : Side::Sell;
    }
    if (price <= 0 || quantity_ > static_cast<Quantity>(std::numeric_limits<Price>::max()) ||
        price > std::numeric_limits<Price>::max() / static_cast<Price>(quantity_)) return;

    placeLimitOrder(data.marketId, symbol_, side, quantity_, price, TimeInForce::Day, value);
}

}
