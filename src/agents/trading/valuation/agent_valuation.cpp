#include "lobex/agents/trading/valuation/agent_valuation.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace lobex {

void AgentValuation::setFundamentalEstimator(const Symbol& symbol,
    std::unique_ptr<FundamentalEstimator> estimator, FundamentalForecastPolicy forecastPolicy)
{
    const auto mode = forecastPolicy.mode;
    const auto validMode = mode == FundamentalForecastMode::Current ||
        mode == FundamentalForecastMode::Rolling || mode == FundamentalForecastMode::Terminal;
    const auto validHorizon = mode == FundamentalForecastMode::Rolling
        ? forecastPolicy.horizon > 0 : forecastPolicy.horizon == 0;
    if (symbol.empty() || !estimator || !validMode || !validHorizon) {
        throw std::invalid_argument("lobex fundamental estimator requires a symbol, estimator and valid forecast policy");
    }
    fundamentalEstimators_.insert_or_assign(symbol, EstimatorState{std::move(estimator), forecastPolicy});
}

const FundamentalEstimator* AgentValuation::fundamentalEstimator(const Symbol& symbol) const
{
    const auto found = fundamentalEstimators_.find(symbol);
    return found == fundamentalEstimators_.end() ? nullptr : found->second.estimator.get();
}

std::optional<FundamentalForecastPolicy> AgentValuation::fundamentalForecastPolicy(const Symbol& symbol) const
{
    const auto found = fundamentalEstimators_.find(symbol);
    return found == fundamentalEstimators_.end() ? std::nullopt
        : std::optional<FundamentalForecastPolicy>{found->second.forecastPolicy};
}

Timestamp AgentValuation::forecastTarget(const EstimatorState& state, Timestamp timestamp, Timestamp sessionEnd)
{
    switch (state.forecastPolicy.mode) {
    case FundamentalForecastMode::Current: return timestamp;
    case FundamentalForecastMode::Rolling:
        if (state.forecastPolicy.horizon > std::numeric_limits<Timestamp>::max() - timestamp) {
            throw std::overflow_error("lobex rolling fundamental forecast exceeds timestamp range");
        }
        return timestamp + state.forecastPolicy.horizon;
    case FundamentalForecastMode::Terminal:
        if (sessionEnd == std::numeric_limits<Timestamp>::max()) {
            throw std::runtime_error("lobex terminal fundamental forecast requires a finite session stop time");
        }
        return std::max(timestamp, sessionEnd);
    }
    throw std::logic_error("lobex unknown fundamental forecast mode");
}

Price AgentValuation::observeFundamentalValue(
    const Symbol& symbol, Timestamp timestamp, Price observation, Timestamp sessionEnd)
{
    const auto found = fundamentalEstimators_.find(symbol);
    if (found == fundamentalEstimators_.end()) return observation;
    auto& state = found->second;
    state.estimator->observe(timestamp, static_cast<double>(observation));
    const auto forecast = state.estimator->forecast(forecastTarget(state, timestamp, sessionEnd));
    state.lastEstimates = std::pair{state.estimator->posterior(), forecast};
    const auto estimate = forecast.mean;
    if (!std::isfinite(estimate) || estimate >= static_cast<double>(std::numeric_limits<Cash>::max())) {
        throw std::overflow_error("lobex fundamental estimate is outside the supported price range");
    }
    return static_cast<Price>(std::llround(std::max(1.0, estimate)));
}

void AgentValuation::setPrivateValueConfig(PrivateValueConfig config)
{
    if (privateValueSchedule_) privateValueSchedule_->setConfig(config);
    else privateValueSchedule_.emplace(config);
}

std::optional<std::pair<FundamentalEstimate, FundamentalEstimate>> AgentValuation::lastEstimates(const Symbol& symbol) const
{
    const auto found = fundamentalEstimators_.find(symbol);
    return found == fundamentalEstimators_.end() ? std::nullopt : found->second.lastEstimates;
}

const PrivateValueConfig& AgentValuation::privateValueConfig() const
{
    static const PrivateValueConfig disabled{};
    return privateValueSchedule_ ? privateValueSchedule_->config() : disabled;
}

const std::vector<Cash>& AgentValuation::privateValues() const
{
    static const std::vector<Cash> empty;
    return privateValueSchedule_ ? privateValueSchedule_->values() : empty;
}

const PrivateValueSchedule* AgentValuation::privateValueSchedule() const
{
    return privateValueSchedule_ ? &*privateValueSchedule_ : nullptr;
}

void AgentValuation::initialize(std::mt19937_64& rng)
{
    if (privateValueSchedule_) privateValueSchedule_->initialize(rng);
}

Cash AgentValuation::privateValueForTrade(Position inventory, Side side, Quantity quantity) const
{
    return privateValueSchedule_ ? privateValueSchedule_->valueForTrade(inventory, side, quantity) : 0;
}

Cash AgentValuation::privateValueAtPosition(Position inventory) const
{
    return privateValueSchedule_ ? privateValueSchedule_->valueAtPosition(inventory) : 0;
}

Price AgentValuation::reservationValue(Price fundamentalBelief, Position inventory, Side side, Quantity quantity) const
{

    if (!privateValueSchedule_) return fundamentalBelief;
    const auto privateValue = privateValueForTrade(inventory, side, quantity);
    const auto unitPrivateValue = quantity == 0 ? 0.0
        : static_cast<double>(privateValue) / static_cast<double>(quantity);
    return static_cast<Price>(std::max<Cash>(1,
        std::llround(static_cast<double>(fundamentalBelief) + unitPrivateValue)));
}

}
