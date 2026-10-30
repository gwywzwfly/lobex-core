#pragma once

#include "lobex/messages/agent_messages.hpp"

#include <string>
#include <memory>

namespace lobex {

class BaseAgent;
class MarketOrchestrator;



class MessageGateway {
public:
    explicit MessageGateway(BaseAgent& owner);
    MessageGateway(const MessageGateway&) = delete;
    MessageGateway& operator=(const MessageGateway&) = delete;
    MessageGateway(MessageGateway&&) = delete;
    MessageGateway& operator=(MessageGateway&&) = delete;

    void send(AgentId recipient, MessagePayload payload, std::string label = "message");
    void send(AgentId recipient, std::shared_ptr<const MessagePayload> payload, std::string label = "message");

private:
    friend class MarketOrchestrator;

    void receive(Message message);

    BaseAgent& owner_;
};

}
