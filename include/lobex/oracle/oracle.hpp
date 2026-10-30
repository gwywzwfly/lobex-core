#pragma once

#include "lobex/core/types.hpp"
#include "lobex/core/fundamental_model.hpp"
#include "lobex/kernel/simulation_data_sink.hpp"

#include <optional>
#include <random>
#include <functional>
#include <unordered_map>

namespace lobex {

class Oracle {
public:
    virtual ~Oracle() = default;

    [[nodiscard]] virtual bool supportsSymbol(const Symbol& symbol) const noexcept = 0;
    [[nodiscard]] virtual std::optional<Price> fundamentalValue(const Symbol& symbol, Timestamp timestamp) const = 0;


    [[nodiscard]] virtual bool supportsHistoricalQueries() const noexcept { return true; }

    [[nodiscard]] virtual std::optional<MeanRevertingFundamentalModel> meanRevertingModel(const Symbol& symbol) const;

    using RecordingCallback = std::function<void(const FundamentalRecord&)>;

    void attachRecording(const void* owner, RecordingCallback callback);
    void detachRecording(const void* owner) noexcept;
    [[nodiscard]] std::optional<FundamentalRecord> latestFundamental(const Symbol& symbol) const;

    [[nodiscard]] virtual std::optional<Price> observedPrice(
        const Symbol& symbol,
        Timestamp timestamp,
        AgentId agentId,
        std::mt19937_64& rng) const;

protected:

    void reportFundamental(const Symbol& symbol, Timestamp timestamp, Price value) const;

private:
    mutable std::unordered_map<Symbol, FundamentalRecord> latestFundamentals_;
    const void* recordingOwner_{};
    RecordingCallback recordingCallback_;
};

}
