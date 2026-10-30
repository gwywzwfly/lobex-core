#pragma once

#include "lobex/oracle/oracle.hpp"

#include <unordered_map>
#include <vector>

namespace lobex {

struct StochasticFundamentalOracleConfig {
    Price initialPrice{100};
    Price meanPrice{100};
    double reversionRate{0.01};
    double shockVariance{1.0};
    double shockProbability{1.0};
    double observationVariance{1.0};
    std::uint64_t seed{1};
};

class StochasticFundamentalOracle final : public Oracle {
public:
    StochasticFundamentalOracle(Symbol symbol, StochasticFundamentalOracleConfig config);

    [[nodiscard]] bool supportsSymbol(const Symbol& symbol) const noexcept override { return symbol == symbol_; }
    [[nodiscard]] std::optional<Price> fundamentalValue(const Symbol& symbol, Timestamp timestamp) const override;
    [[nodiscard]] std::optional<MeanRevertingFundamentalModel> meanRevertingModel(const Symbol& symbol) const override;
    [[nodiscard]] std::optional<Price> observedPrice(
        const Symbol& symbol,
        Timestamp timestamp,
        AgentId agentId,
        std::mt19937_64& rng) const override;

private:
    void computeFundamentalTo(Timestamp timestamp) const;
    [[nodiscard]] std::mt19937_64 makeObservationRng(AgentId agentId) const;

    Symbol symbol_;
    StochasticFundamentalOracleConfig config_;
    mutable std::vector<double> fundamentalPath_;
    mutable std::mt19937_64 fundamentalRng_;
    mutable std::unordered_map<AgentId, std::mt19937_64> observationRngs_;
};

}
