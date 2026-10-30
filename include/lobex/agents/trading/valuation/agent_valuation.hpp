#pragma once

#include "lobex/agents/trading/valuation/fundamental_estimator.hpp"
#include "lobex/agents/trading/valuation/private_value_schedule.hpp"

#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace lobex {

enum class FundamentalForecastMode { Current, Rolling, Terminal };

struct FundamentalForecastPolicy {
    FundamentalForecastMode mode{FundamentalForecastMode::Current};
    Timestamp horizon{};

    [[nodiscard]] static constexpr FundamentalForecastPolicy current() { return {}; }
    [[nodiscard]] static constexpr FundamentalForecastPolicy rolling(Timestamp horizon)
    { return {FundamentalForecastMode::Rolling, horizon}; }
    [[nodiscard]] static constexpr FundamentalForecastPolicy terminal()
    { return {FundamentalForecastMode::Terminal, 0}; }
    [[nodiscard]] constexpr bool operator==(const FundamentalForecastPolicy&) const = default;
};



class AgentValuation {
public:
    void setFundamentalEstimator(const Symbol& symbol, std::unique_ptr<FundamentalEstimator> estimator,
        FundamentalForecastPolicy forecastPolicy);
    [[nodiscard]] const FundamentalEstimator* fundamentalEstimator(const Symbol& symbol) const;
    [[nodiscard]] std::optional<FundamentalForecastPolicy> fundamentalForecastPolicy(const Symbol& symbol) const;
    [[nodiscard]] std::optional<std::pair<FundamentalEstimate, FundamentalEstimate>> lastEstimates(const Symbol& symbol) const;

    void setPrivateValueConfig(PrivateValueConfig config);
    [[nodiscard]] const PrivateValueConfig& privateValueConfig() const;
    [[nodiscard]] const std::vector<Cash>& privateValues() const;
    [[nodiscard]] const PrivateValueSchedule* privateValueSchedule() const;

    void initialize(std::mt19937_64& rng);



    [[nodiscard]] Price observeFundamentalValue(
        const Symbol& symbol, Timestamp timestamp, Price observation, Timestamp sessionEnd);

    [[nodiscard]] Price reservationValue(Price fundamentalBelief, Position inventory,
        Side side, Quantity quantity) const;
    [[nodiscard]] Cash privateValueForTrade(Position inventory, Side side, Quantity quantity) const;
    [[nodiscard]] Cash privateValueAtPosition(Position inventory) const;

private:
    struct EstimatorState {
        std::unique_ptr<FundamentalEstimator> estimator;
        FundamentalForecastPolicy forecastPolicy;
        std::optional<std::pair<FundamentalEstimate, FundamentalEstimate>> lastEstimates;
    };
    [[nodiscard]] static Timestamp forecastTarget(const EstimatorState& state,
        Timestamp timestamp, Timestamp sessionEnd);
    std::unordered_map<Symbol, EstimatorState> fundamentalEstimators_;
    std::optional<PrivateValueSchedule> privateValueSchedule_;
};

}
