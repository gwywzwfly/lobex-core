#pragma once

#include "lobex/core/trade.hpp"
#include "lobex/messages/market_data.hpp"

#include <filesystem>
#include <map>
#include <utility>
#include <vector>

namespace lobex {

class SessionReplayer {
public:
    void replay(const std::filesystem::path& path);

    [[nodiscard]] MarketData snapshot(
        const MarketId& marketId, const Symbol& symbol,
        std::size_t depthLevels = static_cast<std::size_t>(-1)) const;
    [[nodiscard]] const std::vector<Trade>& trades(
        const MarketId& marketId, const Symbol& symbol) const;
    [[nodiscard]] Sequence lastSessionSequence() const;

private:
    using MarketSymbol = std::pair<MarketId, Symbol>;
    std::map<MarketSymbol, std::map<OrderId, PublicOrder>> orders_;
    std::map<MarketSymbol, std::vector<Trade>> trades_;
    std::map<MarketSymbol, Sequence> sourceSequences_;
    std::map<MarketSymbol, Timestamp> timestamps_;
    Sequence lastSessionSequence_{};
};

}
