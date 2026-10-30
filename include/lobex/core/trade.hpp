#pragma once

#include "lobex/core/types.hpp"

namespace lobex {

struct Trade {
    Timestamp timestamp{};
    TradeId tradeId{};
    Symbol symbol;
    OrderId buyOrderId{};
    OrderId sellOrderId{};
    Quantity quantity{};
    Price price{};
};

}
