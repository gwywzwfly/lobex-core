#include "lobex/oracles.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace lobex;

static_assert(std::is_base_of_v<OrnsteinUhlenbeckOracle, ConstantOracle>);
static_assert(std::is_final_v<ConstantOracle>);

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

void constant_oracle_is_symbol_scoped()
{
    ConstantOracle oracle("ABC", 125);
    require(oracle.fundamentalValue("ABC", 0) == 125 && oracle.fundamentalValue("ABC", 1'000) == 125,
        "constant fundamentals must not depend on time");
    require(!oracle.fundamentalValue("XYZ", 0), "unknown constant-oracle symbols must be absent");
    Oracle& base = oracle;
    require(base.supportsHistoricalQueries() && base.fundamentalValue("ABC", 4) == 125 &&
            base.fundamentalValue("ABC", std::numeric_limits<Timestamp>::max()) == 125 &&
            base.fundamentalValue("ABC", 0) == 125 && oracle.megashockCount() == 0,
        "constant OU must support arbitrary timestamp order without process advancement");
    ConstantOracle large("ABC", std::numeric_limits<Price>::max(), 0.0);
    std::mt19937_64 caller(99);
    require(large.fundamentalValue("ABC", 1) == std::numeric_limits<Price>::max() &&
            large.observedPrice("ABC", 0, 10, caller) == std::numeric_limits<Price>::max(),
        "the constant fast path must preserve prices beyond double precision exactly");
}

void constant_oracle_inherits_ou_observations_and_metadata()
{
    ConstantOracle preset("XYZ", 125, 9.0, 77);
    ConstantOracle isolated("XYZ", 125, 9.0, 77);
    OrnsteinUhlenbeckOracle equivalent("XYZ", {
        .initialPrice = 125, .meanPrice = 125, .meanReversionRate = 0.0,
        .diffusionVolatility = 0.0, .megashockArrivalRate = 0.0,
        .observationVariance = 9.0, .seed = 77,
    });
    require(equivalent.supportsHistoricalQueries(), "constant OU configurations must support backfill too");
    std::mt19937_64 caller(99), unchanged(99);
    require(!preset.observedPrice("OTHER", 1, 10, caller), "unknown observations must be absent");
    for (Timestamp time = 0; time < 64; ++time) {
        const auto actual = preset.observedPrice("XYZ", 64 - time, 10, caller);
        require(actual == equivalent.observedPrice("XYZ", time, 10, caller) &&
                actual == isolated.observedPrice("XYZ", time, 10, caller),
            "constant observations must match OU and remain reproducible and agent isolated");
        (void)preset.observedPrice("XYZ", time, 20, caller);
    }
    require(caller == unchanged, "OU observations must not consume the caller's strategy RNG");
    const auto model = preset.meanRevertingModel("XYZ");
    require(model && model->mean == 125.0 && model->initialMean == 125.0 &&
            model->initialVariance == 0.0 && model->reversionRate == 0.0 &&
            model->shockVariance == 0.0 && model->observationVariance == 9.0 &&
            !preset.meanRevertingModel("OTHER"),
        "constant OU must inherit symbol-scoped zero-process metadata and configurable noise");
}

void stochastic_path_is_seeded_and_query_order_independent()
{
    const StochasticFundamentalOracleConfig config{
        .initialPrice = 10'000,
        .meanPrice = 10'000,
        .reversionRate = 0.02,
        .shockVariance = 100.0,
        .shockProbability = 1.0,
        .observationVariance = 25.0,
        .seed = 91,
    };
    StochasticFundamentalOracle sequential("XYZ", config);
    StochasticFundamentalOracle jumped("XYZ", config);
    std::vector<Price> path;
    for (Timestamp time = 0; time <= 100; ++time) {
        path.push_back(*sequential.fundamentalValue("XYZ", time));
    }
    require(jumped.fundamentalValue("XYZ", 100) == path.back(),
        "requesting a distant timestamp first must generate the same seeded path");
    require(jumped.fundamentalValue("XYZ", 25) == path[25],
        "later requests for an earlier timestamp must return the retained path value");
    require(!jumped.fundamentalValue("OTHER", 1), "unknown stochastic-oracle symbols must be absent");
}

void stochastic_zero_variance_follows_exact_ar1_dynamics()
{
    StochasticFundamentalOracle oracle("XYZ", {
        .initialPrice = 200,
        .meanPrice = 100,
        .reversionRate = 0.25,
        .shockVariance = 0.0,
        .shockProbability = 1.0,
        .observationVariance = 0.0,
        .seed = 1,
    });
    require(oracle.fundamentalValue("XYZ", 0) == 200, "AR(1) path must start at initialPrice");
    require(oracle.fundamentalValue("XYZ", 1) == 175, "first AR(1) step must revert by the configured rate");
    require(oracle.fundamentalValue("XYZ", 2) == 156, "AR(1) values must be rounded only when exposed");

    StochasticFundamentalOracle paused("XYZ", {
        .initialPrice = 200,
        .meanPrice = 100,
        .reversionRate = 0.25,
        .shockVariance = 100.0,
        .shockProbability = 0.0,
        .observationVariance = 0.0,
        .seed = 1,
    });
    require(paused.fundamentalValue("XYZ", 100) == 200,
        "intermittent stochastic updates must leave the value unchanged when no update arrives");
    require(!paused.meanRevertingModel("XYZ"),
        "a paused process must not claim to be a per-tick AR(1) model");
}

void observation_noise_is_reproducible_and_agent_isolated()
{
    const StochasticFundamentalOracleConfig config{
        .initialPrice = 1'000,
        .meanPrice = 1'000,
        .reversionRate = 0.01,
        .shockVariance = 4.0,
        .shockProbability = 1.0,
        .observationVariance = 100.0,
        .seed = 55,
    };
    StochasticFundamentalOracle interleaved("XYZ", config);
    StochasticFundamentalOracle isolated("XYZ", config);
    std::mt19937_64 unused(1);
    for (Timestamp time = 1; time <= 50; ++time) {
        const auto first = interleaved.observedPrice("XYZ", time, 10, unused);
        (void)interleaved.observedPrice("XYZ", time, 20, unused);
        const auto second = isolated.observedPrice("XYZ", time, 10, unused);
        require(first == second, "one agent's observations must not advance another agent's noise stream");
    }
}

void ou_zero_diffusion_matches_closed_form_and_model_mapping()
{
    const auto rate = std::log(2.0);
    OrnsteinUhlenbeckOracle oracle("XYZ", {
        .initialPrice = 200,
        .meanPrice = 100,
        .meanReversionRate = rate,
        .diffusionVolatility = 0.0,
        .observationVariance = 9.0,
        .seed = 7,
    });
    require(oracle.fundamentalValue("XYZ", 0) == 200 && oracle.fundamentalValue("XYZ", 1) == 150 &&
            oracle.fundamentalValue("XYZ", 2) == 125,
        "OU discretization must apply exp(-kappa) decay at each tick");
    const auto model = oracle.meanRevertingModel("XYZ");
    require(model && std::abs(model->reversionRate - 0.5) < 1e-12 && model->shockVariance == 0.0 &&
            model->observationVariance == 9.0,
        "OU must expose the equivalent one-tick mean-reverting model");
    require(!oracle.meanRevertingModel("OTHER"), "OU models must remain symbol scoped");
    require(!oracle.supportsHistoricalQueries(), "nonconstant deterministic OU must remain forward-only");
    try {
        (void)oracle.fundamentalValue("XYZ", 1);
        require(false, "nonconstant OU must reject backward queries");
    } catch (const std::out_of_range&) {
    }
}

void megashock_oracle_retains_ou_model_and_is_reproducible()
{
    const OrnsteinUhlenbeckProcessConfig noShock{
        .initialPrice = 200,
        .meanPrice = 100,
        .meanReversionRate = std::log(2.0),
        .diffusionVolatility = 0.0,
        .megashockArrivalRate = 0.0,
        .megashockMean = 0.0,
        .megashockVariance = 0.0,
        .observationVariance = 4.0,
        .seed = 12,
    };
    OrnsteinUhlenbeckOracle baseline("XYZ", noShock);
    require(baseline.fundamentalValue("XYZ", 2) == 125 && baseline.megashockCount() == 0,
        "zero-arrival megashock configuration must reduce to ordinary OU");
    const auto model = baseline.meanRevertingModel("XYZ");
    require(model && std::abs(model->reversionRate - 0.5) < 1e-12 && model->observationVariance == 4.0,
        "OU plus megashocks must expose its baseline OU estimator model");

    auto shockedConfig = noShock;
    shockedConfig.megashockArrivalRate = 2.0;
    shockedConfig.megashockMean = 20.0;
    shockedConfig.megashockVariance = 5.0;
    OrnsteinUhlenbeckOracle first("XYZ", shockedConfig);
    OrnsteinUhlenbeckOracle second("XYZ", shockedConfig);
    const auto shockedModel = first.meanRevertingModel("XYZ");
    require(shockedModel && shockedModel->shockVariance > 0.0,
        "megashock intensity and magnitude must contribute to estimator innovation variance");
    require(first.fundamentalValue("XYZ", 100) == second.fundamentalValue("XYZ", 100) &&
            first.megashockCount() == second.megashockCount() && first.megashockCount() > 0,
        "megashock paths and arrival counts must reproduce under a fixed seed");
}

void zero_fundamentals_and_fractional_values_are_supported()
{
    ConstantOracle constant("XYZ", 0);
    require(constant.fundamentalValue("XYZ", 100) == 0,
        "zero constant fundamentals must be present, not absent");
    StochasticFundamentalOracle stochastic("XYZ", {
        .initialPrice = 0, .meanPrice = 0, .shockVariance = 0.0, .observationVariance = 0.0,
    });
    OrnsteinUhlenbeckOracle ou("XYZ", {
        .initialPrice = 0, .meanPrice = 0, .diffusionVolatility = 0.0, .observationVariance = 0.0,
    });
    std::mt19937_64 caller(7);
    for (Oracle* oracle : {static_cast<Oracle*>(&stochastic), static_cast<Oracle*>(&ou)}) {
        require(oracle->fundamentalValue("XYZ", 0) == 0 && oracle->fundamentalValue("XYZ", 100) == 0 &&
                oracle->observedPrice("XYZ", 100, 1, caller) == 0,
            "zero initial and mean prices must remain zero without process or observation noise");
        const auto model = oracle->meanRevertingModel("XYZ");
        require(model && model->initialMean == 0.0 && model->mean == 0.0,
            "model metadata must preserve zero initial and mean values");
        require(!oracle->fundamentalValue("OTHER", 100), "zero fundamentals must not mask unknown symbols");
    }

    StochasticFundamentalOracle fractionalStochastic("XYZ", {
        .initialPrice = 1, .meanPrice = 0, .reversionRate = 0.5,
        .shockVariance = 0.0, .observationVariance = 0.0,
    });
    OrnsteinUhlenbeckOracle fractionalOu("XYZ", {
        .initialPrice = 1, .meanPrice = 0, .meanReversionRate = std::log(2.0),
        .diffusionVolatility = 0.0, .observationVariance = 0.0,
    });
    for (Oracle* oracle : {static_cast<Oracle*>(&fractionalStochastic), static_cast<Oracle*>(&fractionalOu)}) {
        require(oracle->fundamentalValue("XYZ", 2) == 0,
            "a positive fractional fundamental below half a price unit must round to zero, not one");
    }
}

void stochastic_negative_draws_clamp_to_zero()
{
    StochasticFundamentalOracle oracle("XYZ", {
        .initialPrice = 0, .meanPrice = 0, .reversionRate = 0.25,
        .shockVariance = 16.0, .observationVariance = 0.0, .seed = 7,
    });
    std::mt19937_64 reference(7);
    double previous = 0.0;
    unsigned negativeDraws = 0;
    for (Timestamp time = 1; time <= 128; ++time) {
        std::normal_distribution<double> nextValue(0.75 * previous, 4.0);
        const auto draw = nextValue(reference);
        if (draw < 0.0) ++negativeDraws;
        previous = std::max(0.0, draw);
        require(oracle.fundamentalValue("XYZ", time) == static_cast<Price>(std::llround(previous)),
            "stochastic process must clamp negative draws before unsigned conversion and retain unrounded state");
    }
    require(negativeDraws > 0, "stochastic floor fixture must actually exercise negative draws");
}

void noisy_observations_clamp_to_zero()
{
    ConstantOracle constant("XYZ", 0, 1.0, 7);
    StochasticFundamentalOracle stochastic("XYZ", {
        .initialPrice = 0, .meanPrice = 0, .shockVariance = 0.0, .observationVariance = 1.0, .seed = 7,
    });
    OrnsteinUhlenbeckOracle ou("XYZ", {
        .initialPrice = 0, .meanPrice = 0, .diffusionVolatility = 0.0, .observationVariance = 1.0, .seed = 7,
    });
    for (Oracle* oracle : {static_cast<Oracle*>(&stochastic), static_cast<Oracle*>(&ou),
             static_cast<Oracle*>(&constant)}) {
        std::seed_seq seed{7U, 0U, 10U, 0U};
        std::mt19937_64 reference(seed), caller(99);
        unsigned zeros = 0, positives = 0;
        for (unsigned sample = 0; sample < 64; ++sample) {
            std::normal_distribution<double> noise(0.0, 1.0);
            const auto expected = static_cast<Price>(std::llround(std::max(0.0, noise(reference))));
            require(oracle->observedPrice("XYZ", 0, 10, caller) == expected,
                "per-agent observations must use the zero floor, including negative and fractional draws");
            if (expected == 0) ++zeros; else ++positives;
        }
        require(zeros > 0 && positives > 0, "observation fixture must exercise zero and positive results");
    }
}

void invalid_oracle_parameters_are_rejected()
{
    for (double variance : {-1.0, std::numeric_limits<double>::quiet_NaN(),
             std::numeric_limits<double>::infinity()}) {
        requireInvalid([variance] { ConstantOracle("XYZ", 125, variance); },
            "constant observation variance must use OU parameter validation");
    }
    requireInvalid([] {
        StochasticFundamentalOracle("XYZ", {.shockVariance = -1.0});
    }, "negative stochastic variance must be rejected");
    requireInvalid([] {
        StochasticFundamentalOracle("XYZ", {.shockProbability = 1.1});
    }, "stochastic update probabilities above one must be rejected");
    requireInvalid([] {
        OrnsteinUhlenbeckOracle("XYZ", {.meanReversionRate = -0.1});
    }, "negative OU mean reversion must be rejected");
    requireInvalid([] {
        OrnsteinUhlenbeckOracle("XYZ", {.megashockArrivalRate = -1.0});
    }, "negative megashock arrival rates must be rejected");
}

}

int main()
{
    constant_oracle_is_symbol_scoped();
    constant_oracle_inherits_ou_observations_and_metadata();
    stochastic_path_is_seeded_and_query_order_independent();
    stochastic_zero_variance_follows_exact_ar1_dynamics();
    observation_noise_is_reproducible_and_agent_isolated();
    ou_zero_diffusion_matches_closed_form_and_model_mapping();
    megashock_oracle_retains_ou_model_and_is_reproducible();
    zero_fundamentals_and_fractional_values_are_supported();
    stochastic_negative_draws_clamp_to_zero();
    noisy_observations_clamp_to_zero();
    invalid_oracle_parameters_are_rejected();
    std::cout << "oracle tests passed\n";
}
