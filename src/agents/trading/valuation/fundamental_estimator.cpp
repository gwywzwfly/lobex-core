#include "lobex/agents/trading/valuation/fundamental_estimator.hpp"

#include <cmath>
#include <stdexcept>

namespace lobex {

MeanRevertingFundamentalEstimator::MeanRevertingFundamentalEstimator(MeanRevertingFundamentalModel model)
    : model_(model),
      posterior_{model.initialTime, model.initialMean, model.initialVariance}
{
    if (!std::isfinite(model.mean) || !std::isfinite(model.initialMean) ||
        !std::isfinite(model.reversionRate) || model.reversionRate < 0.0 || model.reversionRate > 1.0 ||
        !std::isfinite(model.shockVariance) || model.shockVariance < 0.0 ||
        !std::isfinite(model.observationVariance) || model.observationVariance < 0.0 ||
        !std::isfinite(model.initialVariance) || model.initialVariance < 0.0) {
        throw std::invalid_argument("lobex invalid mean-reverting estimator parameters");
    }
}

FundamentalEstimate MeanRevertingFundamentalEstimator::posterior() const
{
    return posterior_;
}

FundamentalEstimate MeanRevertingFundamentalEstimator::forecast(Timestamp timestamp) const
{
    if (timestamp < posterior_.timestamp) {
        throw std::invalid_argument("lobex fundamental estimator cannot forecast backwards");
    }
    const auto elapsed = timestamp - posterior_.timestamp;
    if (elapsed == 0) {
        return posterior_;
    }

    double decay;
    double shockWeight;
    if (model_.reversionRate == 0.0) {
        decay = 1.0;
        shockWeight = static_cast<double>(elapsed);
    } else if (model_.reversionRate == 1.0) {
        decay = 0.0;
        shockWeight = 1.0;
    } else {

        const auto logDecay = std::log1p(-model_.reversionRate) * static_cast<double>(elapsed);
        decay = std::exp(logDecay);
        shockWeight = -std::expm1(2.0 * logDecay) /
            (model_.reversionRate * (2.0 - model_.reversionRate));
    }
    const FundamentalEstimate estimate{
        timestamp,
        decay * posterior_.mean + (1.0 - decay) * model_.mean,
        decay * decay * posterior_.variance + shockWeight * model_.shockVariance,
    };
    if (!std::isfinite(estimate.mean) || !std::isfinite(estimate.variance)) {
        throw std::overflow_error("lobex fundamental forecast overflow");
    }
    return estimate;
}

void MeanRevertingFundamentalEstimator::observe(Timestamp timestamp, double observation)
{
    if (!std::isfinite(observation)) {
        throw std::invalid_argument("lobex fundamental observation must be finite");
    }
    const auto prior = forecast(timestamp);
    const auto noise = model_.observationVariance;
    if (noise == 0.0) {
        posterior_ = {timestamp, observation, 0.0};
        return;
    }
    const auto gain = prior.variance == 0.0 ? 0.0 : 1.0 / (1.0 + noise / prior.variance);

    posterior_ = {timestamp, (1.0 - gain) * prior.mean + gain * observation, noise * gain};
}

}
