#pragma once

#include "lobex/core/types.hpp"
#include <limits>
#include <stdexcept>

namespace lobex::detail {

inline Cash addCash(Cash a, Cash b)
{
    if ((b > 0 && a > std::numeric_limits<Cash>::max() - b) ||
        (b < 0 && a < std::numeric_limits<Cash>::min() - b)) {
        throw std::overflow_error("cash sum exceeds cash range");
    }
    return a + b;
}

inline Cash subtractCash(Cash a, Cash b)
{
    if ((b > 0 && a < std::numeric_limits<Cash>::min() + b) ||
        (b < 0 && a > std::numeric_limits<Cash>::max() + b)) {
        throw std::overflow_error("cash difference exceeds cash range");
    }
    return a - b;
}

inline Cash multiplyCash(Cash a, Cash b)
{
    if ((a > 0 && (b > std::numeric_limits<Cash>::max() / a || b < std::numeric_limits<Cash>::min() / a)) ||
        (a < 0 && ((b > 0 && a < std::numeric_limits<Cash>::min() / b) ||
                   (b < 0 && a < std::numeric_limits<Cash>::max() / b)))) {
        throw std::overflow_error("cash product exceeds cash range");
    }
    return a * b;
}

}
