#pragma once

#include "lobex/messages/agent_messages.hpp"

#include <string>
#include <memory>

namespace lobex {

class Exchange;



class ExchangeMessageHandler {
public:
    explicit ExchangeMessageHandler(Exchange& exchange);

    void handle(const Message& message);
    void sendMarketData(AgentId recipient, MarketData data);
    void sendMarketDataPayload(AgentId recipient, std::shared_ptr<const MessagePayload> payload, std::string label);
    void sendOrderEvent(AgentId recipient, OrderEvent event);
    void deliverOrderEvent(const OrderEvent& event);
    void publishMarketData();
    [[nodiscard]] bool subscribeToSip(AgentId sipAgentId, const Symbol& symbol, Timestamp frequency = 0);

private:
    [[nodiscard]] bool sentByExchange(const MarketId& sourceMarketId, AgentId source) const;

    Exchange& exchange_;
};

}
