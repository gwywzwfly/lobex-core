#include "lobex/kernel/latency_model.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>

namespace lobex {

namespace {

void validateCubicLatency(CubicLatency latency)
{
    if (!std::isfinite(latency.jitter) || latency.jitter < 0.0 || latency.jitter > 1.0) {
        throw std::invalid_argument("lobex cubic latency jitter must be in [0, 1]");
    }
    if (!std::isfinite(latency.jitterClip) || latency.jitterClip < 0.0 || latency.jitterClip >= 1.0) {
        throw std::invalid_argument("lobex cubic latency jitterClip must be in [0, 1)");
    }
    if (!std::isfinite(latency.jitterUnit) || latency.jitterUnit <= 0.0) {
        throw std::invalid_argument("lobex cubic latency jitterUnit must be positive");
    }
}

[[nodiscard]] Timestamp cubicSample(CubicLatency latency, std::mt19937_64& rng)
{
    std::uniform_real_distribution<double> sample(latency.jitterClip, 1.0);
    const auto x = sample(rng);
    const auto unit = static_cast<double>(latency.minLatency) / latency.jitterUnit;
    const auto jitter = (latency.jitter / std::pow(x, 3.0)) * unit;
    const auto total = static_cast<double>(latency.minLatency) + jitter;
    if (!std::isfinite(total) || total > static_cast<double>(std::numeric_limits<Timestamp>::max())) {
        throw std::overflow_error("lobex cubic latency sample exceeds timestamp range");
    }
    return static_cast<Timestamp>(std::round(total));
}

[[nodiscard]] std::size_t mixLinkHash(AgentId source, AgentId destination)
{
    auto seed = static_cast<std::size_t>(source);
    seed ^= static_cast<std::size_t>(destination) + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U);
    return seed;
}

}

void LatencyModel::setDefaultNetworkLatency(NetworkLatency)
{
    throw std::logic_error("lobex latency model does not support fixed-jitter default latency mutation");
}

void LatencyModel::setNetworkLatency(AgentId, AgentId, NetworkLatency)
{
    throw std::logic_error("lobex latency model does not support fixed-jitter route latency mutation");
}

bool isExplicitLatency(NetworkLatency latency)
{
    return latency.fixedDelay != 0 || latency.minJitter != 0 || latency.maxJitter != 0;
}

void validateLatency(NetworkLatency latency)
{
    if (latency.minJitter > latency.maxJitter) {
        throw std::invalid_argument("lobex network latency jitter min cannot exceed jitter max");
    }
    if (latency.fixedDelay > std::numeric_limits<Timestamp>::max() - latency.maxJitter) {
        throw std::invalid_argument("lobex network latency fixed delay plus jitter exceeds timestamp range");
    }
}

Timestamp minimumDelay(NetworkLatency latency)
{
    validateLatency(latency);
    return latency.fixedDelay + latency.minJitter;
}

FixedJitterLatencyModel::FixedJitterLatencyModel(NetworkLatency defaultLatency, std::uint64_t seed)
    : defaultLatency_(defaultLatency),
      rng_(seed)
{
    validateLatency(defaultLatency_);
}

std::unique_ptr<LatencyModel> FixedJitterLatencyModel::clone() const
{
    return std::make_unique<FixedJitterLatencyModel>(*this);
}

Timestamp FixedJitterLatencyModel::minimumDelay(AgentId source, AgentId destination) const
{
    const auto latency = networkLatency(source, destination);
    return latency.fixedDelay + latency.minJitter;
}

Timestamp FixedJitterLatencyModel::sampleDelay(AgentId source, AgentId destination)
{
    const auto latency = networkLatency(source, destination);
    if (latency.minJitter == latency.maxJitter) {
        return latency.fixedDelay + latency.minJitter;
    }
    std::uniform_int_distribution<Timestamp> jitter(latency.minJitter, latency.maxJitter);
    return latency.fixedDelay + jitter(rng_);
}

NetworkLatency FixedJitterLatencyModel::networkLatency(AgentId source, AgentId destination) const
{
    const auto found = routeLatencies_.find(Link{.source = source, .destination = destination});
    return found == routeLatencies_.end() ? defaultLatency_ : found->second;
}

NetworkLatency FixedJitterLatencyModel::defaultNetworkLatency() const
{
    return defaultLatency_;
}

void FixedJitterLatencyModel::setDefaultNetworkLatency(NetworkLatency latency)
{
    validateLatency(latency);
    defaultLatency_ = latency;
}

void FixedJitterLatencyModel::setNetworkLatency(AgentId source, AgentId destination, NetworkLatency latency)
{
    validateLatency(latency);
    routeLatencies_[Link{.source = source, .destination = destination}] = latency;
}

bool FixedJitterLatencyModel::Link::operator==(const Link& other) const
{
    return source == other.source && destination == other.destination;
}

std::size_t FixedJitterLatencyModel::LinkHash::operator()(const Link& link) const
{
    return mixLinkHash(link.source, link.destination);
}

CubicLatencyModel::CubicLatencyModel(CubicLatency defaultLatency, std::uint64_t seed)
    : defaultLatency_(defaultLatency),
      rng_(seed)
{
    validateCubicLatency(defaultLatency_);
}

std::unique_ptr<LatencyModel> CubicLatencyModel::clone() const
{
    return std::make_unique<CubicLatencyModel>(*this);
}

Timestamp CubicLatencyModel::minimumDelay(AgentId source, AgentId destination) const
{
    return latency(source, destination).minLatency;
}

Timestamp CubicLatencyModel::sampleDelay(AgentId source, AgentId destination)
{
    return cubicSample(latency(source, destination), rng_);
}

NetworkLatency CubicLatencyModel::networkLatency(AgentId source, AgentId destination) const
{
    return NetworkLatency{.fixedDelay = latency(source, destination).minLatency};
}

NetworkLatency CubicLatencyModel::defaultNetworkLatency() const
{
    return NetworkLatency{.fixedDelay = defaultLatency_.minLatency};
}

void CubicLatencyModel::setDefaultCubicLatency(CubicLatency latency)
{
    validateCubicLatency(latency);
    defaultLatency_ = latency;
}

void CubicLatencyModel::setCubicLatency(AgentId source, AgentId destination, CubicLatency latency)
{
    validateCubicLatency(latency);
    routeLatencies_[Link{.source = source, .destination = destination}] = latency;
}

CubicLatency CubicLatencyModel::latency(AgentId source, AgentId destination) const
{
    const auto found = routeLatencies_.find(Link{.source = source, .destination = destination});
    return found == routeLatencies_.end() ? defaultLatency_ : found->second;
}

bool CubicLatencyModel::Link::operator==(const Link& other) const
{
    return source == other.source && destination == other.destination;
}

std::size_t CubicLatencyModel::LinkHash::operator()(const Link& link) const
{
    return mixLinkHash(link.source, link.destination);
}

}
