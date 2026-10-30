#include "lobex/oracle/ornstein_uhlenbeck_oracle.hpp"
#include "tick_ou_reference.hpp"
#include "lobex/agents/trading/strategies/value_agent.hpp"
#include "lobex/kernel/market_orchestrator.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <sstream>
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

OrnsteinUhlenbeckProcessConfig plainConfig(const OrnsteinUhlenbeckProcessConfig& config)
{
    return {
        .initialPrice = config.initialPrice, .meanPrice = config.meanPrice,
        .meanReversionRate = config.meanReversionRate,
        .diffusionVolatility = config.diffusionVolatility,
        .observationVariance = config.observationVariance, .seed = config.seed,
    };
}

void every_tick_matches_dense_exactly()
{
    for (const auto rate : {0.0, 0.02}) {
        for (const auto intensity : {0.0, 0.5}) {
            for (std::uint64_t seed = 1; seed <= 12; ++seed) {
                const OrnsteinUhlenbeckProcessConfig config{
                    .initialPrice = 10'000, .meanPrice = 10'000,
                    .meanReversionRate = rate, .diffusionVolatility = 4.0,
                    .megashockArrivalRate = intensity, .megashockMean = 20.0,
                    .megashockVariance = 5.0, .observationVariance = 25.0, .seed = seed,
                };
                TickOuReference plain("XYZ", plainConfig(config));
                TickOuReference dense("XYZ", config);
                OrnsteinUhlenbeckOracle direct("XYZ", config);
                std::mt19937_64 unused(55);
                for (Timestamp time = 0; time <= 128; ++time) {
                    require(direct.fundamentalValue("XYZ", time) == dense.fundamentalValue("XYZ", time),
                        "every-tick OU values must exactly match dense OU-megashock values");
                    require(direct.megashockCount() == dense.megashockCount(),
                        "every-tick shock counts must exactly match dense counts");
                    if (intensity == 0.0) {
                        require(direct.fundamentalValue("XYZ", time) == plain.fundamentalValue("XYZ", time),
                            "disabled shocks must exactly match dense plain OU every tick");
                    }
                    for (const auto agent : {AgentId{10}, AgentId{20}}) {
                        require(direct.observedPrice("XYZ", time, agent, unused) ==
                                dense.observedPrice("XYZ", time, agent, unused),
                            "every-tick agent observations must preserve dense noise streams");
                    }
                    require(direct.fundamentalValue("XYZ", time) == dense.fundamentalValue("XYZ", time),
                        "observation noise must not advance process randomness at the same time");
                }
                const auto a = direct.meanRevertingModel("XYZ");
                const auto b = dense.meanRevertingModel("XYZ");
                require(a && b && a->mean == b->mean && a->reversionRate == b->reversionRate &&
                        a->shockVariance == b->shockVariance && a->observationVariance == b->observationVariance &&
                        a->initialMean == b->initialMean,
                    "OU estimator parameters must exactly match dense estimator parameters");
            }
        }
    }
    std::cout << "Exact every-tick comparison: 48 seeded paths, 129 timestamps each, two observer streams\n";
}

void elapsed_queries_are_seeded_and_agent_noise_is_isolated()
{
    for (const auto intensity : {0.0, 0.1}) {
        const OrnsteinUhlenbeckProcessConfig config{
            .initialPrice = 10'000, .meanPrice = 10'000,
            .meanReversionRate = 0.02, .diffusionVolatility = 4.0,
            .megashockArrivalRate = intensity, .megashockMean = 20.0,
            .megashockVariance = 5.0, .observationVariance = 100.0, .seed = 91,
        };
        OrnsteinUhlenbeckOracle first("XYZ", config), second("XYZ", config);
        OrnsteinUhlenbeckOracle isolated("XYZ", config);
        std::mt19937_64 firstCaller(1), secondCaller(987);
        for (const auto time : {Timestamp{0}, Timestamp{1}, Timestamp{7}, Timestamp{200}, Timestamp{10'000}}) {
            const auto value = first.fundamentalValue("XYZ", time);
            require(value == second.fundamentalValue("XYZ", time),
                "identical seeds and elapsed-time query schedules must reproduce endpoints");
            for (int observation = 0; observation < 5; ++observation) {
                const auto a = first.observedPrice("XYZ", time, 10, firstCaller);
                (void)first.observedPrice("XYZ", time, 20, firstCaller);
                const auto b = isolated.observedPrice("XYZ", time, 10, secondCaller);
                require(a == b, "interleaved observers must not alter another agent's noise stream");
            }
            require(first.fundamentalValue("XYZ", time) == value &&
                    first.megashockCount() == second.megashockCount(),
                "same-time readings and observation noise must not change process state");
        }
        require(!first.fundamentalValue("UNKNOWN", 0) && !first.meanRevertingModel("UNKNOWN"),
            "unknown symbols must remain absent, even for historical timestamps");
        require(!first.observedPrice("UNKNOWN", 0, 10, firstCaller), "unknown observations must remain absent");
        requireThrows<std::out_of_range>([&] { (void)first.fundamentalValue("XYZ", 7); },
            "past queries must explicitly reject unsupported historical lookup");
        requireThrows<std::out_of_range>([&] { (void)first.observedPrice("XYZ", 7, 10, firstCaller); },
            "past observations must explicitly reject unsupported historical lookup");
        require(first.fundamentalValue("XYZ", 10'000) == second.fundamentalValue("XYZ", 10'000),
            "rejected historical queries must leave current process state unchanged");
    }
}

void deterministic_skips_preserve_unrounded_state()
{
    const OrnsteinUhlenbeckProcessConfig config{
        .initialPrice = 200, .meanPrice = 100, .meanReversionRate = 0.13,
        .diffusionVolatility = 0.0, .observationVariance = 0.0,
    };
    OrnsteinUhlenbeckOracle first("XYZ", config), second("XYZ", config);
    TickOuReference dense("XYZ", plainConfig(config));
    std::mt19937_64 rng(1);
    for (const auto time : {Timestamp{0}, Timestamp{1}, Timestamp{7}, Timestamp{39}, Timestamp{100}}) {
        const auto expected = static_cast<Price>(std::llround(100.0 + 100.0 * std::exp(-0.13 * time)));
        require(first.fundamentalValue("XYZ", time) == expected && dense.fundamentalValue("XYZ", time) == expected,
            "zero-diffusion skipped transitions must follow the same closed form as dense OU");
        require(first.observedPrice("XYZ", time, 1, rng) == expected,
            "zero observation variance must return the true endpoint");
    }
    require(second.fundamentalValue("XYZ", 100) == first.fundamentalValue("XYZ", 100),
        "deterministic intermediate queries must not round the retained state");
    OrnsteinUhlenbeckOracle nonReverting("XYZ", {
        .initialPrice = 200, .meanPrice = 100, .meanReversionRate = 0.0,
        .diffusionVolatility = 0.0, .observationVariance = 0.0,
    });
    require(nonReverting.fundamentalValue("XYZ", 10'000) == 200, "zero-rate deterministic OU must stay constant");
}

struct Moments {
    std::size_t count{};
    double mean{};
    double m2{};
    void add(double value)
    {
        ++count;
        const auto difference = value - mean;
        mean += difference / count;
        m2 += difference * (value - mean);
    }
    double variance() const { return m2 / (count - 1); }
};

void checkMoments(const Moments& samples, double expectedMean, double expectedVariance, const std::string& name)
{


    require(std::abs(samples.mean - expectedMean) < 6.0 * std::sqrt(expectedVariance / samples.count) + 0.05,
        name + " mean must agree with the analytical interval transition");
    require(std::abs(samples.variance() / expectedVariance - 1.0) < 0.08,
        name + " variance must agree with the analytical interval transition");
}

double empiricalCdfDistance(std::vector<double> first, std::vector<double> second)
{
    std::sort(first.begin(), first.end());
    std::sort(second.begin(), second.end());
    std::size_t i{}, j{};
    double distance{};
    while (i < first.size() || j < second.size()) {
        const auto value = i == first.size() ? second[j] : j == second.size() ? first[i]
            : std::min(first[i], second[j]);
        while (i < first.size() && first[i] <= value) ++i;
        while (j < second.size() && second[j] <= value) ++j;
        distance = std::max(distance, std::abs(static_cast<double>(i) / first.size() -
            static_cast<double>(j) / second.size()));
    }
    return distance;
}

void skipped_transitions_match_dense_and_analytical_moments()
{
    constexpr std::size_t trials = 10'000;
    constexpr Timestamp horizon = 64;
    for (const auto rate : {0.0, 0.02}) {
        for (const auto intensity : {0.0, 0.04}) {
            Moments denseValues, directValues, splitValues, directCounts;
            std::vector<double> denseDistribution, directDistribution, splitDistribution;
            for (std::uint64_t seed = 1; seed <= trials; ++seed) {
                const OrnsteinUhlenbeckProcessConfig config{
                    .initialPrice = 100'100, .meanPrice = 100'000,
                    .meanReversionRate = rate, .diffusionVolatility = 4.0,
                    .megashockArrivalRate = intensity, .megashockMean = 10.0,
                    .megashockVariance = 25.0, .observationVariance = 0.0, .seed = seed,
                };
                TickOuReference dense("XYZ", config);
                OrnsteinUhlenbeckOracle direct("XYZ", config), split("XYZ", config);
                const auto denseValue = static_cast<double>(*dense.fundamentalValue("XYZ", horizon));
                const auto directValue = static_cast<double>(*direct.fundamentalValue("XYZ", horizon));
                denseValues.add(denseValue);
                directValues.add(directValue);
                denseDistribution.push_back(denseValue);
                directDistribution.push_back(directValue);
                (void)split.fundamentalValue("XYZ", 17);
                (void)split.fundamentalValue("XYZ", 39);
                const auto splitValue = static_cast<double>(*split.fundamentalValue("XYZ", horizon));
                splitValues.add(splitValue);
                splitDistribution.push_back(splitValue);
                directCounts.add(static_cast<double>(direct.megashockCount()));
            }
            const auto decayIntegral = rate == 0.0 ? static_cast<double>(horizon)
                : -std::expm1(-2.0 * rate * horizon) / (2.0 * rate);
            const auto expectedVariance = (16.0 + intensity * (25.0 + 100.0)) * decayIntegral;
            const auto expectedMean = 100'000.0 + 100.0 * std::exp(-rate * horizon);
            checkMoments(denseValues, expectedMean, expectedVariance, "dense");
            checkMoments(directValues, expectedMean, expectedVariance, "direct interval");
            checkMoments(splitValues, expectedMean, expectedVariance, "split interval");
            const auto directDistance = empiricalCdfDistance(denseDistribution, directDistribution);
            const auto splitDistance = empiricalCdfDistance(denseDistribution, splitDistribution);
            require(directDistance < 0.04 && splitDistance < 0.04,
                "dense and direct-interval endpoint empirical distributions must agree within regression tolerance");
            if (intensity > 0.0) {
                checkMoments(directCounts, intensity * horizon, intensity * horizon, "Poisson shock count");
            } else {
                require(directCounts.mean == 0.0, "zero arrival rate must sample no shocks");
            }
            std::cout << "Moment comparison (n=" << trials << ", rate=" << rate << ", lambda=" << intensity
                      << "): expected variance=" << expectedVariance << ", dense=" << denseValues.variance()
                      << ", direct=" << directValues.variance() << ", split=" << splitValues.variance()
                      << ", mean shifts=" << denseValues.mean - expectedMean << '/' << directValues.mean - expectedMean
                      << '/' << splitValues.mean - expectedMean
                      << ", endpoint CDF distances=" << directDistance << '/' << splitDistance << '\n';
        }
    }
}

void full_day_nanosecond_horizon_and_price_floor()
{
    constexpr Timestamp day = 23'400'000'000'000ULL;
    const auto start = std::chrono::steady_clock::now();
    for (const auto intensity : {0.0, 2.77778e-13}) {
        const OrnsteinUhlenbeckProcessConfig config{
            .initialPrice = 100'000, .meanPrice = 100'000,
            .meanReversionRate = 1.67e-12, .diffusionVolatility = 1e-4,
            .megashockArrivalRate = intensity, .megashockMean = 1'000.0,
            .megashockVariance = 50'000.0, .observationVariance = 0.0, .seed = 73,
        };
        OrnsteinUhlenbeckOracle first("XYZ", config), second("XYZ", config);
        require(first.fundamentalValue("XYZ", day) == second.fundamentalValue("XYZ", day),
            "a full nanosecond trading day must be directly reproducible without a dense path");
        const auto count = first.megashockCount();
        require(first.fundamentalValue("XYZ", day) == second.fundamentalValue("XYZ", day) &&
                first.megashockCount() == count,
            "same-time reads must not resample shocks");
        std::cout << "6.5-hour nanosecond direct query: lambda=" << intensity
                  << ", final=" << *first.fundamentalValue("XYZ", day) << ", shocks=" << count << '\n';
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "Full-day reproducibility checks: " << elapsed << " ms\n";
    OrnsteinUhlenbeckOracle bounded("XYZ", {
        .initialPrice = 0, .meanPrice = 0, .meanReversionRate = 0.0,
        .diffusionVolatility = 1'000.0, .observationVariance = 100'000.0,
    });
    std::mt19937_64 rng(1);
    std::mt19937_64 processReference(1);
    std::seed_seq observationSeed{1U, 0U, 1U, 0U};
    std::mt19937_64 observationReference(observationSeed);
    double previous = 0.0;
    unsigned negativeDraws = 0, zeroObservations = 0;
    for (Timestamp time = 1; time <= 100; ++time) {
        const auto draw = std::normal_distribution<double>(previous, 1'000.0)(processReference);
        if (draw < 0.0) ++negativeDraws;
        previous = std::max(0.0, draw);
        const auto expected = static_cast<Price>(std::round(previous));
        const auto observedDraw = static_cast<double>(expected) +
            std::normal_distribution<double>(0.0, std::sqrt(100'000.0))(observationReference);
        const auto expectedObservation = static_cast<Price>(std::round(std::max(0.0, observedDraw)));
        if (expectedObservation == 0) ++zeroObservations;
        require(bounded.fundamentalValue("XYZ", time) == expected &&
                bounded.observedPrice("XYZ", time, 1, rng) == expectedObservation,
            "true and observed sampled prices must clamp at zero before unsigned conversion");
    }
    require(negativeDraws > 0 && zeroObservations > 0,
        "OU floor fixture must exercise negative process draws and zero observations");
    OrnsteinUhlenbeckOracle maxTime("XYZ", {
        .initialPrice = 200, .meanPrice = 100, .meanReversionRate = 0.0,
        .diffusionVolatility = 0.0, .observationVariance = 0.0,
    });
    require(maxTime.fundamentalValue("XYZ", std::numeric_limits<Timestamp>::max()) == 200,
        "maximum uint64 timestamp must not require path indexing or overflow subtraction");
}

void invalid_parameters_and_interval_overflow_are_rejected()
{
    for (const auto member : {
             &OrnsteinUhlenbeckProcessConfig::meanReversionRate,
             &OrnsteinUhlenbeckProcessConfig::diffusionVolatility,
             &OrnsteinUhlenbeckProcessConfig::observationVariance,
             &OrnsteinUhlenbeckProcessConfig::megashockArrivalRate,
             &OrnsteinUhlenbeckProcessConfig::megashockMean,
             &OrnsteinUhlenbeckProcessConfig::megashockVariance}) {
        for (const auto value : {std::numeric_limits<double>::quiet_NaN(),
                 std::numeric_limits<double>::infinity(), -1.0}) {
            OrnsteinUhlenbeckProcessConfig config;
            config.*member = value;
            requireThrows<std::invalid_argument>([&] { OrnsteinUhlenbeckOracle oracle("XYZ", config); },
                "the constructor must reject every non-finite or negative OU parameter");
        }
    }
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {
        .diffusionVolatility = std::numeric_limits<double>::max()}); },
        "diffusion variance overflow must still be rejected at construction");
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {.meanReversionRate = -0.1}); },
        "negative mean reversion must be rejected");
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {.diffusionVolatility = -1.0}); },
        "negative diffusion must be rejected");
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {.observationVariance = -1.0}); },
        "negative observation variance must be rejected");
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {.megashockArrivalRate = -1.0}); },
        "negative shock arrival rate must be rejected");
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {.megashockVariance = -1.0}); },
        "negative shock variance must be rejected");
    requireThrows<std::invalid_argument>([] { OrnsteinUhlenbeckOracle("XYZ", {
        .meanReversionRate = std::numeric_limits<double>::quiet_NaN()}); }, "NaN parameters must be rejected");
    OrnsteinUhlenbeckOracle overflow("XYZ", {.megashockArrivalRate = 1e308});
    requireThrows<std::overflow_error>([&] { (void)overflow.fundamentalValue("XYZ", 100); },
        "unrepresentable interval intensity must be rejected before sampling");
    require(overflow.fundamentalValue("XYZ", 0) == 100, "rejected intensity must not advance the process");
}

void every_tick_matches_dense_at_zero_floor()
{
    for (const auto intensity : {0.0, 2.0}) {
        const OrnsteinUhlenbeckProcessConfig config{
            .initialPrice = 0, .meanPrice = 0, .meanReversionRate = 0.05,
            .diffusionVolatility = 4.0, .megashockArrivalRate = intensity,
            .megashockMean = 10.0, .megashockVariance = 5.0,
            .observationVariance = 9.0, .seed = 7,
        };
        TickOuReference plain("XYZ", plainConfig(config));
        TickOuReference dense("XYZ", config);
        OrnsteinUhlenbeckOracle direct("XYZ", config);
        std::mt19937_64 caller(1);
        unsigned zeros = 0;
        for (Timestamp time = 0; time <= 128; ++time) {
            const auto value = dense.fundamentalValue("XYZ", time);
            if (time > 0 && value == 0) ++zeros;
            require(direct.fundamentalValue("XYZ", time) == value &&
                    direct.megashockCount() == dense.megashockCount(),
                "dense and every-tick OU must match exactly when the zero floor is active");
            if (intensity == 0.0) {
                require(plain.fundamentalValue("XYZ", time) == value,
                    "ordinary dense OU must share the zero-floor transition behaviour");
            }
            require(direct.observedPrice("XYZ", time, 1, caller) == dense.observedPrice("XYZ", time, 1, caller),
                "dense and every-tick OU noise streams must also match at the zero floor");
        }
        require(zeros > 0, "OU floor fixture must return zero after advancement, not only at initialization");
    }
}

void orchestrator_and_recorder_support_ou_endpoints()
{
    const auto root = std::filesystem::current_path() /
        ("ou_oracle_recording_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(std::filesystem::create_directory(root), "integration test must own a new output directory");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{root};
    for (const auto intensity : {0.0, 0.1}) {
        auto oracle = std::make_shared<OrnsteinUhlenbeckOracle>("XYZ", OrnsteinUhlenbeckProcessConfig{
            .initialPrice = 100'000, .meanPrice = 100'000,
            .meanReversionRate = 0.02, .diffusionVolatility = 4.0,
            .megashockArrivalRate = intensity, .megashockMean = 20.0,
            .megashockVariance = 5.0, .observationVariance = 25.0, .seed = 91,
        });
        require(!oracle->supportsHistoricalQueries(), "nonconstant OU oracles must advertise no historical lookup");
        MarketSimulationConfig config;
        config.kernel.stopTime = 64;
        config.kernel.defaultNetworkLatency.fixedDelay = 2;
        config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
        config.oracle = oracle;
        config.recording.enabled = true;
        config.recording.outputDirectory = root / (intensity == 0.0 ? "plain" : "shocks");
        config.recording.fundamentalFrequency = 6;
        const auto outputDirectory = config.recording.outputDirectory;
        MarketOrchestrator simulation(config);
        auto agent = std::make_unique<ValueAgent>(1, "ou-value-agent", "XYZ", ValueAgentConfig{
            .minQuantity = 1, .maxQuantity = 1,
            .wakeSchedule = {.model = WakeModelType::UniformDelay, .minDelay = 5, .maxDelay = 9},
        });
        auto* view = agent.get();
        agent->setTradingMarkets({"A"});
        agent->setSubscribedMarkets({"A"});
        simulation.addAgent(std::move(agent));
        simulation.schedule(17, [&] {
            (void)oracle->fundamentalValue("XYZ", simulation.now());
            simulation.exchange("A").submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell,
                .quantity = 1, .price = 100'000});
            simulation.exchange("A").submit({.agentId = 3, .symbol = "XYZ", .side = Side::Buy,
                .quantity = 1, .price = 100'000});
        });
        simulation.run();
        require(view->lastValuation().has_value() && simulation.phase() == SimulationPhase::Finished,
            "a native ValueAgent must trade with OU observations and finish normally");
        const auto lastGenerated = oracle->latestFundamental("XYZ");
        require(lastGenerated && lastGenerated->timestamp <= 64,
            "passive recording must retain only fundamentals generated by normal queries");
        std::ifstream fundamentals(outputDirectory / "fundamentals.csv");
        std::string line;
        std::getline(fundamentals, line);
        std::optional<Timestamp> previous;
        std::size_t rows{};
        while (std::getline(fundamentals, line)) {
            std::istringstream fields(line);
            std::string field;
            std::getline(fields, field, ',');
            const auto timestamp = static_cast<Timestamp>(std::stoull(field));
            require(!previous || (timestamp > *previous && timestamp - *previous >= 6),
                "OU CSV must record chronological endpoints with configured minimum spacing");
            require(line.find(",,XYZ,1,") != std::string::npos,
                "OU CSV must contain actual endpoint values, not missing historical backfill");
            previous = timestamp;
            ++rows;
        }
        require(rows > 0 && rows <= 12, "OU recording must not generate every elapsed tick");
        std::ifstream trades(outputDirectory / "trades.csv");
        std::getline(trades, line);
        require(static_cast<bool>(std::getline(trades, line)) && line.ends_with(",0,"),
            "live exchange trade records must not query or claim a contemporaneous fundamental");
    }
}

}

int main()
{
    every_tick_matches_dense_exactly();
    elapsed_queries_are_seeded_and_agent_noise_is_isolated();
    deterministic_skips_preserve_unrounded_state();
    skipped_transitions_match_dense_and_analytical_moments();
    full_day_nanosecond_horizon_and_price_floor();
    every_tick_matches_dense_at_zero_floor();
    invalid_parameters_and_interval_overflow_are_rejected();
    orchestrator_and_recorder_support_ou_endpoints();
    std::cout << "OU oracle tests passed\n";
}
