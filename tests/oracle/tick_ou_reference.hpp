#pragma once

#include "lobex/oracle/ornstein_uhlenbeck_oracle.hpp"

#include <unordered_map>
#include <vector>

namespace lobex {


class TickOuReference final : public Oracle {
public:
    TickOuReference(Symbol symbol, OrnsteinUhlenbeckProcessConfig config);

    [[nodiscard]] bool supportsSymbol(const Symbol& symbol) const noexcept override { return symbol == symbol_; }
    [[nodiscard]] std::optional<Price> fundamentalValue(const Symbol& symbol, Timestamp timestamp) const override;
    [[nodiscard]] std::optional<MeanRevertingFundamentalModel> meanRevertingModel(const Symbol& symbol) const override;
    [[nodiscard]] std::optional<Price> observedPrice(
        const Symbol& symbol,
        Timestamp timestamp,
        AgentId agentId,
        std::mt19937_64& rng) const override;
    [[nodiscard]] std::uint64_t megashockCount() const noexcept { return megashockCount_; }

private:
    void computeFundamentalTo(Timestamp timestamp) const;

    Symbol symbol_;
    OrnsteinUhlenbeckProcessConfig config_;
    mutable std::vector<double> fundamentalPath_;
    mutable std::mt19937_64 fundamentalRng_;
    mutable std::unordered_map<AgentId, std::mt19937_64> observationRngs_;
    mutable std::uint64_t megashockCount_{};
};

}
