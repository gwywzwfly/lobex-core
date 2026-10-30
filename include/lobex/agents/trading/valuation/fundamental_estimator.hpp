#pragma once

#include "lobex/core/fundamental_model.hpp"

namespace lobex {

struct FundamentalEstimate {
    Timestamp timestamp{};
    double mean{};
    double variance{};
};

class FundamentalEstimator {
public:
    virtual ~FundamentalEstimator() = default;
    virtual void observe(Timestamp timestamp, double observation) = 0;
    [[nodiscard]] virtual FundamentalEstimate posterior() const = 0;
    [[nodiscard]] virtual FundamentalEstimate forecast(Timestamp timestamp) const = 0;
};


class MeanRevertingFundamentalEstimator final : public FundamentalEstimator {
public:
    explicit MeanRevertingFundamentalEstimator(MeanRevertingFundamentalModel model);

    void observe(Timestamp timestamp, double observation) override;
    [[nodiscard]] FundamentalEstimate posterior() const override;
    [[nodiscard]] FundamentalEstimate forecast(Timestamp timestamp) const override;

private:
    MeanRevertingFundamentalModel model_;
    FundamentalEstimate posterior_;
};

}
