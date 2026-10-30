#include "lobex/agents/trading/wake_model.hpp"
#include "lobex/agents/sip/sip_agent.hpp"
#include "lobex/agents/trading/strategies/latency_arbitrage_agent.hpp"
#include "lobex/agents/trading/strategies/market_maker_agent.hpp"
#include "lobex/agents/trading/strategies/momentum_agent.hpp"
#include "lobex/agents/trading/strategies/noise_agent.hpp"
#include "lobex/agents/trading/strategies/order_book_imbalance_agent.hpp"
#include "lobex/agents/trading/strategies/spoofing_agent.hpp"
#include "lobex/agents/trading/strategies/value_agent.hpp"
#include "lobex/agents/trading/strategies/zero_intelligence_agent.hpp"
#include "lobex/agents/trading/strategies/heuristic_belief_learning_agent.hpp"
#include "lobex/agents/trading/strategies/zip_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/oracle/constant_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace lobex;

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Function> void invalid(Function function)
{
    try { function(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("expected invalid_argument");
}

void explicitSymbolRequirements()
{
    invalid([] { MarketMakerAgent agent(1, "maker", {}); });
    invalid([] { MomentumAgent agent(1, "momentum", {}); });
    invalid([] { NoiseAgent agent(1, "noise", {}); });
    invalid([] { OrderBookImbalanceAgent agent(1, "obi", {}); });
    invalid([] { ValueAgent agent(1, "value", {}); });
    invalid([] {
        ZeroIntelligenceAgent agent(1, "zi", {}, std::make_unique<AgentValuation>());
    });
    invalid([] {
        HeuristicBeliefLearningAgent agent(1, "hbl", {}, std::make_unique<AgentValuation>());
    });
    invalid([] { ZipAgent agent(ZipAgentConfig{}); });
    invalid([] { LatencyArbitrageAgent agent(LatencyArbitrageAgentConfig{}); });
    invalid([] {
        SpoofingAgent agent(SpoofingAgentConfig{
            .id = 1,
            .spoofMarketId = "A",
            .executionMarketId = "A",
        });
    });
    invalid([] { SipAgent agent(1, "sip", SipAgentConfig{}); });
}

Timestamp originalDelay(const WakeScheduleConfig& config, std::mt19937_64& rng, bool initial)
{
    if (initial && (config.initialMinDelay != 0 || config.initialMaxDelay != 0)) {
        return std::uniform_int_distribution<Timestamp>(config.initialMinDelay, config.initialMaxDelay)(rng);
    }
    if (config.model == WakeModelType::ExponentialDelay) {
        auto sampled = std::max<long long>(1, std::llround(
            std::exponential_distribution<double>(1.0 / config.meanDelay)(rng)));
        if (config.maxDelay > 0 && static_cast<Timestamp>(sampled) > config.maxDelay)
            sampled = static_cast<long long>(config.maxDelay);
        auto result = static_cast<Timestamp>(sampled);
        if (config.minDelay > 0 && result < config.minDelay) result = config.minDelay;
        return result;
    }
    return std::uniform_int_distribution<Timestamp>(config.minDelay, config.maxDelay)(rng);
}

void scheduleSamplingParity()
{
    const std::vector<WakeScheduleConfig> cases = {
        {.minDelay = 0, .maxDelay = 9},
        {.minDelay = 7, .maxDelay = 7},
        {.minDelay = 1, .maxDelay = 9, .initialMinDelay = 0, .initialMaxDelay = 5},
        {.minDelay = 3, .maxDelay = 9, .initialMinDelay = 8, .initialMaxDelay = 8},
        {.model = WakeModelType::ExponentialDelay, .meanDelay = 1.0 / 0.035},
        {.model = WakeModelType::ExponentialDelay, .minDelay = 3, .maxDelay = 7, .meanDelay = 20},
        {.model = WakeModelType::ExponentialDelay, .initialMinDelay = 0, .initialMaxDelay = 6, .meanDelay = 4},
        {.model = WakeModelType::ExponentialDelay, .meanDelay = 0.1},
    };
    for (const auto& config : cases) {
        for (unsigned seed = 0; seed < 256; ++seed) {
            std::mt19937_64 reference(seed), actual(seed);
            auto model = makeWakeModel(config);
            const auto expected = originalDelay(config, reference, true);
            require(model->initialDelay({}, actual) == expected, "legacy initial delay changed");

            require(reference == actual, "initial RNG stream changed");
            for (unsigned draw = 0; draw < 100; ++draw) {
                const auto next = originalDelay(config, reference, false);
                require(model->recurringDelay({}, actual) == next, "legacy recurring delay changed");

                require(reference == actual, "recurring RNG stream changed");
            }
        }
    }
    require(!makeWakeModel({}), "disabled legacy schedule must stay absent");
    require(!makeWakeModel({.initialMinDelay = 1, .initialMaxDelay = 3}), "initial jitter alone did not enable legacy wakes");
}

void invalidConfigurationIsRejected()
{
    for (const auto config : {
        WakeScheduleConfig{.minDelay=5, .maxDelay=4},
        WakeScheduleConfig{.minDelay=1},
        WakeScheduleConfig{.initialMinDelay=4, .initialMaxDelay=3},
        WakeScheduleConfig{.model=static_cast<WakeModelType>(99)},
        WakeScheduleConfig{.model=WakeModelType::ExponentialDelay},
        WakeScheduleConfig{.meanDelay=-1},
        WakeScheduleConfig{.meanDelay=std::numeric_limits<double>::quiet_NaN()}}) {
        invalid([&] { (void)makeWakeModel(config); });
    }
    invalid([] {
        ZeroIntelligenceAgent agent(1, "zi", "XYZ", std::make_unique<AgentValuation>(),
            1, {}, {.min=20, .max=10});
    });
    invalid([] {
        HeuristicBeliefLearningAgent agent(1, "hbl", "XYZ", std::make_unique<AgentValuation>(),
            1, 5, 100, {}, {.alphaMin=20, .alphaMax=10});
    });
    for (auto config : {PrivateValueConfig{.maxPosition=0}, PrivateValueConfig{.maxPosition=-1},
        PrivateValueConfig{.variance=-1}, PrivateValueConfig{.variance=std::numeric_limits<double>::quiet_NaN()}}) {
        invalid([&] { PrivateValueSchedule schedule(config); });
    }
    // Failed reconfiguration must leave the already initialized schedule intact.
    PrivateValueSchedule schedule({.enabled=true, .maxPosition=2, .variance=10});
    std::mt19937_64 rng(7);
    schedule.initialize(rng);
    const auto values = schedule.values();
    invalid([&] { schedule.setConfig({.maxPosition=0}); });
    require(schedule.config().maxPosition == 2 && schedule.values() == values,
        "invalid private-value config must not discard the initialized schedule");

    for (int badField = 0; badField != 8; ++badField) {
        ZipAgentConfig config;
        config.id = 1; config.symbol = "XYZ";
        switch (badField) {
        case 0: config.tickSize = 0; break;
        case 1: config.quantity = 0; break;
        case 2: config.depthLevels = 0; break;
        case 3: config.marginBuyMin = config.marginBuyMax + 1; break;
        case 4: config.betaMax = 1.1; break;
        case 5: config.momentumMin = -0.1; break;
        case 6: config.absolutePerturbationMin = -1; break;
        case 7: config.relativePerturbationMax = std::numeric_limits<double>::infinity(); break;
        }
        invalid([&] { ZipAgent agent(config); });
    }
    SpoofingAgentConfig spoof;
    spoof.id = 1; spoof.symbol = "XYZ"; spoof.spoofMarketId = "A"; spoof.executionMarketId = "A";
    spoof.desiredOrderQuantity = 0;
    invalid([&] { SpoofingAgent agent(spoof); });
    spoof.desiredOrderQuantity = 1;
    spoof.spoofTickOffset = 0;
    invalid([&] { SpoofingAgent agent(spoof); });
}

void policyCases()
{
    const WakeContext context{10, 200, 10};
    std::mt19937_64 rng(42), unchanged(rng);
    WakeModel fixed(std::make_unique<FixedWakeDelay>(0), std::make_unique<FixedWakeDelay>(7));
    require(fixed.initialDelay(context, rng) == 0 && fixed.recurringDelay(context, rng) == 7,
        "fixed policies must allow immediate initial activation and independent recurrence");
    require(rng == unchanged, "fixed delay must not consume randomness");
    WakeModel oneShot(std::make_unique<FixedWakeDelay>(3));
    require(oneShot.initialDelay(context, rng) == 3 && !oneShot.recurringDelay(context, rng), "one-shot policy failed");
    WakeModel disabled(nullptr);
    require(!disabled.initialDelay(context, rng) && !disabled.recurringDelay(context, rng), "absent policies must not draw");
    require(rng == unchanged, "absent policy changed RNG");
    for (unsigned seed = 0; seed < 256; ++seed) {
        std::mt19937_64 actual(seed), reference(seed);
        ExponentialWakeDelay ceiling(40, WakeRounding::Ceiling);
        for (unsigned i = 0; i < 100; ++i) {
            const auto expected = std::max<Timestamp>(1, static_cast<Timestamp>(std::ceil(
                std::exponential_distribution<double>(1.0 / 40)(reference))));
            require(ceiling.sample(context, actual) == expected && reference == actual,
                "ceiling exponential must match existing MomentumAgent draws");
        }
    }
    for (const auto bounds : {WakeContext{10, 200, 10}, WakeContext{9, 9, 9},
        WakeContext{0, std::numeric_limits<Timestamp>::max(), 0}}) {
        for (unsigned seed = 0; seed < 256; ++seed) {
            std::mt19937_64 actual(seed), reference(seed);
            const auto u = std::uniform_real_distribution<double>(0, 1)(reference);
            const auto fraction = std::clamp(0.5 + std::cbrt(0.25 * u - 0.125), 0.0, 1.0);
            const auto length = bounds.stopTime - bounds.startTime;
            const auto offset = static_cast<long double>(fraction) * static_cast<long double>(length);
            const auto expected = offset >= static_cast<long double>(length) ? length : static_cast<Timestamp>(offset);
            require(UQuadraticWakeDelay().sample(bounds, actual) == expected && actual == reference,
                "U-quadratic timing/RNG must match existing NoiseAgent including uint64 horizon");
        }
    }
    invalid([] { UniformWakeDelay(4, 3); });
    for (const auto mean : {0.0, -1.0, std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::denorm_min()})
        invalid([&] { ExponentialWakeDelay delay(mean); });
    invalid([] { ExponentialWakeDelay(1, WakeRounding::Nearest, 4, 3); });
    invalid([&] { (void)UQuadraticWakeDelay().sample({10, 9, 10}, rng); });
    invalid([] { WakeModel(nullptr, std::make_unique<UQuadraticWakeDelay>()); });
    invalid([] { WakeModel(nullptr, std::make_unique<FixedWakeDelay>(0)); });
    invalid([] { WakeModel(nullptr, std::make_unique<UniformWakeDelay>(0, 0)); });
    require(ExponentialWakeDelay(std::numeric_limits<double>::max()).sample({}, rng) ==
        std::numeric_limits<Timestamp>::max(), "oversized draw must saturate without undefined conversion");
    require(!wakeTimeAfter(std::numeric_limits<Timestamp>::max() - 1, 2,
        std::numeric_limits<Timestamp>::max()), "timestamp addition must not overflow");
}

MarketSimulationConfig simulationConfig(Timestamp stop = 100)
{
    MarketSimulationConfig config;
    config.randomSeed = 42;
    config.kernel.stopTime = stop;
    MarketVenueConfig venue;
    venue.id = "A";
    venue.exchangeId = 100;
    venue.exchange.symbols = {"XYZ"};
    config.markets.push_back(std::move(venue));
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    return config;
}

template<class Agent> class Recording : public Agent {
public:
    using Agent::Agent;
    std::vector<Timestamp> wakes;
    std::mt19937_64 startupRng;
    void onSimulationStarting(Timestamp timestamp) override
    {
        startupRng = this->rng();
        Agent::onSimulationStarting(timestamp);
    }
    void wake(Timestamp timestamp) override
    {
        wakes.push_back(timestamp);
        Agent::wake(timestamp);
    }
};

void agentIntegration()
{
    MarketOrchestrator simulation(simulationConfig());
    auto maker = std::make_unique<Recording<MarketMakerAgent>>(1, "maker", "XYZ",
        MarketMakerAgentConfig{.marketId = "", .wakeSchedule = {}});
    auto* mm = maker.get();
    require(!mm->wakeModel(), "disabled legacy MM must have no model");
    maker->setTradingMarkets({"A"});
    maker->setSubscribedMarkets({"A"});
    maker->setWakeModel(std::make_unique<WakeModel>(
        std::make_unique<ExponentialWakeDelay>(10, WakeRounding::Ceiling),
        std::make_unique<FixedWakeDelay>(13)));
    simulation.addAgent(std::move(maker));
    auto momentum = std::make_unique<Recording<MomentumAgent>>(2, "momentum", "XYZ",
        MomentumAgentConfig{.wakeInterval = 17, .initialWakeMeanDelay = 12});
    auto* mom = momentum.get();
    momentum->setTradingMarkets({"A"});
    momentum->setSubscribedMarkets({"A"});
    simulation.addAgent(std::move(momentum));
    simulation.run();
    auto expectedRng = mm->startupRng;
    auto initial = std::max<Timestamp>(1, static_cast<Timestamp>(std::ceil(
        std::exponential_distribution<double>(1.0 / 10)(expectedRng))));
    std::vector<Timestamp> expected;
    for (auto time = initial; time <= 100; time += 13) expected.push_back(time);
    require(mm->wakes == expected, "MM must use configured exponential initial/fixed recurring outer model");
    auto momentumRng = mom->startupRng;
    (void)std::uniform_int_distribution<Quantity>(1, 9)(momentumRng);
    initial = std::max<Timestamp>(1, static_cast<Timestamp>(std::ceil(
        std::exponential_distribution<double>(1.0 / 12)(momentumRng))));
    expected.clear();
    for (auto time = initial; time <= 100; time += 17) expected.push_back(time);
    require(mom->wakes == expected, "MomentumAgent timing and quantity-before-delay RNG ordering changed");
    bool locked = false;
    try { mm->setWakeModel(nullptr); } catch (const std::logic_error&) { locked = true; }
    require(locked, "wake attachment must be immutable after startup");

    MarketOrchestrator oneShotSimulation(simulationConfig());
    auto noise = std::make_unique<Recording<NoiseAgent>>(3, "noise", "XYZ");
    auto* n = noise.get();
    noise->setTradingMarkets({"A"});
    noise->setWakeModel(std::make_unique<WakeModel>(std::make_unique<FixedWakeDelay>(9)));
    oneShotSimulation.addAgent(std::move(noise));
    oneShotSimulation.run();
    require(n->wakes == std::vector<Timestamp>{9} && n->activationTime() == 9,
        "NoiseAgent must use custom one-shot outer wake model");

    MarketOrchestrator overflowSimulation(simulationConfig());
    auto never = std::make_unique<Recording<MarketMakerAgent>>(4, "never", "XYZ");
    auto* neverPtr = never.get();
    never->setTradingMarkets({"A"});
    never->setSubscribedMarkets({"A"});
    never->setWakeModel(std::make_unique<WakeModel>(
        std::make_unique<FixedWakeDelay>(std::numeric_limits<Timestamp>::max())));
    overflowSimulation.addAgent(std::move(never));
    overflowSimulation.run();
    require(neverPtr->wakes.empty(), "activation beyond session must not be queued");
}

void otherTraderIntegration()
{
    MarketOrchestrator simulation(simulationConfig(50));
    auto zi = std::make_unique<Recording<ZeroIntelligenceAgent>>(
        1, "zi", "XYZ", std::make_unique<AgentValuation>());
    auto hbl = std::make_unique<Recording<HeuristicBeliefLearningAgent>>(
        2, "hbl", "XYZ", std::make_unique<AgentValuation>());
    auto value = std::make_unique<Recording<ValueAgent>>(3, "value", "XYZ", ValueAgentConfig{});
    ZipAgentConfig zipConfig;
    zipConfig.id = 4;
    zipConfig.name = "zip";
    zipConfig.symbol = "XYZ";
    auto zip = std::make_unique<Recording<ZipAgent>>(zipConfig);
    auto* z = zi.get();
    auto* h = hbl.get();
    auto* v = value.get();
    auto* p = zip.get();
    const auto configure = [](TradingAgent& agent) {
        agent.setTradingMarkets({"A"});
        agent.setSubscribedMarkets({"A"});
        agent.setWakeModel(std::make_unique<WakeModel>(std::make_unique<FixedWakeDelay>(5),
            std::make_unique<FixedWakeDelay>(11)));
    };
    configure(*zi); configure(*hbl); configure(*value); configure(*zip);
    require(z->wakeModel() != h->wakeModel() && h->wakeModel() != v->wakeModel(),
        "traders must independently own their components");
    simulation.addAgent(std::move(zi));
    simulation.addAgent(std::move(hbl));
    simulation.addAgent(std::move(value));
    simulation.addAgent(std::move(zip));
    simulation.run();
    const std::vector<Timestamp> expected{5, 16, 27, 38, 49};
    require(z->wakes == expected && h->wakes == expected && v->wakes == expected && p->wakes == expected,
        "ZI/HBL/Value/ZIP must use injected outer component rather than legacy config fields");
}
}

int main()
{
    try {
        explicitSymbolRequirements();
        scheduleSamplingParity();
        invalidConfigurationIsRejected();
        policyCases();
        agentIntegration();
        otherTraderIntegration();
        std::cout << "Wake model tests passed (delay/RNG parity and agent integration)\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
