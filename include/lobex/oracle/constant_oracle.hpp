#pragma once

#include "lobex/oracle/ornstein_uhlenbeck_oracle.hpp"

#include <utility>

namespace lobex {

class ConstantOracle final : public OrnsteinUhlenbeckOracle {
public:
    ConstantOracle(Symbol symbol, Price price, double observationVariance = 1.0,
        std::uint64_t seed = 1)
        : OrnsteinUhlenbeckOracle(std::move(symbol), OrnsteinUhlenbeckProcessConfig{
              .initialPrice = price,
              .meanPrice = price,
              .meanReversionRate = 0.0,
              .diffusionVolatility = 0.0,
              .megashockArrivalRate = 0.0,
              .observationVariance = observationVariance,
              .seed = seed,
          })
    {}
};

}
