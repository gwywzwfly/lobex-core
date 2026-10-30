#include "lobex/oracle/ornstein_uhlenbeck_oracle.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <variant>

namespace lobex {
namespace {

double intervalVariance(double rate, double volatility, double elapsed)
{
    const auto varianceRate = volatility * volatility;
    return rate == 0.0 ? varianceRate * elapsed
        : varianceRate * -std::expm1(-2.0 * rate * elapsed) / (2.0 * rate);
}

double normal(double mean, double stddev, std::mt19937_64& rng)
{
    if (stddev == 0.0) return mean;
    return std::normal_distribution<double>(mean, stddev)(rng);
}

Price roundedPrice(double value)
{
    if (std::isnan(value)) throw std::overflow_error("lobex OU produced a non-finite price");
    if (value <= 0.0) return 0;
    if (value >= static_cast<double>(std::numeric_limits<Price>::max())) {
        return std::numeric_limits<Price>::max();
    }
    return static_cast<Price>(std::round(value));
}

void validateProcess(const OrnsteinUhlenbeckProcessConfig& config)
{
    if (config.initialPrice < 0 || config.meanPrice < 0 ||
        !std::isfinite(config.meanReversionRate) || config.meanReversionRate < 0.0 ||
        !std::isfinite(config.diffusionVolatility) || config.diffusionVolatility < 0.0 ||
        config.diffusionVolatility > std::sqrt(std::numeric_limits<double>::max()) ||
        !std::isfinite(config.observationVariance) || config.observationVariance < 0.0) {
        throw std::invalid_argument("lobex invalid OU parameters");
    }
    if (!std::isfinite(config.megashockArrivalRate) || config.megashockArrivalRate < 0.0 ||
        !std::isfinite(config.megashockMean) || config.megashockMean < 0.0 ||
        !std::isfinite(config.megashockVariance) || config.megashockVariance < 0.0 ||
        !std::isfinite(config.megashockVariance + config.megashockMean * config.megashockMean)) {
        throw std::invalid_argument("lobex invalid OU megashock parameters");
    }
}

OrnsteinUhlenbeckProcessConfig processConfig(
    const OrnsteinUhlenbeckAssetConfig& asset, std::uint64_t seed)
{
    return {
        .initialPrice = asset.initialPrice,
        .meanPrice = asset.meanPrice,
        .meanReversionRate = asset.meanReversionRate,
        .diffusionVolatility = asset.diffusionVolatility,
        .megashockArrivalRate = asset.megashockArrivalRate,
        .megashockMean = asset.megashockMean,
        .megashockVariance = asset.megashockVariance,
        .observationVariance = asset.observationVariance,
        .seed = seed,
    };
}

bool isConstant(const OrnsteinUhlenbeckProcessConfig& config)
{
    return config.meanReversionRate == 0.0 && config.diffusionVolatility == 0.0 &&
        config.megashockArrivalRate == 0.0;
}

MeanRevertingFundamentalModel model(const OrnsteinUhlenbeckProcessConfig& config)
{
    auto result = MeanRevertingFundamentalModel{
        .mean = static_cast<double>(config.meanPrice),
        .reversionRate = 1.0 - std::exp(-config.meanReversionRate),
        .shockVariance = intervalVariance(
            config.meanReversionRate, config.diffusionVolatility, 1.0),
        .observationVariance = config.observationVariance,
        .initialMean = static_cast<double>(config.initialPrice),
    };
    const auto rate = config.meanReversionRate;
    const auto averageSquaredDecay = rate == 0.0 ? 1.0
        : -std::expm1(-2.0 * rate) / (2.0 * rate);
    result.shockVariance += config.megashockArrivalRate *
        (config.megashockVariance + config.megashockMean * config.megashockMean) *
        averageSquaredDecay;
    return result;
}

double transition(double previous, const OrnsteinUhlenbeckProcessConfig& config,
    double elapsed, std::mt19937_64& rng)
{
    const auto mean = static_cast<double>(config.meanPrice);
    const auto expected = mean + (previous - mean) *
        std::exp(-config.meanReversionRate * elapsed);
    const auto variance = intervalVariance(
        config.meanReversionRate, config.diffusionVolatility, elapsed);
    if (!std::isfinite(variance)) throw std::overflow_error("lobex OU interval variance overflow");
    return normal(expected, std::sqrt(variance), rng);
}

std::uint64_t stableHash(const Symbol& symbol)
{
    std::uint64_t result = 14695981039346656037ULL;
    for (const auto value : symbol) {
        result ^= static_cast<unsigned char>(value);
        result *= 1099511628211ULL;
    }
    return result;
}

std::vector<std::vector<double>> correlationFactor(
    std::vector<std::vector<double>> correlation, std::size_t size)
{
    if (correlation.empty()) {
        correlation.assign(size, std::vector<double>(size));
        for (std::size_t index = 0; index < size; ++index) correlation[index][index] = 1.0;
    }
    if (correlation.size() != size) {
        throw std::invalid_argument("lobex OU correlation matrix must match its assets");
    }
    for (const auto& row : correlation) {
        if (row.size() != size) {
            throw std::invalid_argument("lobex OU correlation matrix must be square");
        }
    }
    std::vector<std::vector<double>> result(size, std::vector<double>(size));
    constexpr double tolerance = 1e-12;
    for (std::size_t row = 0; row < size; ++row) {
        for (std::size_t column = 0; column < size; ++column) {
            if (!std::isfinite(correlation[row][column]) ||
                correlation[row][column] < -1.0 || correlation[row][column] > 1.0 ||
                std::abs(correlation[row][column] - correlation[column][row]) > tolerance) {
                throw std::invalid_argument(
                    "lobex OU requires a finite symmetric correlation matrix");
            }
        }
        if (std::abs(correlation[row][row] - 1.0) > tolerance) {
            throw std::invalid_argument("lobex OU correlation diagonal must equal one");
        }
        for (std::size_t column = 0; column <= row; ++column) {
            auto value = correlation[row][column];
            for (std::size_t inner = 0; inner < column; ++inner) {
                value -= result[row][inner] * result[column][inner];
            }
            if (row == column) {
                if (value < -tolerance) {
                    throw std::invalid_argument(
                        "lobex OU correlation matrix must be positive semidefinite");
                }
                result[row][column] = std::sqrt(std::max(0.0, value));
            } else if (result[column][column] > tolerance) {
                result[row][column] = value / result[column][column];
            } else if (std::abs(value) > tolerance) {
                throw std::invalid_argument(
                    "lobex OU correlation matrix must be positive semidefinite");
            }
        }
    }
    return result;
}

}

class OrnsteinUhlenbeckOracle::State {
public:
    struct Scalar {
        Symbol symbol;
        OrnsteinUhlenbeckProcessConfig config;
        Timestamp timestamp{};
        double value{};
        std::mt19937_64 fundamentalRng;
        std::unordered_map<AgentId, std::mt19937_64> observationRngs;
        std::uint64_t megashockCount{};
    };

    struct ObservationKey {
        Symbol symbol;
        AgentId agentId{};

        [[nodiscard]] bool operator<(const ObservationKey& other) const noexcept
        {
            return symbol < other.symbol ||
                (symbol == other.symbol && agentId < other.agentId);
        }
    };

    struct Group {
        OrnsteinUhlenbeckOracleConfig config;
        Symbols symbols;
        std::unordered_map<Symbol, std::size_t> indexBySymbol;
        std::vector<std::vector<double>> correlationFactor;
        Timestamp timestamp{};
        std::vector<double> values;
        std::mt19937_64 fundamentalRng;
        std::map<ObservationKey, std::mt19937_64> observationRngs;
        std::vector<std::uint64_t> megashockCounts;
        bool constant{};
    };

    explicit State(Scalar scalar) : symbols{scalar.symbol}, value(std::move(scalar)) {}
    explicit State(Group group) : symbols(group.symbols), value(std::move(group)) {}

    Symbols symbols;
    std::variant<Scalar, Group> value;
};

OrnsteinUhlenbeckOracle::OrnsteinUhlenbeckOracle(
    Symbol symbol, OrnsteinUhlenbeckProcessConfig config)
{
    if (symbol.empty()) throw std::invalid_argument("lobex OU requires a symbol");
    validateProcess(config);
    state_ = std::make_unique<State>(State::Scalar{
        .symbol = std::move(symbol),
        .config = config,
        .value = static_cast<double>(config.initialPrice),
        .fundamentalRng = std::mt19937_64(config.seed),
    });
    const auto& scalar = std::get<State::Scalar>(state_->value);
    reportFundamental(scalar.symbol, 0, config.initialPrice);
}

OrnsteinUhlenbeckOracle::OrnsteinUhlenbeckOracle(OrnsteinUhlenbeckOracleConfig config)
{
    if (config.assets.empty()) throw std::invalid_argument("lobex OU requires at least one asset");
    State::Group group;
    group.correlationFactor = correlationFactor(
        config.diffusionCorrelation, config.assets.size());
    group.fundamentalRng.seed(config.seed);
    group.megashockCounts.resize(config.assets.size());
    group.constant = true;
    std::set<Symbol> unique;
    for (std::size_t index = 0; index < config.assets.size(); ++index) {
        const auto& asset = config.assets[index];
        const auto process = processConfig(asset, config.seed);
        if (asset.symbol.empty() || !unique.insert(asset.symbol).second) {
            throw std::invalid_argument("lobex OU requires unique nonempty symbols");
        }
        validateProcess(process);
        group.symbols.push_back(asset.symbol);
        group.indexBySymbol.emplace(asset.symbol, index);
        group.values.push_back(static_cast<double>(asset.initialPrice));
        group.constant = group.constant && isConstant(process);
    }
    group.config = std::move(config);
    state_ = std::make_unique<State>(std::move(group));
    const auto& stored = std::get<State::Group>(state_->value);
    for (const auto& asset : stored.config.assets) {
        reportFundamental(asset.symbol, 0, asset.initialPrice);
    }
}

OrnsteinUhlenbeckOracle::~OrnsteinUhlenbeckOracle() = default;

const Symbols& OrnsteinUhlenbeckOracle::symbols() const noexcept
{
    return state_->symbols;
}

bool OrnsteinUhlenbeckOracle::supportsSymbol(const Symbol& symbol) const noexcept
{
    if (const auto* scalar = std::get_if<State::Scalar>(&state_->value)) {
        return symbol == scalar->symbol;
    }
    return std::get<State::Group>(state_->value).indexBySymbol.contains(symbol);
}

std::optional<Price> OrnsteinUhlenbeckOracle::fundamentalValue(
    const Symbol& symbol, Timestamp timestamp) const
{
    if (auto* scalar = std::get_if<State::Scalar>(&state_->value)) {
        if (symbol != scalar->symbol) return std::nullopt;
        if (isConstant(scalar->config)) {
            reportFundamental(scalar->symbol, timestamp, scalar->config.initialPrice);
            return scalar->config.initialPrice;
        }
        if (timestamp < scalar->timestamp) {
            throw std::out_of_range("lobex OU does not retain historical fundamentals");
        }
        if (timestamp > scalar->timestamp) {
            const auto elapsed = static_cast<double>(timestamp - scalar->timestamp);
            const auto intensity = scalar->config.megashockArrivalRate * elapsed;
            if (!std::isfinite(intensity) ||
                intensity >= static_cast<double>(std::numeric_limits<std::uint64_t>::max())) {
                throw std::overflow_error("lobex OU megashock interval intensity overflow");
            }
            auto next = transition(
                scalar->value, scalar->config, elapsed, scalar->fundamentalRng);
            std::uint64_t arrivals{};
            if (intensity > 0.0) {
                arrivals = std::poisson_distribution<std::uint64_t>(intensity)(
                    scalar->fundamentalRng);
            }
            if (arrivals > std::numeric_limits<std::uint64_t>::max() -
                    scalar->megashockCount) {
                throw std::overflow_error("lobex OU megashock count overflow");
            }
            std::uniform_real_distribution<double> shockTime(0.0, 1.0);
            std::bernoulli_distribution shockSign(0.5);
            for (std::uint64_t index = 0; index < arrivals; ++index) {
                const auto arrival = shockTime(scalar->fundamentalRng) * elapsed;
                const auto magnitude = normal(scalar->config.megashockMean,
                    std::sqrt(scalar->config.megashockVariance), scalar->fundamentalRng);
                const auto signedMagnitude = shockSign(scalar->fundamentalRng)
                    ? magnitude : -magnitude;
                next += signedMagnitude * std::exp(-scalar->config.meanReversionRate *
                    (elapsed - arrival));
            }
            scalar->value = std::max(0.0, next);
            scalar->timestamp = timestamp;
            scalar->megashockCount += arrivals;
            reportFundamental(scalar->symbol, scalar->timestamp, roundedPrice(scalar->value));
        }
        return roundedPrice(scalar->value);
    }

    auto& group = std::get<State::Group>(state_->value);
    const auto found = group.indexBySymbol.find(symbol);
    if (found == group.indexBySymbol.end()) return std::nullopt;
    if (group.constant) {
        for (const auto& asset : group.config.assets) {
            reportFundamental(asset.symbol, timestamp, asset.initialPrice);
        }
        return group.config.assets[found->second].initialPrice;
    }
    if (timestamp < group.timestamp) {
        throw std::out_of_range("lobex OU does not retain historical fundamentals");
    }
    if (timestamp > group.timestamp) {
        const auto elapsed = static_cast<double>(timestamp - group.timestamp);
        std::vector<double> independent(group.config.assets.size());
        for (auto& value : independent) {
            value = std::normal_distribution<double>(0.0, 1.0)(group.fundamentalRng);
        }
        std::vector<double> innovations(group.config.assets.size());
        for (std::size_t row = 0; row < group.correlationFactor.size(); ++row) {
            for (std::size_t column = 0; column <= row; ++column) {
                innovations[row] += group.correlationFactor[row][column] * independent[column];
            }
        }
        for (std::size_t index = 0; index < group.config.assets.size(); ++index) {
            const auto process = processConfig(group.config.assets[index], group.config.seed);
            const auto mean = static_cast<double>(process.meanPrice);
            const auto expected = mean + (group.values[index] - mean) *
                std::exp(-process.meanReversionRate * elapsed);
            const auto variance = intervalVariance(
                process.meanReversionRate, process.diffusionVolatility, elapsed);
            if (!std::isfinite(variance)) {
                throw std::overflow_error("lobex OU interval variance overflow");
            }
            auto next = expected + std::sqrt(variance) * innovations[index];
            const auto intensity = process.megashockArrivalRate * elapsed;
            if (!std::isfinite(intensity) ||
                intensity >= static_cast<double>(std::numeric_limits<std::uint64_t>::max())) {
                throw std::overflow_error("lobex OU megashock interval intensity overflow");
            }
            std::uint64_t arrivals{};
            if (intensity > 0.0) {
                arrivals = std::poisson_distribution<std::uint64_t>(intensity)(
                    group.fundamentalRng);
            }
            if (arrivals > std::numeric_limits<std::uint64_t>::max() -
                    group.megashockCounts[index]) {
                throw std::overflow_error("lobex OU megashock count overflow");
            }
            std::uniform_real_distribution<double> shockTime(0.0, 1.0);
            std::bernoulli_distribution shockSign(0.5);
            for (std::uint64_t arrivalIndex = 0; arrivalIndex < arrivals; ++arrivalIndex) {
                const auto arrival = shockTime(group.fundamentalRng) * elapsed;
                const auto magnitude = normal(process.megashockMean,
                    std::sqrt(process.megashockVariance), group.fundamentalRng);
                const auto signedMagnitude = shockSign(group.fundamentalRng)
                    ? magnitude : -magnitude;
                next += signedMagnitude * std::exp(-process.meanReversionRate *
                    (elapsed - arrival));
            }
            group.values[index] = std::max(0.0, next);
            group.megashockCounts[index] += arrivals;
        }
        group.timestamp = timestamp;
        for (std::size_t index = 0; index < group.config.assets.size(); ++index) {
            reportFundamental(group.config.assets[index].symbol, group.timestamp,
                roundedPrice(group.values[index]));
        }
    }
    return roundedPrice(group.values[found->second]);
}

bool OrnsteinUhlenbeckOracle::supportsHistoricalQueries() const noexcept
{
    if (const auto* scalar = std::get_if<State::Scalar>(&state_->value)) {
        return isConstant(scalar->config);
    }
    return std::get<State::Group>(state_->value).constant;
}

std::optional<MeanRevertingFundamentalModel>
OrnsteinUhlenbeckOracle::meanRevertingModel(const Symbol& symbol) const
{
    if (const auto* scalar = std::get_if<State::Scalar>(&state_->value)) {
        if (symbol != scalar->symbol) return std::nullopt;
        return model(scalar->config);
    }
    const auto& group = std::get<State::Group>(state_->value);
    const auto found = group.indexBySymbol.find(symbol);
    if (found == group.indexBySymbol.end()) return std::nullopt;
    return model(processConfig(group.config.assets[found->second], group.config.seed));
}

std::optional<Price> OrnsteinUhlenbeckOracle::observedPrice(
    const Symbol& symbol, Timestamp timestamp, AgentId agentId, std::mt19937_64& rng) const
{
    (void)rng;
    if (auto* scalar = std::get_if<State::Scalar>(&state_->value)) {
        const auto fundamental = fundamentalValue(symbol, timestamp);
        if (!fundamental || scalar->config.observationVariance == 0.0) return fundamental;
        auto found = scalar->observationRngs.find(agentId);
        if (found == scalar->observationRngs.end()) {
            std::seed_seq seed{
                static_cast<std::uint32_t>(scalar->config.seed),
                static_cast<std::uint32_t>(scalar->config.seed >> 32U),
                static_cast<std::uint32_t>(agentId),
                static_cast<std::uint32_t>(agentId >> 32U),
            };
            found = scalar->observationRngs.emplace(agentId, std::mt19937_64(seed)).first;
        }
        return roundedPrice(static_cast<double>(*fundamental) + normal(0.0,
            std::sqrt(scalar->config.observationVariance), found->second));
    }

    auto& group = std::get<State::Group>(state_->value);
    const auto found = group.indexBySymbol.find(symbol);
    if (found == group.indexBySymbol.end()) return std::nullopt;
    const auto fundamental = fundamentalValue(symbol, timestamp);
    const auto variance = group.config.assets[found->second].observationVariance;
    if (!fundamental || variance == 0.0) return fundamental;
    const State::ObservationKey key{symbol, agentId};
    auto stream = group.observationRngs.find(key);
    if (stream == group.observationRngs.end()) {
        const auto symbolHash = stableHash(symbol);
        std::seed_seq seed{
            static_cast<std::uint32_t>(group.config.seed),
            static_cast<std::uint32_t>(group.config.seed >> 32U),
            static_cast<std::uint32_t>(symbolHash),
            static_cast<std::uint32_t>(symbolHash >> 32U),
            static_cast<std::uint32_t>(agentId),
            static_cast<std::uint32_t>(agentId >> 32U),
        };
        stream = group.observationRngs.emplace(key, std::mt19937_64(seed)).first;
    }
    return roundedPrice(static_cast<double>(*fundamental) + normal(
        0.0, std::sqrt(variance), stream->second));
}

std::uint64_t OrnsteinUhlenbeckOracle::megashockCount() const noexcept
{
    if (const auto* scalar = std::get_if<State::Scalar>(&state_->value)) {
        return scalar->megashockCount;
    }
    std::uint64_t result{};
    for (const auto count : std::get<State::Group>(state_->value).megashockCounts) {
        if (count > std::numeric_limits<std::uint64_t>::max() - result) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        result += count;
    }
    return result;
}

}
