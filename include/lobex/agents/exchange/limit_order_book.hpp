#pragma once

#include "lobex/core/order.hpp"

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <variant>
#include <vector>

namespace lobex {

struct BookFill {
    Order orderBeforeFill{};
    Quantity filled{};
    Quantity remaining{};
    bool fullyFilled{};
};

struct BookCancel {
    Order orderBeforeCancel{};
    Quantity canceled{};
    Quantity remaining{};
    bool fullyCanceled{};
};

struct BestBookLevel {
    OrderId firstOrderId{};
    Price price{};
    Quantity quantity{};
};

struct DepthLevel {
    Price price{};
    Quantity quantity{};
};

class LimitOrderBook {
public:
    explicit LimitOrderBook(std::size_t expectedOrders = 0);

    [[nodiscard]] std::optional<Order> getOrder(OrderId orderId) const;
    [[nodiscard]] std::optional<Order> bestOrder(Side side) const;
    [[nodiscard]] std::optional<BestBookLevel> bestLevel(Side side) const;
    [[nodiscard]] std::vector<OrderId> orderIds() const;
    [[nodiscard]] std::vector<Order> orders(Side side) const;
    [[nodiscard]] std::vector<DepthLevel> depth(Side side, std::size_t maxLevels) const;
    [[nodiscard]] Quantity quantityAt(Side side, Price price) const;
    [[nodiscard]] std::size_t orderCountAt(Side side, Price price) const;

    void addOrder(Order order);
    [[nodiscard]] std::optional<BookFill> fillOrder(OrderId id, Quantity fillQuantity);
    [[nodiscard]] std::optional<BookCancel> cancelOrder(OrderId id, Quantity remainingQuantity = 0);

private:
    struct PriceLevel {
        std::list<Order> orders;
        Quantity quantity{};
    };

    using BidLevels = std::map<Price, PriceLevel, std::greater<>>;
    using AskLevels = std::map<Price, PriceLevel, std::less<>>;
    using BidLevel = BidLevels::iterator;
    using AskLevel = AskLevels::iterator;

    struct BidLevelRef {
        BidLevel value;
    };

    struct AskLevelRef {
        AskLevel value;
    };

    struct OrderLocation {
        std::list<Order>::iterator order;
        std::variant<BidLevelRef, AskLevelRef> level;
    };

    using OrderIndex = std::unordered_map<OrderId, OrderLocation>;

    [[nodiscard]] Quantity& levelQuantity(OrderLocation& location);
    void deleteOrder(OrderIndex::iterator location);

    BidLevels bids_;
    AskLevels asks_;
    OrderIndex orders_;
};

}
