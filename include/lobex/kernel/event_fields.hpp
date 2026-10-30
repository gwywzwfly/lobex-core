#pragma once

#include "lobex/messages/order_events.hpp"

#include <optional>

namespace lobex {

[[nodiscard]] const char* sideName(Side side);

[[nodiscard]] char sideCode(Side side);
[[nodiscard]] const char* eventName(const OrderEvent& event);
[[nodiscard]] AgentId eventAgentId(const OrderEvent& event);
[[nodiscard]] OrderId eventOrderId(const OrderEvent& event);
[[nodiscard]] Symbol eventSymbol(const OrderEvent& event);
[[nodiscard]] std::optional<Side> eventSide(const OrderEvent& event);
[[nodiscard]] Quantity eventQuantity(const OrderEvent& event);
[[nodiscard]] Price eventPrice(const OrderEvent& event);
[[nodiscard]] Timestamp eventTimestamp(const OrderEvent& event);

}
