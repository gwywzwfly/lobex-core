#pragma once

#include "lobex/oracle/oracle.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace lobex::detail {

inline void validateOuParameters(
    double meanReversionRate,
    double diffusionVolatility,
    double observationVariance)
{
    if (!std::isfinite(meanReversionRate) || meanReversionRate < 0.0 ||
        !std::isfinite(diffusionVolatility) || diffusionVolatility < 0.0 ||
        diffusionVolatility > std::sqrt(std::numeric_limits<double>::max()) ||
        !std::isfinite(observationVariance) || observationVariance < 0.0) {
        throw std::invalid_argument("lobex invalid Ornstein-Uhlenbeck fundamental parameters");
    }
}

[[nodiscard]] inline double ouDecay(double meanReversionRate, double elapsed)
{
    return std::exp(-meanReversionRate * elapsed);
}

[[nodiscard]] inline double ouInnovationVariance(double meanReversionRate, double diffusionVolatility, double elapsed)
{
    const auto varianceRate = diffusionVolatility * diffusionVolatility;
    if (meanReversionRate == 0.0) {
        return varianceRate * elapsed;
    }
    return varianceRate * -std::expm1(-2.0 * meanReversionRate * elapsed) / (2.0 * meanReversionRate);
}

[[nodiscard]] inline double megashockInnovationVariance(
    double meanReversionRate,
    double arrivalRate,
    double shockMean,
    double shockVariance)
{
    const auto meanSquareMagnitude = shockVariance + shockMean * shockMean;
    const auto averageSquaredDecay = meanReversionRate == 0.0
        ? 1.0
        : -std::expm1(-2.0 * meanReversionRate) / (2.0 * meanReversionRate);
    return arrivalRate * meanSquareMagnitude * averageSquaredDecay;
}

[[nodiscard]] inline Price roundedPrice(double value)
{
    const auto bounded = std::clamp(
        value,
        0.0,
        static_cast<double>(std::numeric_limits<long long>::max()));
    return static_cast<Price>(std::llround(bounded));
}

[[nodiscard]] inline std::size_t pathIndex(Timestamp timestamp)
{
    if constexpr (sizeof(Timestamp) > sizeof(std::size_t)) {
        if (timestamp > static_cast<Timestamp>(std::numeric_limits<std::size_t>::max())) {
            throw std::length_error("lobex oracle timestamp exceeds addressable path size");
        }
    }
    return static_cast<std::size_t>(timestamp);
}

[[nodiscard]] inline double sampleNormal(double mean, double stddev, std::mt19937_64& rng)
{
    if (stddev == 0.0) {
        return mean;
    }
    std::normal_distribution<double> distribution(mean, stddev);
    return distribution(rng);
}

[[nodiscard]] inline std::mt19937_64 observationRng(std::uint64_t seedValue, AgentId agentId)
{
    std::seed_seq seed{
        static_cast<std::uint32_t>(seedValue),
        static_cast<std::uint32_t>(seedValue >> 32U),
        static_cast<std::uint32_t>(agentId),
        static_cast<std::uint32_t>(agentId >> 32U),
    };
    return std::mt19937_64(seed);
}

template<class OracleType>
std::optional<Price> noisyObservation(
    const OracleType& oracle,
    const Symbol& symbol,
    Timestamp timestamp,
    AgentId agentId,
    std::uint64_t seed,
    double observationVariance,
    std::unordered_map<AgentId, std::mt19937_64>& observationRngs)
{
    const auto truePrice = oracle.fundamentalValue(symbol, timestamp);
    if (!truePrice || observationVariance == 0.0) {
        return truePrice;
    }
    auto found = observationRngs.find(agentId);
    if (found == observationRngs.end()) {
        found = observationRngs.emplace(agentId, observationRng(seed, agentId)).first;
    }
    std::normal_distribution<double> noise(0.0, std::sqrt(observationVariance));
    return roundedPrice(static_cast<double>(*truePrice) + noise(found->second));
}

}
