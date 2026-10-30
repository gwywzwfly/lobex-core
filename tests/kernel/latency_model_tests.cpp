#include "lobex/kernel/latency_model.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

template<class Exception, class Function>
void requireThrows(Function&& function, const std::string& message)
{
    try {
        function();
    } catch (const Exception&) {
        return;
    }
    require(false, message);
}

void fixedLatencyIsDirectionalBoundedAndReproducible()
{
    const NetworkLatency defaultLatency{.fixedDelay = 3, .minJitter = 1, .maxJitter = 4};
    FixedJitterLatencyModel first(defaultLatency, 77);
    FixedJitterLatencyModel second(defaultLatency, 77);
    first.setNetworkLatency(1, 2, {.fixedDelay = 9, .minJitter = 2, .maxJitter = 2});
    second.setNetworkLatency(1, 2, {.fixedDelay = 9, .minJitter = 2, .maxJitter = 2});

    require(first.sampleDelay(1, 2) == 11 && first.sampleDelay(2, 1) >= 4,
        "route overrides must be directional and defaults must remain available");
    (void)second.sampleDelay(1, 2);
    (void)second.sampleDelay(2, 1);
    for (int sample = 0; sample < 100; ++sample) {
        const auto lhs = first.sampleDelay(8, 9);
        const auto rhs = second.sampleDelay(8, 9);
        require(lhs == rhs, "equal fixed-jitter seeds must reproduce the same sample stream");
        require(lhs >= 4 && lhs <= 7, "fixed jitter samples must remain within configured bounds");
    }
    requireThrows<std::invalid_argument>([] {
        FixedJitterLatencyModel({.minJitter = 5, .maxJitter = 4}, 1);
    }, "inverted jitter bounds must be rejected");
}

void cubicLatencyIsSeededAndRespectsItsFloor()
{
    const CubicLatency config{.minLatency = 5, .jitter = 0.25, .jitterClip = 0.2, .jitterUnit = 1.0};
    CubicLatencyModel first(config, 42);
    CubicLatencyModel second(config, 42);
    for (int sample = 0; sample < 100; ++sample) {
        const auto lhs = first.sampleDelay(3, 4);
        const auto rhs = second.sampleDelay(3, 4);
        require(lhs == rhs, "equal cubic-latency seeds must reproduce the same samples");
        require(lhs >= config.minLatency, "cubic latency must never undercut minLatency");
    }
    requireThrows<std::invalid_argument>([] {
        CubicLatencyModel({.minLatency = 1, .jitter = 1.1}, 1);
    }, "invalid cubic jitter must be rejected");
}

void latencyConfigurationBoundariesRejectInvalidValues()
{
    FixedJitterLatencyModel fixed({.fixedDelay = 3}, 77);
    FixedJitterLatencyModel fixedReference({.fixedDelay = 3}, 77);
    fixed.setNetworkLatency(1, 2, {.fixedDelay = 7});
    fixedReference.setNetworkLatency(1, 2, {.fixedDelay = 7});
    for (const auto invalid : {
             NetworkLatency{.minJitter = 2, .maxJitter = 1},
             NetworkLatency{.fixedDelay = std::numeric_limits<Timestamp>::max(), .maxJitter = 1}}) {
        requireThrows<std::invalid_argument>([&] { FixedJitterLatencyModel model(invalid); },
            "fixed latency constructor must reject invalid configuration");
        requireThrows<std::invalid_argument>([&] { fixed.setDefaultNetworkLatency(invalid); },
            "fixed latency default setter must reject invalid configuration");
        requireThrows<std::invalid_argument>([&] { fixed.setNetworkLatency(1, 2, invalid); },
            "fixed latency route setter must reject invalid configuration");
        requireThrows<std::invalid_argument>([&] { (void)lobex::minimumDelay(invalid); },
            "standalone minimumDelay must still validate arbitrary caller input");
    }
    require(fixed.minimumDelay(2, 1) == 3 && fixed.minimumDelay(1, 2) == 7 &&
            fixed.sampleDelay(1, 2) == fixedReference.sampleDelay(1, 2),
        "rejected updates must preserve the fixed latency configuration");

    const CubicLatency valid{.minLatency = 5, .jitter = 0.25, .jitterClip = 0.2, .jitterUnit = 1.0};
    CubicLatencyModel cubic(valid, 42);
    CubicLatencyModel cubicReference(valid, 42);
    for (const auto member : {&CubicLatency::jitter, &CubicLatency::jitterClip, &CubicLatency::jitterUnit}) {
        for (const auto value : {std::numeric_limits<double>::quiet_NaN(),
                 std::numeric_limits<double>::infinity(), -1.0}) {
            auto invalid = valid;
            invalid.*member = value;
            requireThrows<std::invalid_argument>([&] { CubicLatencyModel model(invalid); },
                "cubic constructor must reject non-finite or negative parameters");
            requireThrows<std::invalid_argument>([&] { cubic.setDefaultCubicLatency(invalid); },
                "cubic default setter must reject non-finite or negative parameters");
            requireThrows<std::invalid_argument>([&] { cubic.setCubicLatency(1, 2, invalid); },
                "cubic route setter must reject non-finite or negative parameters");
        }
    }
    for (unsigned sample = 0; sample < 20; ++sample) {
        require(cubic.sampleDelay(1, 2) == cubicReference.sampleDelay(1, 2),
            "rejected cubic updates must preserve configuration and random stream");
    }
    CubicLatencyModel overflow({.minLatency = std::numeric_limits<Timestamp>::max(),
        .jitter = 1.0, .jitterClip = 0.5, .jitterUnit = std::numeric_limits<double>::min()});
    requireThrows<std::overflow_error>([&] { (void)overflow.sampleDelay(1, 2); },
        "sampling must retain its runtime overflow guard");
}
}

int main()
{
    fixedLatencyIsDirectionalBoundedAndReproducible();
    cubicLatencyIsSeededAndRespectsItsFloor();
    latencyConfigurationBoundariesRejectInvalidValues();
    std::cout << "latency model tests passed\n";
}
