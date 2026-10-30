#include "lobex/kernel/event_fields.hpp"

#include <type_traits>
#include <variant>

namespace lobex {

const char* sideName(Side side)
{
    return side == Side::Buy ? "buy" : "sell";
}

char sideCode(Side side)
{
    return side == Side::Buy ? 'B' : 'S';
}

const char* eventName(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> const char* {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted>) return "order_accepted";
            if constexpr (std::is_same_v<T, OrderRejected>) return "order_rejected";
            if constexpr (std::is_same_v<T, OrderCanceled>) return "order_canceled";
            if constexpr (std::is_same_v<T, OrderExecuted>) return "order_executed";
            return "unknown";
        },
        event);
}

AgentId eventAgentId(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> AgentId {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted> || std::is_same_v<T, OrderRejected> ||
                          std::is_same_v<T, OrderCanceled> || std::is_same_v<T, OrderExecuted>) {
                return value.agentId;
            }
            return {};
        },
        event);
}

OrderId eventOrderId(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> OrderId {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderRejected>) {
                return value.orderId.value_or(0);
            }
            if constexpr (std::is_same_v<T, OrderAccepted> || std::is_same_v<T, OrderCanceled> ||
                          std::is_same_v<T, OrderExecuted>) {
                return value.orderId;
            }
            return {};
        },
        event);
}

Symbol eventSymbol(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> Symbol {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted>) {
                return value.symbol;
            }
            return {};
        },
        event);
}

std::optional<Side> eventSide(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> std::optional<Side> {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted>) {
                return value.side;
            }
            return std::nullopt;
        },
        event);
}

Quantity eventQuantity(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> Quantity {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted> || std::is_same_v<T, OrderExecuted>) {
                return value.quantity;
            }
            if constexpr (std::is_same_v<T, OrderCanceled>) return value.canceledQuantity;
            return {};
        },
        event);
}

Price eventPrice(const OrderEvent& event)
{
    return std::visit(
        [](const auto& value) -> Price {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, OrderAccepted>) return value.price.value_or(0);
            if constexpr (std::is_same_v<T, OrderExecuted>) {
                return value.price;
            }
            return {};
        },
        event);
}

Timestamp eventTimestamp(const OrderEvent& event)
{
    return std::visit([](const auto& value) { return value.timestamp; }, event);
}

}
