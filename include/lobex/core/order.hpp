#pragma once

#include "lobex/core/types.hpp"

#include <optional>

namespace lobex {

struct Order {
    OrderId id{};
    AgentId agentId{};
    UserRef userRef{};
    Symbol symbol;
    Side side{};
    std::optional<Price> price;
    Quantity quantity{};
    TimeInForce tif{TimeInForce::Day};
    Timestamp receivedAt{};
    Sequence sequence{};
    OrderType type{OrderType::Limit};
    IntermarketSweepEligibility intermarketSweepEligibility{
        IntermarketSweepEligibility::NotEligible};
};

struct NewOrderRequest {
    AgentId agentId{};
    UserRef userRef{};
    Symbol symbol;
    Side side{};
    Quantity quantity{};
    std::optional<Price> price;
    TimeInForce tif{TimeInForce::Day};
    RoutingInstruction routing{RoutingInstruction::DoNotRoute};
    OrderType type{OrderType::Limit};
    IntermarketSweepEligibility intermarketSweepEligibility{
        IntermarketSweepEligibility::NotEligible};
};

struct CancelRequest {
    AgentId agentId{};
    UserRef userRef{};
    Quantity remainingQuantity{};
};

struct ReplaceOrderRequest {
    AgentId agentId{};
    UserRef originalUserRef{};
    UserRef replacementUserRef{};
    Quantity quantity{};
    Price price{};
    TimeInForce tif{TimeInForce::Day};
};

}
