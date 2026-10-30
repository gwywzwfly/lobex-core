#pragma once

#include "lobex/core/types.hpp"

#include <random>
#include <vector>

namespace lobex {

struct PrivateValueConfig {
    bool enabled{};
    Position maxPosition{10};
    double variance{50'000.0};

    Quantity lotSize{1};
};


class PrivateValueSchedule {
public:
    explicit PrivateValueSchedule(PrivateValueConfig config = {});
    void setConfig(PrivateValueConfig config);
    void initialize(std::mt19937_64& rng);
    [[nodiscard]] const PrivateValueConfig& config() const;
    [[nodiscard]] const std::vector<Cash>& values() const;
    [[nodiscard]] Cash valueAtPosition(Position position) const;
    [[nodiscard]] Cash valueForTrade(Position position, Side side, Quantity quantity) const;

private:
    PrivateValueConfig config_;
    std::vector<Cash> values_;
};

}
