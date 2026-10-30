#include "lobex/oracle/market_oracle.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace lobex {

MarketOracle::~MarketOracle()
{
    for (const auto& source : sources_) source->detachRecording(this);
}

void MarketOracle::addOracle(Symbol symbol, std::shared_ptr<Oracle> oracle)
{
    addOracle(Symbols{std::move(symbol)}, std::move(oracle));
}

void MarketOracle::addOracle(Symbols symbols, std::shared_ptr<Oracle> oracle)
{
    if (!oracle || oracle.get() == this || symbols.empty()) {
        throw std::invalid_argument("MarketOracle requires a source and at least one symbol");
    }
    std::set<Symbol> registrationSymbols;
    for (const auto& symbol : symbols) {
        if (symbol.empty() || !registrationSymbols.insert(symbol).second ||
            sourceBySymbol_.contains(symbol) || !oracle->supportsSymbol(symbol)) {
            throw std::invalid_argument("MarketOracle requires unique symbols supported by their source");
        }
    }
    const auto knownSource = std::find_if(sources_.begin(), sources_.end(), [&](const auto& source) {
        return source.get() == oracle.get();
    });
    if (knownSource == sources_.end()) {
        oracle->attachRecording(this, [this](const FundamentalRecord& record) {
            reportFundamental(record.symbol, record.timestamp, record.value);
        });
        sources_.push_back(oracle);
    }
    for (auto& symbol : symbols) {
        symbols_.push_back(symbol);
        sourceBySymbol_.emplace(std::move(symbol), oracle);
    }
    std::sort(symbols_.begin(), symbols_.end());
}

const Symbols& MarketOracle::symbols() const noexcept
{
    return symbols_;
}

bool MarketOracle::supportsSymbol(const Symbol& symbol) const noexcept
{
    return sourceBySymbol_.contains(symbol);
}

std::optional<Price> MarketOracle::fundamentalValue(
    const Symbol& symbol, Timestamp timestamp) const
{
    const auto* oracle = source(symbol);
    return oracle ? oracle->fundamentalValue(symbol, timestamp) : std::nullopt;
}

bool MarketOracle::supportsHistoricalQueries() const noexcept
{
    return std::all_of(sources_.begin(), sources_.end(), [](const auto& source) {
        return source->supportsHistoricalQueries();
    });
}

std::optional<MeanRevertingFundamentalModel>
MarketOracle::meanRevertingModel(const Symbol& symbol) const
{
    const auto* oracle = source(symbol);
    return oracle ? oracle->meanRevertingModel(symbol) : std::nullopt;
}

std::optional<Price> MarketOracle::observedPrice(
    const Symbol& symbol,
    Timestamp timestamp,
    AgentId agentId,
    std::mt19937_64& rng) const
{
    const auto* oracle = source(symbol);
    return oracle ? oracle->observedPrice(symbol, timestamp, agentId, rng) : std::nullopt;
}

const Oracle* MarketOracle::source(const Symbol& symbol) const noexcept
{
    const auto found = sourceBySymbol_.find(symbol);
    return found == sourceBySymbol_.end() ? nullptr : found->second.get();
}

}
