#pragma once

#include "lobex/core/types.hpp"

#include <algorithm>
#include <limits>

namespace lobex {

[[nodiscard]] inline Price boundedPrice(Price base, Price adjustment)
{
    if (adjustment == std::numeric_limits<Price>::min()) {
        return Price{1};
    }
    if (adjustment < 0) {
        const Price decrease = -adjustment;
        return base <= decrease ? Price{1} : base - decrease;
    }
    const Price maximum = std::numeric_limits<Price>::max();
    if (base > maximum - adjustment) {
        return maximum;
    }
    return std::max<Price>(1, base + adjustment);
}

}
