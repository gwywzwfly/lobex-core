#include "lobex/agents/trading/wake_model.hpp"

#include <cmath>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace lobex {

UniformWakeDelay::UniformWakeDelay(Timestamp minDelay, Timestamp maxDelay)
    : minDelay_(minDelay), maxDelay_(maxDelay)
{
    if (maxDelay < minDelay) throw std::invalid_argument("uniform wake bounds must be ordered");
}

Timestamp UniformWakeDelay::sample(const WakeContext&, std::mt19937_64& rng)
{
    return std::uniform_int_distribution<Timestamp>(minDelay_, maxDelay_)(rng);
}

ExponentialWakeDelay::ExponentialWakeDelay(double meanDelay, WakeRounding rounding,
    Timestamp minDelay, Timestamp maxDelay)
    : meanDelay_(meanDelay), rounding_(rounding), minDelay_(minDelay), maxDelay_(maxDelay)
{
    if (!std::isfinite(meanDelay) || meanDelay <= 0 || !std::isfinite(1.0 / meanDelay) ||
        (maxDelay != 0 && minDelay > maxDelay) ||
        (rounding != WakeRounding::Nearest && rounding != WakeRounding::Ceiling)) {
        throw std::invalid_argument("exponential wakes require a finite positive mean and ordered bounds");
    }
}

Timestamp ExponentialWakeDelay::sample(const WakeContext&, std::mt19937_64& rng)
{
    const auto draw = std::exponential_distribution<double>(1.0 / meanDelay_)(rng);
    const auto rounded = rounding_ == WakeRounding::Ceiling ? std::ceil(draw) : std::round(draw);
    auto result = !std::isfinite(rounded) || rounded >= static_cast<double>(std::numeric_limits<Timestamp>::max())
        ? std::numeric_limits<Timestamp>::max()
        : static_cast<Timestamp>(std::max(1.0, rounded));
    if (maxDelay_ != 0) result = std::min(result, maxDelay_);
    return std::max(result, minDelay_);
}

Timestamp UQuadraticWakeDelay::sample(const WakeContext& context, std::mt19937_64& rng)
{
    if (context.startTime > context.stopTime || context.currentTime < context.startTime ||
        context.currentTime > context.stopTime) {
        throw std::invalid_argument("U-quadratic activation requires valid session bounds");
    }
    const auto u = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
    const auto fraction = std::clamp(0.5 + std::cbrt(0.25 * u - 0.125), 0.0, 1.0);
    const auto length = context.stopTime - context.startTime;
    const auto offset = static_cast<long double>(fraction) * static_cast<long double>(length);
    const auto activation = context.startTime + (offset >= static_cast<long double>(length)
        ? length : static_cast<Timestamp>(offset));
    return activation > context.currentTime ? activation - context.currentTime : 0;
}

WakeModel::WakeModel(std::unique_ptr<WakeDelayModel> initial, std::unique_ptr<WakeDelayModel> recurring)
    : initial_(std::move(initial)), recurring_(std::move(recurring))
{
    if (recurring_ && !recurring_->supportsRecurring()) {
        throw std::invalid_argument("wake policy is initial-only or always returns zero; cannot recur");
    }
}

std::optional<Timestamp> WakeModel::initialDelay(const WakeContext& context, std::mt19937_64& rng)
{
    return initial_ ? std::optional<Timestamp>(initial_->sample(context, rng)) : std::nullopt;
}

std::optional<Timestamp> WakeModel::recurringDelay(const WakeContext& context, std::mt19937_64& rng)
{
    return recurring_ ? std::optional<Timestamp>(recurring_->sample(context, rng)) : std::nullopt;
}

std::unique_ptr<WakeModel> makeWakeModel(const WakeScheduleConfig& config)
{
    const bool uniform = config.model == WakeModelType::UniformDelay;
    const bool exponential = config.model == WakeModelType::ExponentialDelay;
    if ((!uniform && !exponential) || !std::isfinite(config.meanDelay) || config.meanDelay < 0 ||
        (exponential && (config.meanDelay == 0 || !std::isfinite(1.0 / config.meanDelay))) ||
        ((uniform || config.maxDelay != 0) && config.minDelay > config.maxDelay) ||
        config.initialMinDelay > config.initialMaxDelay) {
        throw std::invalid_argument("wake schedule requires a valid model, finite mean and ordered bounds");
    }
    if (uniform && config.maxDelay == 0) return nullptr;
    const auto recurring = [&]() -> std::unique_ptr<WakeDelayModel> {
        if (config.model == WakeModelType::ExponentialDelay) {
            return std::make_unique<ExponentialWakeDelay>(config.meanDelay, WakeRounding::Nearest,
                config.minDelay, config.maxDelay);
        }
        return std::make_unique<UniformWakeDelay>(config.minDelay, config.maxDelay);
    };
    auto initial = (config.initialMinDelay != 0 || config.initialMaxDelay != 0)
        ? std::unique_ptr<WakeDelayModel>(std::make_unique<UniformWakeDelay>(config.initialMinDelay, config.initialMaxDelay))
        : recurring();
    return std::make_unique<WakeModel>(std::move(initial), recurring());
}

std::optional<Timestamp> wakeTimeAfter(Timestamp timestamp, Timestamp delay, Timestamp stopTime)
{
    if (timestamp > stopTime || delay > stopTime - timestamp) return std::nullopt;
    return timestamp + delay;
}

}
