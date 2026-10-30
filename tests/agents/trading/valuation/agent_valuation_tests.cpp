#include "lobex/agents.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace lobex;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Exception = std::invalid_argument, class Function>
void rejects(Function function)
{
    try { function(); } catch (const Exception&) { return; }
    throw std::runtime_error("expected valuation exception");
}

template<class T> concept HasEstimatorForwarder = requires(T& agent) {
    agent.setFundamentalEstimator("XYZ", std::unique_ptr<FundamentalEstimator>{}, FundamentalForecastPolicy{});
};
template<class T> concept HasPrivateForwarder = requires(T& agent) {
    agent.setPrivateValueConfig(PrivateValueConfig{});
};
static_assert(!HasEstimatorForwarder<TradingAgent> && !HasPrivateForwarder<TradingAgent>);
static_assert(!HasPrivateForwarder<ZeroIntelligenceAgent> && !HasPrivateForwarder<HeuristicBeliefLearningAgent>);

class Probe final : public TradingAgent {
public:
    Probe(AgentId id) : TradingAgent(id, "probe", "test") {}
    using TradingAgent::observeFundamentalValue;
    using TradingAgent::observedEconomicUnitValue;
    using TradingAgent::economicSurplusUnitValue;
    using BaseAgent::rng;
    void wake(Timestamp) override {}
};

class CountingOracle final : public Oracle {
public:
    CountingOracle() { reportFundamental("XYZ", 0, 100); }
    mutable unsigned observations{}, fundamentals{};
    bool supportsSymbol(const Symbol&) const noexcept override { return true; }
    std::optional<Price> fundamentalValue(const Symbol&, Timestamp) const override
    { ++fundamentals; return 100; }
    std::optional<Price> observedPrice(const Symbol&, Timestamp, AgentId, std::mt19937_64&) const override
    { ++observations; return 120; }
};

void optional_preferences_and_seeded_initialization()
{
    AgentValuation empty;
    std::mt19937_64 actual(8817), expected(8817);
    empty.initialize(actual);
    require(!empty.privateValueSchedule() && empty.privateValues().empty() && actual == expected,
        "absent preferences must allocate no schedule and draw no randomness");
    require(empty.reservationValue(0, 0, Side::Buy, 1) == 0 &&
            empty.observeFundamentalValue("XYZ", 10, 0, 100) == 0,
        "raw fundamental observations must retain zero values");

    for (Quantity lot : {Quantity{1}, Quantity{100}}) {
        const PrivateValueConfig config{.enabled = true, .maxPosition = static_cast<Position>(10 * lot),
            .variance = 50000.0, .lotSize = lot};
        AgentValuation component;
        component.setPrivateValueConfig(config);
        PrivateValueSchedule reference(config);
        actual.seed(8817); expected.seed(8817);
        component.initialize(actual); reference.initialize(expected);
        require(actual == expected && component.privateValues() == reference.values(),
            "component initialization must preserve the existing draws, ordering and lot scaling");
        const auto before = actual;
        component.initialize(actual);
        for (Position inventory = -12; inventory <= 12; ++inventory) {
            const auto position = inventory * static_cast<Position>(lot);
            for (auto side : {Side::Buy, Side::Sell}) {
                const auto marginal = reference.valueForTrade(position, side, lot);
                const auto value = static_cast<Price>(std::max<Cash>(1,
                    std::llround(1000.0 + static_cast<double>(marginal) / static_cast<double>(lot))));
                require(component.reservationValue(1000, position, side, lot) == value &&
                        component.privateValueForTrade(position, side, lot) == marginal &&
                        component.privateValueAtPosition(position) == reference.valueAtPosition(position),
                    "reservation and cumulative utility must use the unchanged private-value mathematics");
            }
        }
        require(actual == before, "initialization and read-only valuation must not redraw preferences");
    }
    AgentValuation disabled;
    disabled.setPrivateValueConfig({.enabled = false});
    actual.seed(99); expected.seed(99); disabled.initialize(actual);
    require(actual == expected && disabled.privateValues().empty() &&
            disabled.reservationValue(0, 0, Side::Buy, 1) == 1,
        "explicitly disabled legacy private-value presets must retain their positive reservation floor");
}

void estimator_mapping_and_read_only_reservations()
{
    const MeanRevertingFundamentalModel model{.mean = 100, .reversionRate = 0.1,
        .shockVariance = 4, .observationVariance = 9, .initialMean = 110};
    for (const auto policy : {FundamentalForecastPolicy::current(),
             FundamentalForecastPolicy::rolling(3), FundamentalForecastPolicy::terminal()}) {
        AgentValuation component;
        component.setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(model), policy);
        MeanRevertingFundamentalEstimator reference(model);
        for (Timestamp time : {Timestamp{2}, Timestamp{7}, Timestamp{10}, Timestamp{15}}) {
            reference.observe(time, 120);
            const auto target = policy.mode == FundamentalForecastMode::Current ? time
                : policy.mode == FundamentalForecastMode::Rolling ? time + 3 : std::max<Timestamp>(time, 10);
            const auto expected = static_cast<Price>(std::llround(std::max(1.0, reference.forecast(target).mean)));
            require(component.observeFundamentalValue("XYZ", time, 120, 10) == expected,
                "current, rolling, terminal and late-settlement forecasts must be unchanged");
            const auto posterior = component.fundamentalEstimator("XYZ")->posterior();
            require(posterior.mean == reference.posterior().mean && posterior.variance == reference.posterior().variance,
                "moving estimator ownership must preserve its exact posterior");
            (void)component.reservationValue(expected, 0, Side::Buy, 1);
            (void)component.reservationValue(expected, 0, Side::Sell, 2);
            require(component.fundamentalEstimator("XYZ")->posterior().mean == posterior.mean &&
                    component.fundamentalEstimator("XYZ")->posterior().timestamp == time &&
                    component.fundamentalForecastPolicy("XYZ") == policy,
                "trade comparisons must not update beliefs or change forecast policies");
        }
        require(!component.fundamentalEstimator("OTHER") && !component.fundamentalForecastPolicy("OTHER"),
            "estimator state must remain symbol scoped");
    }
    AgentValuation component;
    rejects([&] { component.setFundamentalEstimator("XYZ", nullptr, {}); });
    rejects([&] { component.setFundamentalEstimator("", std::make_unique<MeanRevertingFundamentalEstimator>(model), {}); });
    rejects([&] { component.setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(model),
        FundamentalForecastPolicy::rolling(0)); });
    component.setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(model),
        FundamentalForecastPolicy::terminal());
    rejects<std::runtime_error>([&] { (void)component.observeFundamentalValue("XYZ", 1, 120,
        std::numeric_limits<Timestamp>::max()); });
    component.setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(model),
        FundamentalForecastPolicy::rolling(std::numeric_limits<Timestamp>::max()));
    rejects<std::overflow_error>([&] { (void)component.observeFundamentalValue("XYZ", 1, 120, 20); });
}

void combined_models_are_individual_and_symbol_scoped()
{
    const MeanRevertingFundamentalModel model{.mean = 100, .reversionRate = 0.1,
        .shockVariance = 4, .observationVariance = 9, .initialMean = 100};
    AgentValuation first, second;
    first.setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(model), {});
    first.setFundamentalEstimator("OTHER", std::make_unique<MeanRevertingFundamentalEstimator>(model), {});
    second.setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(model), {});
    first.setPrivateValueConfig({.enabled = true, .maxPosition = 3, .variance = 100});
    std::mt19937_64 random(42);
    first.initialize(random);
    const auto belief = first.observeFundamentalValue("XYZ", 5, 120, 10);
    const auto before = random;
    const auto posterior = first.fundamentalEstimator("XYZ")->posterior();
    const auto marginal = first.privateValueForTrade(1, Side::Buy, 2);
    require(first.reservationValue(belief, 1, Side::Buy, 2) == static_cast<Price>(
                std::max<Cash>(1, std::llround(static_cast<double>(belief) + static_cast<double>(marginal) / 2.0))),
        "reservation values must combine the configured belief and proposed trade preferences");
    require(random == before && first.fundamentalEstimator("XYZ")->posterior().mean == posterior.mean &&
            first.fundamentalEstimator("OTHER")->posterior().timestamp == 0 &&
            second.fundamentalEstimator("XYZ")->posterior().timestamp == 0 &&
            !second.privateValueSchedule(),
        "agents and symbols must own independent beliefs and preferences, never shared population state");
}

void trader_state_accounting_and_recording()
{
    const auto root = std::filesystem::current_path() / "agent_valuation_test_output";
    std::filesystem::remove_all(root);
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{root};
    MarketSimulationConfig config;
    config.kernel.stopTime = 10;
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {
        .symbols = {"XYZ"}, .routing = {}, .history = {}}}};
    const auto oracle = std::make_shared<CountingOracle>();
    config.oracle = oracle;
    config.recording = {.enabled = true, .outputDirectory = root};
    MarketOrchestrator simulation(config);
    auto agent = std::make_unique<Probe>(1);
    auto* probe = agent.get();
    auto valuation = std::make_unique<AgentValuation>();
    valuation->setPrivateValueConfig({.enabled = true, .maxPosition = 3, .variance = 100});
    probe->setValuation(std::move(valuation));
    probe->setTradingMarkets({"A"});
    simulation.addAgent(std::move(agent));
    simulation.runUntil(0);
    require(probe->valuation()->privateValues().size() == 6, "TradingAgent startup must initialize attached preferences");
    const auto observed = probe->observedEconomicUnitValue("XYZ", Side::Buy, 1, 0);
    require(observed == probe->valuation()->reservationValue(120, probe->holdings("XYZ"), Side::Buy, 1) &&
            oracle->observations == 1,
        "shared orchestration must obtain exactly one observation and supply actual inventory");
    const auto before = probe->rng();
    for (Position inventory = -5; inventory <= 5; ++inventory) {
        const auto accounting = probe->valuePortfolio(inventory, probe->startingCash() - inventory * 100, 100);
        require(accounting.markedPnl == 0 && accounting.economicSurplus ==
                probe->valuation()->privateValueAtPosition(inventory),
            "portfolio accounting must use the supplied mark and private utility, not subjective beliefs");
    }
    require(probe->rng() == before && oracle->observations == 1,
        "reporting must not consume randomness or obtain new observations");
    const auto trueValue = probe->economicSurplusUnitValue("XYZ", Side::Buy, 1, 0);
    const auto expected = static_cast<Price>(std::max<Cash>(1, 100 + probe->valuation()->privateValueForTrade(0, Side::Buy, 1)));
    require(trueValue == expected && oracle->observations == 1 && oracle->fundamentals == 1,
        "economic accounting must query the required fundamental truth");
    rejects<std::logic_error>([&] { probe->setValuation(nullptr); });
    simulation.run();
    std::ifstream input(root / "private_values.csv");
    unsigned lines{}; std::string line;
    while (std::getline(input, line)) ++lines;
    require(lines == 7, "an ordinary TradingAgent must supply its initialized private values to recording");
}

void default_agent_components()
{
    NoiseAgent noise(1, "noise", "XYZ");
    require(!noise.valuation(), "noise must remain valuation-free");
    auto preferences = [] {
        auto value = std::make_unique<AgentValuation>();
        value->setPrivateValueConfig(PrivateValueConfig{.enabled = true});
        return value;
    };
    auto configured = preferences();
    const auto* owned = configured.get();
    ZeroIntelligenceAgent zi(2, "zi", "XYZ", std::move(configured));
    ZeroIntelligenceAgent fzi(3, "fzi", "XYZ", std::make_unique<AgentValuation>());
    HeuristicBeliefLearningAgent hbl(4, "hbl", "XYZ", preferences());
    HeuristicBeliefLearningAgent fhbl(5, "fhbl", "XYZ", std::make_unique<AgentValuation>());
    require(zi.valuation() == owned, "constructor must retain the configured component");
    require(zi.valuation()->privateValueConfig().enabled && hbl.valuation()->privateValueConfig().enabled &&
            !fzi.valuation()->privateValueSchedule() && !fhbl.valuation()->privateValueSchedule(),
        "both strategies must support explicit preferences or fundamental-only valuation");
    require(zi.type() == fzi.type() && hbl.type() == fhbl.type(), "valuation must not create different strategy types");
    rejects<std::invalid_argument>([] { ZeroIntelligenceAgent invalid(9, "invalid", "XYZ", nullptr); });
    rejects<std::invalid_argument>([] { HeuristicBeliefLearningAgent invalid(9, "invalid", "XYZ", nullptr); });
    const TradingAgent& constZi = zi;
    require(constZi.valuation() == zi.valuation(), "const access must expose the same owned component");
}
}

int main()
{
    optional_preferences_and_seeded_initialization();
    estimator_mapping_and_read_only_reservations();
    combined_models_are_individual_and_symbol_scoped();
    trader_state_accounting_and_recording();
    default_agent_components();
    std::cout << "Agent valuation tests passed\n";
}
