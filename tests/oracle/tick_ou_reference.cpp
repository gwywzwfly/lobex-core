#include "tick_ou_reference.hpp"
#include "tick_ou_reference_utils.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace lobex {

using detail::validateOuParameters;
using detail::ouDecay;
using detail::ouInnovationVariance;
using detail::roundedPrice;
using detail::pathIndex;
using detail::sampleNormal;
using detail::noisyObservation;
using detail::megashockInnovationVariance;

TickOuReference::TickOuReference(
    Symbol symbol,
    OrnsteinUhlenbeckProcessConfig config)
    : symbol_(std::move(symbol)),
      config_(config),
      fundamentalRng_(config.seed)
{
    validateOuParameters(config.meanReversionRate,
        config.diffusionVolatility, config.observationVariance);
    if (!std::isfinite(config.megashockArrivalRate) || config.megashockArrivalRate < 0.0 ||
        !std::isfinite(config.megashockMean) || config.megashockMean < 0.0 ||
        !std::isfinite(config.megashockVariance) || config.megashockVariance < 0.0) {
        throw std::invalid_argument("lobex invalid OU megashock parameters");
    }
    fundamentalPath_.push_back(static_cast<double>(config_.initialPrice));
}

std::optional<Price> TickOuReference::fundamentalValue(
    const Symbol& symbol,
    Timestamp timestamp) const
{
    if (symbol != symbol_) {
        return std::nullopt;
    }
    computeFundamentalTo(timestamp);
    return roundedPrice(fundamentalPath_[pathIndex(timestamp)]);
}

std::optional<MeanRevertingFundamentalModel> TickOuReference::meanRevertingModel(
    const Symbol& symbol) const
{
    if (symbol != symbol_) {
        return std::nullopt;
    }
    const auto decay = ouDecay(config_.meanReversionRate, 1.0);
    return MeanRevertingFundamentalModel{
        .mean = static_cast<double>(config_.meanPrice),
        .reversionRate = 1.0 - decay,
        .shockVariance = ouInnovationVariance(
            config_.meanReversionRate, config_.diffusionVolatility, 1.0) +
            megashockInnovationVariance(
                config_.meanReversionRate,
                config_.megashockArrivalRate,
                config_.megashockMean,
                config_.megashockVariance),
        .observationVariance = config_.observationVariance,
        .initialMean = static_cast<double>(config_.initialPrice),
    };
}

std::optional<Price> TickOuReference::observedPrice(
    const Symbol& symbol,
    Timestamp timestamp,
    AgentId agentId,
    std::mt19937_64& rng) const
{
    (void)rng;
    return noisyObservation(*this, symbol, timestamp, agentId, config_.seed,
        config_.observationVariance, observationRngs_);
}

void TickOuReference::computeFundamentalTo(Timestamp timestamp) const
{
    const auto target = pathIndex(timestamp);
    const auto mean = static_cast<double>(config_.meanPrice);
    const auto transitionVariance = ouInnovationVariance(
        config_.meanReversionRate, config_.diffusionVolatility, 1.0);
    const auto transitionStddev = std::sqrt(transitionVariance);
    std::uniform_real_distribution<double> shockTime(0.0, 1.0);
    std::bernoulli_distribution shockSign(0.5);

    while (fundamentalPath_.size() <= target) {
        const auto previous = fundamentalPath_.back();
        const auto decay = ouDecay(config_.meanReversionRate, 1.0);
        const auto expected = mean + (previous - mean) * decay;
        auto next = sampleNormal(expected, transitionStddev, fundamentalRng_);

        std::uint64_t arrivals{};
        if (config_.megashockArrivalRate > 0.0) {
            std::poisson_distribution<std::uint64_t> shockCount(config_.megashockArrivalRate);
            arrivals = shockCount(fundamentalRng_);
        }
        megashockCount_ += arrivals;
        for (std::uint64_t index = 0; index < arrivals; ++index) {
            const auto arrival = shockTime(fundamentalRng_);
            const auto magnitude = sampleNormal(
                config_.megashockMean, std::sqrt(config_.megashockVariance), fundamentalRng_);
            const auto signedMagnitude = shockSign(fundamentalRng_) ? magnitude : -magnitude;
            next += signedMagnitude * ouDecay(config_.meanReversionRate, 1.0 - arrival);
        }
        fundamentalPath_.push_back(std::max(0.0, next));
    }
}

}
