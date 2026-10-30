#include "lobex/oracles.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace lobex;

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

template<class Function>
void requireInvalid(Function&& function, const std::string& message)
{
    try {
        function();
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, message);
}

double correlation(const std::vector<double>& first, const std::vector<double>& second)
{
    require(first.size() == second.size() && first.size() > 1, "correlation requires paired samples");
    double firstMean{}, secondMean{};
    for (std::size_t index = 0; index < first.size(); ++index) {
        firstMean += first[index];
        secondMean += second[index];
    }
    firstMean /= static_cast<double>(first.size());
    secondMean /= static_cast<double>(second.size());
    double covariance{}, firstVariance{}, secondVariance{};
    for (std::size_t index = 0; index < first.size(); ++index) {
        const auto firstDeviation = first[index] - firstMean;
        const auto secondDeviation = second[index] - secondMean;
        covariance += firstDeviation * secondDeviation;
        firstVariance += firstDeviation * firstDeviation;
        secondVariance += secondDeviation * secondDeviation;
    }
    return covariance / std::sqrt(firstVariance * secondVariance);
}

OrnsteinUhlenbeckOracleConfig correlatedConfig(double value, std::uint64_t seed)
{
    return {
        .assets = {
            {.symbol = "A", .initialPrice = 1'000'000, .meanPrice = 1'000'000,
                .meanReversionRate = 0.0, .diffusionVolatility = 100.0,
                .observationVariance = 9.0},
            {.symbol = "B", .initialPrice = 1'000'000, .meanPrice = 1'000'000,
                .meanReversionRate = 0.0, .diffusionVolatility = 100.0,
                .observationVariance = 9.0},
        },
        .diffusionCorrelation = {{1.0, value}, {value, 1.0}},
        .seed = seed,
    };
}

void scalar_oracle_delegation_preserves_paths_and_models()
{
    const OrnsteinUhlenbeckProcessConfig config{
        .initialPrice = 10'000,
        .meanPrice = 9'500,
        .meanReversionRate = 0.02,
        .diffusionVolatility = 4.0,
        .megashockArrivalRate = 0.1,
        .megashockMean = 20.0,
        .megashockVariance = 5.0,
        .observationVariance = 25.0,
        .seed = 71,
    };
    OrnsteinUhlenbeckOracle direct("XYZ", config);
    auto delegated = std::make_shared<OrnsteinUhlenbeckOracle>("XYZ", config);
    MarketOracle market;
    market.addOracle("XYZ", delegated);
    for (Timestamp timestamp = 0; timestamp <= 256; ++timestamp) {
        require(market.fundamentalValue("XYZ", timestamp) == direct.fundamentalValue("XYZ", timestamp),
            "MarketOracle delegation changed the existing OU path");
    }
    const auto directModel = direct.meanRevertingModel("XYZ");
    const auto delegatedModel = market.meanRevertingModel("XYZ");
    require(directModel && delegatedModel && directModel->mean == delegatedModel->mean &&
            directModel->reversionRate == delegatedModel->reversionRate &&
            directModel->shockVariance == delegatedModel->shockVariance &&
            directModel->observationVariance == delegatedModel->observationVariance &&
            directModel->initialMean == delegatedModel->initialMean,
        "MarketOracle delegation changed mean-reverting model metadata");
    std::mt19937_64 directCaller(1), delegatedCaller(1);
    require(market.observedPrice("XYZ", 256, 17, delegatedCaller) ==
            direct.observedPrice("XYZ", 256, 17, directCaller),
        "MarketOracle delegation changed the existing observation stream");
}

void stochastic_delegation_preserves_paths_and_models()
{
    const StochasticFundamentalOracleConfig config{
        .initialPrice = 8'000,
        .meanPrice = 7'500,
        .reversionRate = 0.03,
        .shockVariance = 16.0,
        .shockProbability = 1.0,
        .observationVariance = 9.0,
        .seed = 83,
    };
    StochasticFundamentalOracle direct("XYZ", config);
    auto delegated = std::make_shared<StochasticFundamentalOracle>("XYZ", config);
    MarketOracle market;
    market.addOracle("XYZ", delegated);
    for (Timestamp timestamp = 0; timestamp <= 256; ++timestamp) {
        require(market.fundamentalValue("XYZ", timestamp) == direct.fundamentalValue("XYZ", timestamp),
            "MarketOracle delegation changed the existing stochastic mean-reverting path");
    }
    const auto directModel = direct.meanRevertingModel("XYZ");
    const auto delegatedModel = market.meanRevertingModel("XYZ");
    require(directModel && delegatedModel && directModel->mean == delegatedModel->mean &&
            directModel->reversionRate == delegatedModel->reversionRate &&
            directModel->shockVariance == delegatedModel->shockVariance &&
            directModel->observationVariance == delegatedModel->observationVariance &&
            directModel->initialMean == delegatedModel->initialMean,
        "MarketOracle delegation changed stochastic mean-reverting model metadata");
}

void unrelated_assets_are_isolated()
{
    const OrnsteinUhlenbeckProcessConfig firstConfig{
        .initialPrice = 10'000, .meanPrice = 10'000, .meanReversionRate = 0.01,
        .diffusionVolatility = 5.0, .observationVariance = 0.0, .seed = 11,
    };
    const OrnsteinUhlenbeckProcessConfig secondConfig{
        .initialPrice = 20'000, .meanPrice = 20'000, .meanReversionRate = 0.03,
        .diffusionVolatility = 8.0, .observationVariance = 0.0, .seed = 22,
    };
    auto first = std::make_shared<OrnsteinUhlenbeckOracle>("FIRST", firstConfig);
    auto second = std::make_shared<OrnsteinUhlenbeckOracle>("SECOND", secondConfig);
    OrnsteinUhlenbeckOracle firstReference("FIRST", firstConfig);
    OrnsteinUhlenbeckOracle secondReference("SECOND", secondConfig);
    MarketOracle market;
    market.addOracle("FIRST", first);
    market.addOracle("SECOND", second);
    for (Timestamp timestamp = 1; timestamp <= 512; ++timestamp) {
        require(market.fundamentalValue("SECOND", timestamp) ==
                secondReference.fundamentalValue("SECOND", timestamp),
            "the first unrelated process perturbed the second path");
        require(market.fundamentalValue("FIRST", timestamp) ==
                firstReference.fundamentalValue("FIRST", timestamp),
            "the second unrelated process perturbed the first path");
    }
    require(market.symbols() == Symbols({"FIRST", "SECOND"}),
        "MarketOracle symbols must be unique and sorted");
    require(!market.fundamentalValue("UNKNOWN", 0) && !market.supportsSymbol("UNKNOWN"),
        "MarketOracle must reject unregistered symbols");
}

void correlated_assets_are_atomic_and_reproducible()
{
    auto firstSource = std::make_shared<OrnsteinUhlenbeckOracle>(correlatedConfig(0.8, 31));
    auto secondSource = std::make_shared<OrnsteinUhlenbeckOracle>(correlatedConfig(0.8, 31));
    MarketOracle first;
    MarketOracle second;
    first.addOracle(Symbols{"A", "B"}, firstSource);
    second.addOracle(Symbols{"A", "B"}, secondSource);
    std::vector<double> firstChanges;
    std::vector<double> secondChanges;
    auto previousA = *first.fundamentalValue("A", 0);
    auto previousB = *first.fundamentalValue("B", 0);
    for (Timestamp timestamp = 1; timestamp <= 5'000; ++timestamp) {
        const auto valueA = *first.fundamentalValue("A", timestamp);
        const auto valueB = *first.fundamentalValue("B", timestamp);
        require(second.fundamentalValue("B", timestamp) == valueB &&
                second.fundamentalValue("A", timestamp) == valueA,
            "related paths changed with symbol query order");
        firstChanges.push_back(static_cast<double>(valueA - previousA));
        secondChanges.push_back(static_cast<double>(valueB - previousB));
        previousA = valueA;
        previousB = valueB;
    }
    const auto realized = correlation(firstChanges, secondChanges);
    require(realized > 0.76 && realized < 0.84,
        "related fundamentals did not reproduce the configured innovation correlation");
    const auto model = first.meanRevertingModel("A");
    require(model && model->mean == 1'000'000.0 && model->shockVariance == 10'000.0 &&
            model->observationVariance == 9.0,
        "correlated OU did not expose compatible mean-reverting metadata");
}

void zero_correlation_behaves_as_unrelated_innovations()
{
    auto config = correlatedConfig(0.0, 47);
    config.diffusionCorrelation.clear();
    OrnsteinUhlenbeckOracle oracle(std::move(config));
    std::vector<double> firstChanges;
    std::vector<double> secondChanges;
    auto previousA = *oracle.fundamentalValue("A", 0);
    auto previousB = *oracle.fundamentalValue("B", 0);
    for (Timestamp timestamp = 1; timestamp <= 5'000; ++timestamp) {
        const auto valueA = *oracle.fundamentalValue("A", timestamp);
        const auto valueB = *oracle.fundamentalValue("B", timestamp);
        firstChanges.push_back(static_cast<double>(valueA - previousA));
        secondChanges.push_back(static_cast<double>(valueB - previousB));
        previousA = valueA;
        previousB = valueB;
    }
    require(std::abs(correlation(firstChanges, secondChanges)) < 0.05,
        "zero innovation correlation produced materially related fundamentals");
}

void recording_and_observation_streams_are_forwarded()
{
    auto source = std::make_shared<OrnsteinUhlenbeckOracle>(correlatedConfig(0.5, 59));
    MarketOracle market;
    market.addOracle(Symbols{"A", "B"}, source);
    std::vector<FundamentalRecord> records;
    market.attachRecording(&records, [&](const FundamentalRecord& record) { records.push_back(record); });
    require(records.size() == 2, "MarketOracle recording did not expose every initial fundamental");
    (void)market.fundamentalValue("A", 10);
    require(records.size() == 4 && records[2].timestamp == 10 && records[3].timestamp == 10,
        "MarketOracle recording did not forward an atomic related update");
    OrnsteinUhlenbeckOracle isolated(correlatedConfig(0.5, 59));
    std::mt19937_64 firstCaller(1), secondCaller(1);
    require(market.observedPrice("A", 10, 7, firstCaller) ==
            isolated.observedPrice("A", 10, 7, secondCaller),
        "MarketOracle changed correlated-oracle observation streams");
    OrnsteinUhlenbeckOracle interleaved(correlatedConfig(0.5, 61));
    OrnsteinUhlenbeckOracle observationReference(correlatedConfig(0.5, 61));
    std::mt19937_64 unused(1);
    for (Timestamp timestamp = 1; timestamp <= 100; ++timestamp) {
        const auto expected = observationReference.observedPrice("A", timestamp, 7, unused);
        const auto actual = interleaved.observedPrice("A", timestamp, 7, unused);
        (void)interleaved.observedPrice("A", timestamp, 8, unused);
        (void)interleaved.observedPrice("B", timestamp, 7, unused);
        require(actual == expected,
            "another symbol or agent perturbed a correlated-oracle observation stream");
    }
    market.detachRecording(&records);
}

void invalid_registrations_and_correlations_are_rejected()
{
    requireInvalid([] {
        MarketOracle market;
        market.addOracle("", std::make_shared<ConstantOracle>("XYZ", 100));
    }, "empty MarketOracle symbols must be rejected");
    requireInvalid([] {
        MarketOracle market;
        market.addOracle("OTHER", std::make_shared<ConstantOracle>("XYZ", 100));
    }, "MarketOracle source and registration symbols must agree");
    requireInvalid([] {
        MarketOracle market;
        auto source = std::make_shared<OrnsteinUhlenbeckOracle>(correlatedConfig(0.5, 1));
        market.addOracle(Symbols{"A", "A"}, source);
    }, "duplicate symbols in one MarketOracle registration must be rejected");
    requireInvalid([] {
        auto config = correlatedConfig(0.5, 1);
        config.diffusionCorrelation = {{1.0, 1.1}, {1.1, 1.0}};
        OrnsteinUhlenbeckOracle oracle(std::move(config));
    }, "invalid correlation coefficients must be rejected");
    requireInvalid([] {
        auto config = correlatedConfig(0.5, 1);
        config.diffusionCorrelation = {{1.0, 0.5}, {0.4, 1.0}};
        OrnsteinUhlenbeckOracle oracle(std::move(config));
    }, "asymmetric correlation matrices must be rejected");
    requireInvalid([] {
        auto config = correlatedConfig(0.5, 1);
        config.assets.push_back({.symbol = "C"});
        config.diffusionCorrelation = {
            {1.0, 0.9, 0.9},
            {0.9, 1.0, -0.9},
            {0.9, -0.9, 1.0},
        };
        OrnsteinUhlenbeckOracle oracle(std::move(config));
    }, "non-positive-semidefinite correlation matrices must be rejected");
}

void orchestrator_validates_every_listed_asset()
{
    auto oracle = std::make_shared<MarketOracle>();
    oracle->addOracle("A", std::make_shared<ConstantOracle>("A", 100, 0));
    oracle->addOracle("B", std::make_shared<ConstantOracle>("B", 200, 0));
    MarketSimulationConfig config;
    config.oracle = oracle;
    config.markets = {
        {.id = "FIRST", .exchangeId = 100, .exchange = {.symbols = {"A", "B"}}},
        {.id = "SECOND", .exchangeId = 101, .exchange = {.symbols = {"A", "B"}}},
    };
    MarketOrchestrator simulation(config);
    require(simulation.marketIds() == std::vector<MarketId>({"FIRST", "SECOND"}),
        "multiple assets could not be configured on multiple venues");
    config.markets[1].exchange.symbols.push_back("UNKNOWN");
    requireInvalid([&] { MarketOrchestrator invalid(config); },
        "the orchestrator must reject exchange symbols missing from MarketOracle");
}

void writePaths(const std::string& path)
{
    MarketOracle market;
    market.addOracle("UNRELATED_A", std::make_shared<OrnsteinUhlenbeckOracle>(
        "UNRELATED_A", OrnsteinUhlenbeckProcessConfig{
            .initialPrice = 10'000, .meanPrice = 10'000, .meanReversionRate = 0.02,
            .diffusionVolatility = 20.0, .observationVariance = 0.0, .seed = 101,
        }));
    market.addOracle("UNRELATED_B", std::make_shared<OrnsteinUhlenbeckOracle>(
        "UNRELATED_B", OrnsteinUhlenbeckProcessConfig{
            .initialPrice = 10'000, .meanPrice = 10'000, .meanReversionRate = 0.02,
            .diffusionVolatility = 20.0, .observationVariance = 0.0, .seed = 202,
        }));
    auto related = std::make_shared<OrnsteinUhlenbeckOracle>(
        OrnsteinUhlenbeckOracleConfig{
            .assets = {
                {.symbol = "RELATED_A", .initialPrice = 10'000, .meanPrice = 10'000,
                    .meanReversionRate = 0.02, .diffusionVolatility = 20.0,
                    .observationVariance = 0.0},
                {.symbol = "RELATED_B", .initialPrice = 10'000, .meanPrice = 10'000,
                    .meanReversionRate = 0.02, .diffusionVolatility = 20.0,
                    .observationVariance = 0.0},
            },
            .diffusionCorrelation = {{1.0, 0.85}, {0.85, 1.0}},
            .seed = 303,
        });
    market.addOracle(Symbols{"RELATED_A", "RELATED_B"}, related);
    std::ofstream output(path);
    if (!output) throw std::runtime_error("could not open path output");
    output << "timestamp,unrelated_a,unrelated_b,related_a,related_b\n";
    for (Timestamp timestamp = 0; timestamp <= 500; ++timestamp) {
        output << timestamp << ','
               << *market.fundamentalValue("UNRELATED_A", timestamp) << ','
               << *market.fundamentalValue("UNRELATED_B", timestamp) << ','
               << *market.fundamentalValue("RELATED_A", timestamp) << ','
               << *market.fundamentalValue("RELATED_B", timestamp) << '\n';
    }
}

}

int main(int argc, char** argv)
{
    scalar_oracle_delegation_preserves_paths_and_models();
    stochastic_delegation_preserves_paths_and_models();
    unrelated_assets_are_isolated();
    correlated_assets_are_atomic_and_reproducible();
    zero_correlation_behaves_as_unrelated_innovations();
    recording_and_observation_streams_are_forwarded();
    invalid_registrations_and_correlations_are_rejected();
    orchestrator_validates_every_listed_asset();
    if (argc == 3 && std::string(argv[1]) == "--write-paths") writePaths(argv[2]);
    std::cout << "market oracle tests passed\n";
}
