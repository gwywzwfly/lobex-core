#include "../checked_cash.hpp"
#include "lobex/agents/trading/valuation/private_value_schedule.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <stdexcept>

namespace lobex {
namespace {

using detail::addCash;
using detail::subtractCash;
using detail::multiplyCash;


}

PrivateValueSchedule::PrivateValueSchedule(PrivateValueConfig config)
{
    setConfig(config);
}

void PrivateValueSchedule::setConfig(PrivateValueConfig config)
{
    if (!std::isfinite(config.variance) || config.variance < 0) {
        throw std::invalid_argument("private-value variance must be finite and nonnegative");
    }
    if (config.maxPosition <= 0 || config.maxPosition > std::numeric_limits<Position>::max() / 2 ||
        config.lotSize == 0 || config.lotSize > static_cast<Quantity>(config.maxPosition) ||
        static_cast<Quantity>(config.maxPosition) % config.lotSize != 0) {
        throw std::invalid_argument("private-value radius must contain a positive whole number of lots");
    }
    config_ = config;
    values_.clear();
}

void PrivateValueSchedule::initialize(std::mt19937_64& rng)
{
    if (!config_.enabled || !values_.empty()) return;

    const auto count = static_cast<std::size_t>(config_.maxPosition * 2);
    values_.reserve(count);
    std::normal_distribution<double> distribution(0.0, std::sqrt(config_.variance));
    const auto lotSize = static_cast<std::size_t>(config_.lotSize);
    for (std::size_t index = 0; index < count; index += lotSize) {
        const auto draw = distribution(rng);
        if (!std::isfinite(draw) || draw >= static_cast<double>(std::numeric_limits<Cash>::max()) ||
            draw <= static_cast<double>(std::numeric_limits<Cash>::min())) {
            throw std::overflow_error("private-value draw exceeds cash range");
        }
        const auto marginal = static_cast<Cash>(std::llround(draw));
        values_.insert(values_.end(), lotSize, marginal);
    }
    std::sort(values_.begin(), values_.end(), std::greater<>());
}

const PrivateValueConfig& PrivateValueSchedule::config() const { return config_; }
const std::vector<Cash>& PrivateValueSchedule::values() const { return values_; }

Cash PrivateValueSchedule::valueForTrade(Position position, Side side, Quantity quantity) const
{
    if (!config_.enabled || quantity == 0) return 0;
    if (values_.empty()) throw std::logic_error("private values have not been initialized");
    if (quantity > static_cast<Quantity>(std::numeric_limits<Position>::max()) ||
        (side == Side::Buy && position > std::numeric_limits<Position>::max() - static_cast<Position>(quantity)) ||
        (side == Side::Sell && position < std::numeric_limits<Position>::min() + static_cast<Position>(quantity))) {
        throw std::overflow_error("private-value trade exceeds position range");
    }

    const auto offset = config_.maxPosition;
    Cash value = 0;
    for (Quantity unit = 0; unit < quantity; ++unit) {

        const auto lowerPosition = side == Side::Buy
            ? position + static_cast<Position>(unit)
            : position - static_cast<Position>(unit) - 1;
        const auto marginal = lowerPosition < -offset ? std::max<Cash>(values_.front(), 0)
            : lowerPosition >= offset ? std::min<Cash>(values_.back(), 0)
            : values_[static_cast<std::size_t>(lowerPosition + offset)];
        value = addCash(value, marginal);
    }
    return value;
}

Cash PrivateValueSchedule::valueAtPosition(Position position) const
{
    if (!config_.enabled || position == 0) return 0;
    if (values_.empty()) throw std::logic_error("portfolio private values have not been initialized");

    const auto offset = config_.maxPosition;
    Cash value = 0;
    if (position > 0) {
        for (Position unit = 0; unit < std::min(position, offset); ++unit) {
            value = addCash(value, values_[static_cast<std::size_t>(offset + unit)]);
        }
        if (position > offset) value = addCash(value, multiplyCash(position - offset, std::min<Cash>(values_.back(), 0)));
        return value;
    }
    for (Position index = offset - 1; index >= offset + std::max(position, -offset); --index) {
        value = subtractCash(value, values_[static_cast<std::size_t>(index)]);
    }
    if (position < -offset) value = addCash(value, multiplyCash(position + offset, std::max<Cash>(values_.front(), 0)));
    return value;
}

}
