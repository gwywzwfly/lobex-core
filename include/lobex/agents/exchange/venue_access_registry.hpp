#pragma once

#include "lobex/messages/agent_messages.hpp"

#include <unordered_map>

namespace lobex {

class Exchange;

struct VenuePermissions {
    bool trading{};
    bool marketData{};
};



class VenueAccessRegistry {
public:
    [[nodiscard]] bool isAdmitted(AgentId participant) const;
    [[nodiscard]] bool canTrade(AgentId participant) const;
    [[nodiscard]] bool canReceiveMarketData(AgentId participant) const;

private:
    friend class Exchange;

    void admit(AgentId participant, VenuePermissions permissions);
    void remove(AgentId participant);

    std::unordered_map<AgentId, VenuePermissions> participants_;
};

}
