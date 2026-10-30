#include "lobex/oracle/oracle.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace lobex {

void Oracle::attachRecording(const void* owner, RecordingCallback callback)
{
    if (!owner || !callback || recordingOwner_) {
        throw std::logic_error("lobex oracle recording requires a unique live simulation owner");
    }
    recordingOwner_ = owner;
    recordingCallback_ = std::move(callback);
    try {
        for (const auto& [_, value] : latestFundamentals_) recordingCallback_(value);
    } catch (...) {
        detachRecording(owner);
        throw;
    }
}

void Oracle::detachRecording(const void* owner) noexcept
{
    if (recordingOwner_ != owner) return;
    recordingCallback_ = {};
    recordingOwner_ = nullptr;
}

std::optional<FundamentalRecord> Oracle::latestFundamental(const Symbol& symbol) const
{
    const auto found = latestFundamentals_.find(symbol);
    return found == latestFundamentals_.end() ? std::nullopt : std::optional{found->second};
}

void Oracle::reportFundamental(const Symbol& symbol, Timestamp timestamp, Price value) const
{
    const auto previous = latestFundamentals_.find(symbol);
    if (previous != latestFundamentals_.end() && timestamp <= previous->second.timestamp) return;
    const FundamentalRecord record{symbol, timestamp, value};
    latestFundamentals_.insert_or_assign(symbol, record);
    if (recordingCallback_) recordingCallback_(record);
}

std::optional<MeanRevertingFundamentalModel> Oracle::meanRevertingModel(const Symbol& symbol) const
{
    (void)symbol;
    return std::nullopt;
}

std::optional<Price> Oracle::observedPrice(
    const Symbol& symbol,
    Timestamp timestamp,
    AgentId agentId,
    std::mt19937_64& rng) const
{
    (void)agentId;
    const auto truePrice = fundamentalValue(symbol, timestamp);
    if (!truePrice) {
        return std::nullopt;
    }
    std::normal_distribution<double> noise(0.0, 1.0);
    const auto observed = std::max(0.0, static_cast<double>(*truePrice) + noise(rng));
    return static_cast<Price>(std::llround(observed));
}

}
