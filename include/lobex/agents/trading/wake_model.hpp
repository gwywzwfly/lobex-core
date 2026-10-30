#pragma once

#include "lobex/core/types.hpp"

#include <memory>
#include <optional>
#include <random>

namespace lobex {

struct WakeContext {
    Timestamp startTime{};
    Timestamp stopTime{};
    Timestamp currentTime{};
};

class WakeDelayModel {
public:
    virtual ~WakeDelayModel() = default;
    [[nodiscard]] virtual Timestamp sample(const WakeContext& context, std::mt19937_64& rng) = 0;
    [[nodiscard]] virtual bool supportsRecurring() const noexcept { return true; }
};

class FixedWakeDelay final : public WakeDelayModel {
public:
    explicit FixedWakeDelay(Timestamp delay) : delay_(delay) {}
    [[nodiscard]] Timestamp sample(const WakeContext&, std::mt19937_64&) override { return delay_; }
    [[nodiscard]] bool supportsRecurring() const noexcept override { return delay_ != 0; }
private:
    Timestamp delay_;
};

class UniformWakeDelay final : public WakeDelayModel {
public:
    UniformWakeDelay(Timestamp minDelay, Timestamp maxDelay);
    [[nodiscard]] Timestamp sample(const WakeContext&, std::mt19937_64& rng) override;
    [[nodiscard]] bool supportsRecurring() const noexcept override { return maxDelay_ != 0; }
private:
    Timestamp minDelay_, maxDelay_;
};

enum class WakeRounding { Nearest, Ceiling };

class ExponentialWakeDelay final : public WakeDelayModel {
public:
    explicit ExponentialWakeDelay(double meanDelay, WakeRounding rounding = WakeRounding::Nearest,
        Timestamp minDelay = 0, Timestamp maxDelay = 0);
    [[nodiscard]] Timestamp sample(const WakeContext&, std::mt19937_64& rng) override;
private:
    double meanDelay_;
    WakeRounding rounding_;
    Timestamp minDelay_, maxDelay_;
};


class UQuadraticWakeDelay final : public WakeDelayModel {
public:
    [[nodiscard]] Timestamp sample(const WakeContext& context, std::mt19937_64& rng) override;
    [[nodiscard]] bool supportsRecurring() const noexcept override { return false; }
};



class WakeModel {
public:
    WakeModel(std::unique_ptr<WakeDelayModel> initial,
        std::unique_ptr<WakeDelayModel> recurring = nullptr);
    [[nodiscard]] std::optional<Timestamp> initialDelay(const WakeContext& context, std::mt19937_64& rng);
    [[nodiscard]] std::optional<Timestamp> recurringDelay(const WakeContext& context, std::mt19937_64& rng);
    [[nodiscard]] bool hasRecurringDelay() const noexcept { return recurring_ != nullptr; }
private:
    std::unique_ptr<WakeDelayModel> initial_, recurring_;
};


enum class WakeModelType {
    UniformDelay,
    ExponentialDelay,
};

struct WakeScheduleConfig {
    WakeModelType model{WakeModelType::UniformDelay};
    Timestamp minDelay{};
    Timestamp maxDelay{};
    Timestamp initialMinDelay{};
    Timestamp initialMaxDelay{};
    double meanDelay{};
};



[[nodiscard]] std::unique_ptr<WakeModel> makeWakeModel(const WakeScheduleConfig& config);

[[nodiscard]] std::optional<Timestamp> wakeTimeAfter(Timestamp timestamp, Timestamp delay, Timestamp stopTime);

}
