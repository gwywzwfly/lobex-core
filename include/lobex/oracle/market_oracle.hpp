#pragma once

#include "lobex/oracle/oracle.hpp"

#include <map>
#include <memory>
#include <vector>

namespace lobex {

class MarketOracle final : public Oracle {
public:
    MarketOracle() = default;
    ~MarketOracle() override;

    MarketOracle(const MarketOracle&) = delete;
    MarketOracle& operator=(const MarketOracle&) = delete;
    MarketOracle(MarketOracle&&) = delete;
    MarketOracle& operator=(MarketOracle&&) = delete;

    void addOracle(Symbol symbol, std::shared_ptr<Oracle> oracle);
    void addOracle(Symbols symbols, std::shared_ptr<Oracle> oracle);

    [[nodiscard]] const Symbols& symbols() const noexcept;
    [[nodiscard]] bool supportsSymbol(const Symbol& symbol) const noexcept override;
    [[nodiscard]] std::optional<Price> fundamentalValue(
        const Symbol& symbol, Timestamp timestamp) const override;
    [[nodiscard]] bool supportsHistoricalQueries() const noexcept override;
    [[nodiscard]] std::optional<MeanRevertingFundamentalModel>
        meanRevertingModel(const Symbol& symbol) const override;
    [[nodiscard]] std::optional<Price> observedPrice(
        const Symbol& symbol,
        Timestamp timestamp,
        AgentId agentId,
        std::mt19937_64& rng) const override;

private:
    [[nodiscard]] const Oracle* source(const Symbol& symbol) const noexcept;

    Symbols symbols_;
    std::map<Symbol, std::shared_ptr<Oracle>> sourceBySymbol_;
    std::vector<std::shared_ptr<Oracle>> sources_;
};

}
