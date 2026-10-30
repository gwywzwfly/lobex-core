#pragma once

#include "lobex/agents/exchange/matching_engine.hpp"

namespace lobex {

class CdaMatchingEngine final : public MatchingEngine {
public:

    [[nodiscard]] EngineType engineType() const override;
    void processOrder(Exchange& exchange, Order incoming) override;

private:
    void match(Exchange& exchange, const Symbol& symbol, Order& incoming);
};

}
