#include "lobex/agents/trading/strategies/momentum_agent.hpp"
#include "lobex/agents/trading/wake_model.hpp"

#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#include <utility>

namespace lobex {

MomentumAgent::MomentumAgent(
    AgentId id, std::string name, Symbol symbol, MomentumAgentConfig config, Cash startingCash)
    : TradingAgent(id, std::move(name), "MomentumAgent", startingCash),
      symbol_(std::move(symbol)), config_(std::move(config))
{
    requireSymbol(symbol_);
    constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<Cash>::max());
    if (config_.minQuantity == 0 || config_.maxQuantity < config_.minQuantity ||
        config_.maxQuantity > maximum || config_.shortWindow == 0 ||
        config_.longWindow <= config_.shortWindow ||
        !std::isfinite(config_.initialWakeMeanDelay) || config_.initialWakeMeanDelay < 0 ||
        config_.initialWakeMeanDelay > static_cast<double>(std::numeric_limits<Timestamp>::max()) ||
        startingCash < 0) {
        throw std::invalid_argument(
            "MomentumAgent requires ordered positive quantities/windows, valid wake timing/feed settings, and nonnegative cash");
    }
    if (config_.wakeInterval != 0) {
        std::unique_ptr<WakeDelayModel> initial = config_.initialWakeMeanDelay == 0
            ? std::unique_ptr<WakeDelayModel>(std::make_unique<FixedWakeDelay>(0))
            : std::unique_ptr<WakeDelayModel>(std::make_unique<ExponentialWakeDelay>(
                config_.initialWakeMeanDelay, WakeRounding::Ceiling));
        setWakeModel(std::make_unique<WakeModel>(std::move(initial),
            std::make_unique<FixedWakeDelay>(config_.wakeInterval)));
    }
}

void MomentumAgent::onSimulationStarting(Timestamp startTime)
{
    marketId_ = singleTradingMarket();
    TradingAgent::onSimulationStarting(startTime);
    quantity_ = std::uniform_int_distribution<Quantity>(config_.minQuantity, config_.maxQuantity)(rng());

    if (!observes(marketId_)) {
        throw std::invalid_argument("MomentumAgent requires its trading venue in subscribedMarkets");
    }
    if (!subscribeMarketData(marketId_, symbol_, 1, 0)) {
        throw std::runtime_error("MomentumAgent could not subscribe to direct market data");
    }

    scheduleInitialWake(startTime);
}

void MomentumAgent::wake(Timestamp timestamp)
{
    if (timestamp > orchestrator().stopTime() || (lastWakeTime_ && timestamp <= *lastWakeTime_)) return;
    lastWakeTime_ = timestamp;
    scheduleNextWake(timestamp);
    if (state_ != State::Idle) return;
    state_ = State::Canceling;
    cancelAllOrders();
    continueDecision();
}

void MomentumAgent::continueDecision()
{
    if (state_ != State::Canceling || pendingOrderCount() != 0 || openOrderCount() != 0) return;
    state_ = State::Idle;
    if (latestMarketData_) evaluate(*latestMarketData_);
}

void MomentumAgent::onOrderEvent(const MarketId& marketId, const OrderEvent&)
{
    if (marketId == marketId_) continueDecision();
}

void MomentumAgent::onMarketDataReceived(const MarketData& data)
{
    if (data.symbol != symbol_ || data.marketId != marketId_ || data.timestamp > currentTime()) return;
    if (latestMarketData_ &&
        (data.timestamp < latestMarketData_->timestamp ||
         (data.timestamp == latestMarketData_->timestamp && data.sourceSequence < latestMarketData_->sourceSequence))) {
        return;
    }
    latestMarketData_ = data;
}

void MomentumAgent::evaluate(const MarketData& data)
{
    const auto bid = !data.bidDepth.empty() ? data.bidDepth.front().price
        : data.hasBestBid ? data.bestBidPrice : Price{};
    const auto ask = !data.askDepth.empty() ? data.askDepth.front().price
        : data.hasBestAsk ? data.bestAskPrice : Price{};
    if (bid == 0 || ask == 0) return;

    const long double midpoint =
        (static_cast<long double>(bid) + static_cast<long double>(ask)) / 2.0L;
    midpoints_.push_back(midpoint);
    ++observationCount_;
    if (midpoints_.size() > config_.longWindow) midpoints_.pop_front();


    if (observationCount_ <= config_.longWindow) return;

    const auto longSum = std::accumulate(midpoints_.begin(), midpoints_.end(), 0.0L);
    longAverage_ = longSum / static_cast<long double>(config_.longWindow);
    const auto shortBegin = midpoints_.end() - static_cast<std::ptrdiff_t>(config_.shortWindow);
    const auto shortSum = std::accumulate(shortBegin, midpoints_.end(), 0.0L);
    shortAverage_ = shortSum / static_cast<long double>(config_.shortWindow);

    const bool buy = *shortAverage_ >= *longAverage_;
    placeLimitOrder(marketId_, symbol_, buy ? Side::Buy : Side::Sell, quantity_, buy ? ask : bid);
}

}
