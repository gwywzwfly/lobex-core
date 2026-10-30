#include "lobex/kernel/session_replayer.hpp"

#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace lobex {
namespace {

struct JournalLayout {
    std::size_t addedFieldOffset;
    std::size_t cancelledRemainingIndex;
};

JournalLayout journalLayout(const std::string& header)
{
    if (header == "LOBEX_SESSION_JOURNAL\t3" || header == "LOBEX_SESSION_JOURNAL\t4") return {0, 14};
    if (header == "LOBEX_SESSION_JOURNAL\t1" || header == "LOBEX_SESSION_JOURNAL\t2") return {1, 15};
    throw std::runtime_error("lobex unsupported session journal header");
}

std::vector<std::string> fields(const std::string& line)
{
    std::vector<std::string> result;
    std::size_t begin{};
    while (true) {
        const auto end = line.find('\t', begin);
        result.push_back(line.substr(begin, end == std::string::npos ? end : end - begin));
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return result;
}

std::uint64_t number(const std::vector<std::string>& values, std::size_t index)
{
    if (index >= values.size()) throw std::runtime_error("lobex truncated session journal record");
    std::size_t consumed{};
    const auto result = std::stoull(values[index], &consumed);
    if (consumed != values[index].size()) throw std::runtime_error("lobex invalid session journal number");
    return result;
}

Price priceNumber(const std::vector<std::string>& values, std::size_t index)
{
    if (index >= values.size()) throw std::runtime_error("lobex truncated session journal record");
    std::size_t consumed{};
    const auto result = std::stoll(values[index], &consumed);
    if (consumed != values[index].size() || result <= 0) {
        throw std::runtime_error("lobex invalid session journal price");
    }
    return result;
}

std::string hexDecode(const std::string& value)
{
    if (value.size() % 2 != 0) throw std::runtime_error("lobex invalid session journal text");
    std::string result;
    result.reserve(value.size() / 2);
    for (std::size_t index = 0; index < value.size(); index += 2) {
        const auto byte = std::stoul(value.substr(index, 2), nullptr, 16);
        result.push_back(static_cast<char>(byte));
    }
    return result;
}

Side side(const std::vector<std::string>& values, std::size_t index)
{
    if (index >= values.size() || values[index].size() != 1 ||
        (values[index][0] != 'B' && values[index][0] != 'S')) {
        throw std::runtime_error("lobex invalid session journal side");
    }
    return values[index][0] == 'B' ? Side::Buy : Side::Sell;
}

}

void SessionReplayer::replay(const std::filesystem::path& path)
{
    orders_.clear();
    trades_.clear();
    sourceSequences_.clear();
    timestamps_.clear();
    lastSessionSequence_ = 0;
    std::ifstream input(path);
    if (!input) throw std::runtime_error("lobex cannot open session journal: " + path.string());
    std::string line;
    std::getline(input, line);
    const auto layout = journalLayout(line);
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        const auto value = fields(line);
        if (value.size() < 4) throw std::runtime_error("lobex truncated session journal record");
        const auto sessionSequence = number(value, 0);
        if (sessionSequence <= lastSessionSequence_) {
            throw std::runtime_error("lobex non-monotonic session journal sequence");
        }
        lastSessionSequence_ = sessionSequence;
        const auto market = hexDecode(value[2]);
        if (value[3] == "TRA") {
            if (value.size() < 11) throw std::runtime_error("lobex truncated journal trade");
            Trade trade{
                .timestamp = number(value, 4),
                .tradeId = number(value, 5),
                .symbol = hexDecode(value[6]),
                .buyOrderId = number(value, 7),
                .sellOrderId = number(value, 8),
                .quantity = number(value, 9),
                .price = priceNumber(value, 10),
            };
            trades_[{market, trade.symbol}].push_back(std::move(trade));
            continue;
        }
        if (value[3] != "MUT") continue;
        if (value.size() < 10) throw std::runtime_error("lobex truncated journal mutation");
        const auto exchangeTimestamp = number(value, 4);
        const auto feedSequence = number(value, 6);
        const auto sourceSequence = number(value, 7);
        const auto symbol = hexDecode(value[8]);
        const auto key = MarketSymbol{market, symbol};
        auto& orders = orders_[key];
        sourceSequences_[key] = sourceSequence;
        timestamps_[key] = exchangeTimestamp;
        const auto& type = value[9];
        if (type == "add") {
            const auto offset = layout.addedFieldOffset;
            orders[number(value, 10)] = PublicOrder{
                .orderId = number(value, 10),
                .side = side(value, 12 + offset),
                .price = priceNumber(value, 14 + offset),
                .quantity = number(value, 13 + offset),
                .receivedAt = number(value, 15 + offset),
                .prioritySequence = number(value, 16 + offset),
            };
        } else if (type == "execute") {
            const auto orderId = number(value, 11);
            const auto found = orders.find(orderId);
            if (found == orders.end()) throw std::runtime_error("lobex journal executes unknown public order");
            const auto remaining = number(value, 16);
            if (remaining == 0) orders.erase(found); else found->second.quantity = remaining;
        } else if (type == "cancel") {
            const auto orderId = number(value, 10);
            const auto found = orders.find(orderId);
            if (found == orders.end()) throw std::runtime_error("lobex journal cancels unknown public order");
            const auto remaining = number(value, layout.cancelledRemainingIndex);
            if (remaining == 0) orders.erase(found); else found->second.quantity = remaining;
        } else if (type == "delete") {
            orders.erase(number(value, 10));
        } else if (type == "replace") {
            orders.erase(number(value, 10));
            const auto newOrderId = number(value, 11);
            orders[newOrderId] = PublicOrder{
                .orderId = newOrderId,
                .side = side(value, 12),
                .price = priceNumber(value, 14),
                .quantity = number(value, 13),
                .receivedAt = exchangeTimestamp,
                .prioritySequence = feedSequence,
            };
        } else if (type == "refresh") {
            const auto found = orders.find(number(value, 10));
            if (found == orders.end()) throw std::runtime_error("lobex journal refreshes unknown public order");
            found->second.quantity = number(value, 12);
        } else {
            throw std::runtime_error("lobex unknown journal mutation type");
        }
    }
    if (!input.eof()) throw std::runtime_error("lobex failed reading session journal: " + path.string());
}

MarketData SessionReplayer::snapshot(
    const MarketId& marketId, const Symbol& symbol, std::size_t depthLevels) const
{
    MarketData result{};
    result.marketId = marketId;
    result.symbol = symbol;
    const auto key = MarketSymbol{marketId, symbol};
    const auto sequence = sourceSequences_.find(key);
    if (sequence != sourceSequences_.end()) result.sourceSequence = sequence->second;
    const auto timestamp = timestamps_.find(key);
    if (timestamp != timestamps_.end()) result.timestamp = timestamp->second;
    const auto found = orders_.find(key);
    if (found == orders_.end()) return result;
    std::map<Price, Quantity, std::greater<>> bids;
    std::map<Price, Quantity> asks;
    for (const auto& [_, order] : found->second) {
        if (order.side == Side::Buy) {
            bids[order.price] += order.quantity;
            result.bidOrders.push_back(order);
        } else {
            asks[order.price] += order.quantity;
            result.askOrders.push_back(order);
        }
    }
    const auto append = [depthLevels](const auto& levels, std::vector<DepthLevel>& output) {
        for (const auto& [price, quantity] : levels) {
            if (output.size() == depthLevels) break;
            output.push_back({.price = price, .quantity = quantity});
        }
    };
    append(bids, result.bidDepth);
    append(asks, result.askDepth);
    if (!bids.empty()) {
        result.hasBestBid = true; result.bestBidMarketId = marketId;
        result.bestBidPrice = bids.begin()->first; result.bestBidQuantity = bids.begin()->second;
        const auto best = std::min_element(result.bidOrders.begin(), result.bidOrders.end(),
                       [&](const PublicOrder& lhs, const PublicOrder& rhs) {
                if ((lhs.price == result.bestBidPrice) != (rhs.price == result.bestBidPrice)) {
                    return lhs.price == result.bestBidPrice;
                }
                return lhs.prioritySequence < rhs.prioritySequence;
            });
        if (best != result.bidOrders.end()) result.bestBidOrderId = best->orderId;
    }
    if (!asks.empty()) {
        result.hasBestAsk = true; result.bestAskMarketId = marketId;
        result.bestAskPrice = asks.begin()->first; result.bestAskQuantity = asks.begin()->second;
        const auto best = std::min_element(result.askOrders.begin(), result.askOrders.end(),
            [&](const PublicOrder& lhs, const PublicOrder& rhs) {
                if ((lhs.price == result.bestAskPrice) != (rhs.price == result.bestAskPrice)) {
                    return lhs.price == result.bestAskPrice;
                }
                return lhs.prioritySequence < rhs.prioritySequence;
            });
        if (best != result.askOrders.end()) result.bestAskOrderId = best->orderId;
    }
    const auto trade = trades_.find(key);
    if (trade != trades_.end() && !trade->second.empty()) {
        result.hasLastTrade = true;
        result.lastTradePrice = trade->second.back().price;
    }
    return result;
}

const std::vector<Trade>& SessionReplayer::trades(
    const MarketId& marketId, const Symbol& symbol) const
{
    static const std::vector<Trade> empty;
    const auto found = trades_.find({marketId, symbol});
    return found == trades_.end() ? empty : found->second;
}

Sequence SessionReplayer::lastSessionSequence() const
{
    return lastSessionSequence_;
}

}
