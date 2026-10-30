#include "lobex/agents/exchange/limit_order_book.hpp"

#include <iterator>
#include <stdexcept>

namespace lobex {

LimitOrderBook::LimitOrderBook(std::size_t expectedOrders)
{
    orders_.reserve(expectedOrders);
}

std::optional<Order> LimitOrderBook::getOrder(OrderId orderId) const
{
    const auto location = orders_.find(orderId);
    if (location == orders_.end()) {
        return std::nullopt;
    }

    return *location->second.order;
}

std::optional<Order> LimitOrderBook::bestOrder(Side side) const
{
    if (side == Side::Buy) {
        return bids_.empty() ? std::nullopt : std::optional<Order>{bids_.begin()->second.orders.front()};
    }
    return asks_.empty() ? std::nullopt : std::optional<Order>{asks_.begin()->second.orders.front()};
}

std::optional<BestBookLevel> LimitOrderBook::bestLevel(Side side) const
{
    if (side == Side::Buy) {
        if (bids_.empty()) return std::nullopt;
        const auto& [price, level] = *bids_.begin();
        return BestBookLevel{
            .firstOrderId = level.orders.front().id,
            .price = price,
            .quantity = level.quantity,
        };
    }
    if (asks_.empty()) return std::nullopt;
    const auto& [price, level] = *asks_.begin();
    return BestBookLevel{
        .firstOrderId = level.orders.front().id,
        .price = price,
        .quantity = level.quantity,
    };
}

std::vector<OrderId> LimitOrderBook::orderIds() const
{
    std::vector<OrderId> ids;
    ids.reserve(orders_.size());
    for (const auto& [id, _] : orders_) {
        ids.push_back(id);
    }
    return ids;
}

std::vector<Order> LimitOrderBook::orders(Side side) const
{
    std::vector<Order> result;
    const auto append = [&result](const auto& levels) {
        for (const auto& [_, level] : levels) {
            result.insert(result.end(), level.orders.begin(), level.orders.end());
        }
    };
    if (side == Side::Buy) {
        append(bids_);
    } else {
        append(asks_);
    }
    return result;
}

std::vector<DepthLevel> LimitOrderBook::depth(Side side, std::size_t maxLevels) const
{
    std::vector<DepthLevel> result;
    if (maxLevels == 0) {
        return result;
    }

    if (side == Side::Buy) {
        for (const auto& [price, level] : bids_) {
            result.push_back(DepthLevel{.price = price, .quantity = level.quantity});
            if (result.size() == maxLevels) {
                break;
            }
        }
    } else {
        for (const auto& [price, level] : asks_) {
            result.push_back(DepthLevel{.price = price, .quantity = level.quantity});
            if (result.size() == maxLevels) {
                break;
            }
        }
    }

    return result;
}

Quantity LimitOrderBook::quantityAt(Side side, Price price) const
{
    if (side == Side::Buy) {
        const auto found = bids_.find(price);
        return found == bids_.end() ? 0 : found->second.quantity;
    }
    const auto found = asks_.find(price);
    return found == asks_.end() ? 0 : found->second.quantity;
}

std::size_t LimitOrderBook::orderCountAt(Side side, Price price) const
{
    if (side == Side::Buy) {
        const auto found = bids_.find(price);
        return found == bids_.end() ? 0 : found->second.orders.size();
    }
    const auto found = asks_.find(price);
    return found == asks_.end() ? 0 : found->second.orders.size();
}

void LimitOrderBook::addOrder(Order order)
{
    if (order.type != OrderType::Limit || !order.price || *order.price <= 0) {
        throw std::invalid_argument("lobex resting book accepts only priced limit orders");
    }
    if (order.side == Side::Buy) {
        auto [level, _] = bids_.try_emplace(*order.price);
        level->second.orders.push_back(order);
        level->second.quantity += order.quantity;
        auto restingOrder = std::prev(level->second.orders.end());
        orders_.emplace(order.id, OrderLocation{restingOrder, BidLevelRef{level}});
    } else {
        auto [level, _] = asks_.try_emplace(*order.price);
        level->second.orders.push_back(order);
        level->second.quantity += order.quantity;
        auto restingOrder = std::prev(level->second.orders.end());
        orders_.emplace(order.id, OrderLocation{restingOrder, AskLevelRef{level}});
    }
}

std::optional<BookFill> LimitOrderBook::fillOrder(OrderId id, Quantity fillQuantity)
{
    if (fillQuantity == 0) {
        return std::nullopt;
    }

    auto location = orders_.find(id);
    if (location == orders_.end()) {
        return std::nullopt;
    }

    auto& restingOrder = *location->second.order;
    if (fillQuantity > restingOrder.quantity) {
        return std::nullopt;
    }

    BookFill result{
        .orderBeforeFill = restingOrder,
        .filled = fillQuantity,
        .remaining = restingOrder.quantity - fillQuantity,
        .fullyFilled = fillQuantity == restingOrder.quantity,
    };

    if (result.fullyFilled) {
        deleteOrder(location);
        return result;
    }

    restingOrder.quantity -= fillQuantity;
    levelQuantity(location->second) -= fillQuantity;
    return result;
}

std::optional<BookCancel> LimitOrderBook::cancelOrder(OrderId id, Quantity remainingQuantity)
{
    auto location = orders_.find(id);
    if (location == orders_.end()) {
        return std::nullopt;
    }

    auto& restingOrder = *location->second.order;
    if (remainingQuantity != 0 && remainingQuantity >= restingOrder.quantity) {
        return std::nullopt;
    }

    const auto canceledQuantity = restingOrder.quantity - remainingQuantity;
    BookCancel result{
        .orderBeforeCancel = restingOrder,
        .canceled = canceledQuantity,
        .remaining = remainingQuantity,
        .fullyCanceled = remainingQuantity == 0,
    };

    if (result.fullyCanceled) {
        deleteOrder(location);
        return result;
    }

    restingOrder.quantity = remainingQuantity;
    levelQuantity(location->second) -= canceledQuantity;
    return result;
}

Quantity& LimitOrderBook::levelQuantity(OrderLocation& location)
{
    if (location.order->side == Side::Buy) {
        return std::get<BidLevelRef>(location.level).value->second.quantity;
    }

    return std::get<AskLevelRef>(location.level).value->second.quantity;
}

void LimitOrderBook::deleteOrder(OrderIndex::iterator location)
{
    auto& restingOrder = *location->second.order;

    if (restingOrder.side == Side::Buy) {
        auto level = std::get<BidLevelRef>(location->second.level).value;
        level->second.quantity -= restingOrder.quantity;
        level->second.orders.erase(location->second.order);
        if (level->second.orders.empty()) {
            bids_.erase(level);
        }
    } else {
        auto level = std::get<AskLevelRef>(location->second.level).value;
        level->second.quantity -= restingOrder.quantity;
        level->second.orders.erase(location->second.order);
        if (level->second.orders.empty()) {
            asks_.erase(level);
        }
    }

    orders_.erase(location);
}

}
