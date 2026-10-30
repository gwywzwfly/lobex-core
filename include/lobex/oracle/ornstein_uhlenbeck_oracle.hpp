#pragma once

#include "lobex/oracle/oracle.hpp"

#include <memory>
#include <vector>

namespace lobex {

struct OrnsteinUhlenbeckProcessConfig {
    Price initialPrice{100};
    Price meanPrice{100};
    double meanReversionRate{0.01};
    double diffusionVolatility{1.0};
    double megashockArrivalRate{0.0};
    double megashockMean{0.0};
    double megashockVariance{0.0};
    double observationVariance{1.0};
    std::uint64_t seed{1};
};

struct OrnsteinUhlenbeckAssetConfig {
    Symbol symbol;
    Price initialPrice{100};
    Price meanPrice{100};
    double meanReversionRate{0.01};
    double diffusionVolatility{1.0};
    double megashockArrivalRate{0.0};
    double megashockMean{0.0};
    double megashockVariance{0.0};
    double observationVariance{1.0};
};

struct OrnsteinUhlenbeckOracleConfig {
    std::vector<OrnsteinUhlenbeckAssetConfig> assets;
    std::vector<std::vector<double>> diffusionCorrelation;
    std::uint64_t seed{1};
};

class OrnsteinUhlenbeckOracle : public Oracle {
public:
    OrnsteinUhlenbeckOracle(Symbol symbol, OrnsteinUhlenbeckProcessConfig config);
    explicit OrnsteinUhlenbeckOracle(OrnsteinUhlenbeckOracleConfig config);
    ~OrnsteinUhlenbeckOracle() override;

    OrnsteinUhlenbeckOracle(const OrnsteinUhlenbeckOracle&) = delete;
    OrnsteinUhlenbeckOracle& operator=(const OrnsteinUhlenbeckOracle&) = delete;
    OrnsteinUhlenbeckOracle(OrnsteinUhlenbeckOracle&&) = delete;
    OrnsteinUhlenbeckOracle& operator=(OrnsteinUhlenbeckOracle&&) = delete;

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
    [[nodiscard]] std::uint64_t megashockCount() const noexcept;

private:
    class State;
    std::unique_ptr<State> state_;
};

}
