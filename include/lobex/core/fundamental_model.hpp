#pragma once

#include "lobex/core/types.hpp"

namespace lobex {


struct MeanRevertingFundamentalModel {
    double mean{100.0};
    double reversionRate{0.01};
    double shockVariance{1.0};
    double observationVariance{1.0};
    double initialMean{100.0};
    double initialVariance{};
    Timestamp initialTime{};
};

}
