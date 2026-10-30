#include "lobex/oracle/stochastic_fundamental_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace lobex {

StochasticFundamentalOracle::StochasticFundamentalOracle(Symbol symbol, StochasticFundamentalOracleConfig config)
    : symbol_(std::move(symbol)),
      config_(config),
      fundamentalRng_(config.seed)
{
    if (config.initialPrice < 0 || config.meanPrice < 0 ||
        !std::isfinite(config.reversionRate) || config.reversionRate < 0.0 || config.reversionRate > 1.0 ||
        !std::isfinite(config.shockVariance) || config.shockVariance < 0.0 ||
        !std::isfinite(config.observationVariance) || config.observationVariance < 0.0 ||
        !std::isfinite(config.shockProbability) || config.shockProbability < 0.0 || config.shockProbability > 1.0) {
        throw std::invalid_argument("lobex invalid stochastic fundamental parameters");
    }
    fundamentalPath_.push_back(static_cast<double>(config_.initialPrice));
    reportFundamental(symbol_, 0, config_.initialPrice);
}

std::optional<MeanRevertingFundamentalModel> StochasticFundamentalOracle::meanRevertingModel(const Symbol& symbol) const
{

    if (symbol != symbol_ || config_.shockProbability != 1.0) {
        return std::nullopt;
    }
    return MeanRevertingFundamentalModel{
        .mean = static_cast<double>(config_.meanPrice),
        .reversionRate = config_.reversionRate,
        .shockVariance = config_.shockVariance,
        .observationVariance = config_.observationVariance,
        .initialMean = static_cast<double>(config_.initialPrice),
    };
}

std::optional<Price> StochasticFundamentalOracle::fundamentalValue(const Symbol& symbol, Timestamp timestamp) const
{
    if (symbol != symbol_) {
        return std::nullopt;
    }
    computeFundamentalTo(timestamp);
    return static_cast<Price>(std::llround(fundamentalPath_[static_cast<std::size_t>(timestamp)]));
}

std::optional<Price> StochasticFundamentalOracle::observedPrice(
    const Symbol& symbol,
    Timestamp timestamp,
    AgentId agentId,
    std::mt19937_64& rng) const
{
    (void)rng;
    const auto truePrice = fundamentalValue(symbol, timestamp);
    if (!truePrice) {
        return truePrice;
    }

    if (config_.observationVariance == 0.0) {
        return truePrice;
    }

    auto found = observationRngs_.find(agentId);
    if (found == observationRngs_.end()) {
        found = observationRngs_.emplace(agentId, makeObservationRng(agentId)).first;
    }
    std::normal_distribution<double> noise(0.0, std::sqrt(config_.observationVariance));
    const auto observed = std::max(0.0, static_cast<double>(*truePrice) + noise(found->second));
    return static_cast<Price>(std::llround(observed));
}

void StochasticFundamentalOracle::computeFundamentalTo(Timestamp timestamp) const
{
    const auto target = static_cast<std::size_t>(timestamp);
    if (fundamentalPath_.size() > target) {
        return;
    }

    const auto probability = config_.shockProbability;
    std::bernoulli_distribution shockArrives(probability);
    const auto stddev = std::sqrt(config_.shockVariance);
    for (std::size_t step = fundamentalPath_.size(); step <= target; ++step) {
        const auto previous = fundamentalPath_.back();
        if (probability < 1.0 && !shockArrives(fundamentalRng_)) {
            fundamentalPath_.push_back(previous);
            reportFundamental(symbol_, step, static_cast<Price>(std::llround(previous)));
            continue;
        }

        const auto expected = config_.reversionRate * static_cast<double>(config_.meanPrice) + (1.0 - config_.reversionRate) * previous;
        std::normal_distribution<double> nextValue(expected, stddev);
        fundamentalPath_.push_back(std::max(0.0, nextValue(fundamentalRng_)));
        reportFundamental(symbol_, step, static_cast<Price>(std::llround(fundamentalPath_.back())));
    }
}

std::mt19937_64 StochasticFundamentalOracle::makeObservationRng(AgentId agentId) const
{
    std::seed_seq seed{
        static_cast<std::uint32_t>(config_.seed),
        static_cast<std::uint32_t>(config_.seed >> 32U),
        static_cast<std::uint32_t>(agentId),
        static_cast<std::uint32_t>(agentId >> 32U),
    };
    return std::mt19937_64(seed);
}

}
