#pragma once

#include "lobex/core/types.hpp"

#include <cstdint>
#include <memory>
#include <random>
#include <unordered_map>

namespace lobex {

struct NetworkLatency {
    Timestamp fixedDelay{};
    Timestamp minJitter{};
    Timestamp maxJitter{};
};

struct CubicLatency {
    Timestamp minLatency{};
    double jitter{0.5};
    double jitterClip{0.1};
    double jitterUnit{10.0};
};

class LatencyModel {
public:
    virtual ~LatencyModel() = default;

    [[nodiscard]] virtual std::unique_ptr<LatencyModel> clone() const = 0;
    [[nodiscard]] virtual Timestamp minimumDelay(AgentId source, AgentId destination) const = 0;
    [[nodiscard]] virtual Timestamp sampleDelay(AgentId source, AgentId destination) = 0;
    [[nodiscard]] virtual NetworkLatency networkLatency(AgentId source, AgentId destination) const = 0;
    [[nodiscard]] virtual NetworkLatency defaultNetworkLatency() const = 0;

    virtual void setDefaultNetworkLatency(NetworkLatency latency);
    virtual void setNetworkLatency(AgentId source, AgentId destination, NetworkLatency latency);
};

class FixedJitterLatencyModel final : public LatencyModel {
public:
    explicit FixedJitterLatencyModel(NetworkLatency defaultLatency = {}, std::uint64_t seed = 1);

    [[nodiscard]] std::unique_ptr<LatencyModel> clone() const override;
    [[nodiscard]] Timestamp minimumDelay(AgentId source, AgentId destination) const override;
    [[nodiscard]] Timestamp sampleDelay(AgentId source, AgentId destination) override;
    [[nodiscard]] NetworkLatency networkLatency(AgentId source, AgentId destination) const override;
    [[nodiscard]] NetworkLatency defaultNetworkLatency() const override;

    void setDefaultNetworkLatency(NetworkLatency latency) override;
    void setNetworkLatency(AgentId source, AgentId destination, NetworkLatency latency) override;

private:
    struct Link {
        AgentId source{};
        AgentId destination{};

        [[nodiscard]] bool operator==(const Link& other) const;
    };

    struct LinkHash {
        [[nodiscard]] std::size_t operator()(const Link& link) const;
    };

    NetworkLatency defaultLatency_;
    std::unordered_map<Link, NetworkLatency, LinkHash> routeLatencies_;
    std::mt19937_64 rng_;
};

class CubicLatencyModel final : public LatencyModel {
public:
    explicit CubicLatencyModel(CubicLatency defaultLatency, std::uint64_t seed = 1);

    [[nodiscard]] std::unique_ptr<LatencyModel> clone() const override;
    [[nodiscard]] Timestamp minimumDelay(AgentId source, AgentId destination) const override;
    [[nodiscard]] Timestamp sampleDelay(AgentId source, AgentId destination) override;
    [[nodiscard]] NetworkLatency networkLatency(AgentId source, AgentId destination) const override;
    [[nodiscard]] NetworkLatency defaultNetworkLatency() const override;

    void setDefaultCubicLatency(CubicLatency latency);
    void setCubicLatency(AgentId source, AgentId destination, CubicLatency latency);

private:
    struct Link {
        AgentId source{};
        AgentId destination{};

        [[nodiscard]] bool operator==(const Link& other) const;
    };

    struct LinkHash {
        [[nodiscard]] std::size_t operator()(const Link& link) const;
    };

    [[nodiscard]] CubicLatency latency(AgentId source, AgentId destination) const;

    CubicLatency defaultLatency_;
    std::unordered_map<Link, CubicLatency, LinkHash> routeLatencies_;
    std::mt19937_64 rng_;
};

[[nodiscard]] bool isExplicitLatency(NetworkLatency latency);
void validateLatency(NetworkLatency latency);
[[nodiscard]] Timestamp minimumDelay(NetworkLatency latency);

}
