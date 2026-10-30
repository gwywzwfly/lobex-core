#pragma once

#include "lobex/agents/trading/strategies/hbl_order_history.hpp"

#include <array>
#include <cmath>
#include <limits>

namespace lobex::detail {

struct HblSplineSegment {
    long double low{}, high{};

    std::array<long double, 4> coefficients{};

    [[nodiscard]] long double probability(long double price) const
    {
        const auto t = (price - low) / (high - low);
        const auto& c = coefficients;
        return std::clamp(((c[3] * t + c[2]) * t + c[1]) * t + c[0], 0.0L, 1.0L);
    }
};




inline std::vector<HblSplineSegment> guHblBeliefCurve(
    Side side, const std::vector<HblOrderEvidence>& evidence, Price bestBid, Price bestAsk)
{
    std::map<Price, std::pair<long double, long double>> levels;
    for (const auto& order : evidence) {
        auto& level = levels[order.price];
        level.first += order.side == side ? order.filled : order.offered;
        level.second += order.side == side ? order.rejected : 0;
    }



    const auto canonical = [](long double value) {
        if (value == 0 || !std::isfinite(value)) return value;
        const auto magnitude = std::pow(10.0L, std::floor(std::log10(std::max(1.0L, std::abs(value)))));
        const auto quantum = magnitude * 1e-12L;
        return std::round(value / quantum) * quantum;
    };
    for (auto& [_, counts] : levels) {
        counts.first = canonical(counts.first);
        counts.second = canonical(counts.second);
    }
    if (levels.empty() || bestBid == 0 || bestAsk == 0) return {};
    const long double ceiling = static_cast<long double>(std::numeric_limits<Price>::max());
    const long double minimum = std::min(levels.begin()->first, bestBid);
    const long double maximum = std::max(levels.rbegin()->first, bestAsk);
    const auto span = maximum - minimum;
    const Price lower = static_cast<Price>(std::max(1.0L, minimum - 2 * span - 1));
    const Price upper = static_cast<Price>(std::min(ceiling, maximum + 2 * span + 1));
    const Price low = side == Side::Buy ? lower : bestBid;
    const Price high = side == Side::Buy ? bestAsk : upper;
    if (low >= high) return {};

    std::vector<Price> prices;
    std::vector<long double> successes(1, 0), rejections(1, 0);
    for (const auto& [price, counts] : levels) {
        prices.push_back(price);
        successes.push_back(successes.back() + counts.first);
        rejections.push_back(rejections.back() + counts.second);
    }
    const auto belief = [&](Price price) {
        const auto left = static_cast<std::size_t>(std::lower_bound(prices.begin(), prices.end(), price) - prices.begin());
        const auto right = static_cast<std::size_t>(std::upper_bound(prices.begin(), prices.end(), price) - prices.begin());
        const auto success = side == Side::Buy ? successes[right] : successes.back() - successes[left];
        const auto rejected = side == Side::Buy ? rejections.back() - rejections[left] : rejections[right];
        return success + rejected > 0 ? success / (success + rejected) : 0.0L;
    };
    std::map<Price, long double> knots;
    for (const auto price : prices) if (price >= low && price <= high) knots[price] = belief(price);
    for (const auto price : {bestBid, bestAsk}) if (price >= low && price <= high) knots[price] = belief(price);


    knots[side == Side::Buy ? bestAsk : bestBid] = 1;
    if (side == Side::Buy && lower < minimum) knots[lower] = 0;
    if (side == Side::Sell && upper > maximum) knots[upper] = 0;
    if (knots.size() < 2) return {};

    std::vector<long double> x, y, width, slope;
    for (const auto& [price, probability] : knots) {
        x.push_back(static_cast<long double>(price));
        y.push_back(probability);
    }
    const auto n = x.size();
    for (std::size_t i = 0; i + 1 < n; ++i) {
        width.push_back(x[i + 1] - x[i]);
        slope.push_back((y[i + 1] - y[i]) / width.back());
    }
    std::vector<long double> derivative(n);
    derivative.front() = slope.front();
    derivative.back() = slope.back();
    if (n > 2) {
        const auto endpoint = [](long double h0, long double h1, long double d0, long double d1) {
            auto d = ((2 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
            if (d * d0 <= 0) return 0.0L;
            if (d0 * d1 <= 0 && std::abs(d) > std::abs(3 * d0)) d = 3 * d0;
            return d;
        };
        derivative.front() = endpoint(width[0], width[1], slope[0], slope[1]);
        derivative.back() = endpoint(width[n - 2], width[n - 3], slope[n - 2], slope[n - 3]);
        for (std::size_t i = 1; i + 1 < n; ++i) {
            if (slope[i - 1] * slope[i] <= 0) continue;
            const auto w1 = 2 * width[i] + width[i - 1];
            const auto w2 = width[i] + 2 * width[i - 1];
            derivative[i] = (w1 + w2) / (w1 / slope[i - 1] + w2 / slope[i]);
        }
    }
    std::vector<HblSplineSegment> result;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const auto delta = y[i + 1] - y[i];
        const auto first = width[i] * derivative[i];
        const auto second = width[i] * derivative[i + 1];
        result.push_back({x[i], x[i + 1], {y[i], first, 3 * delta - 2 * first - second,
            first + second - 2 * delta}});
    }
    return result;
}

inline std::optional<Price> bestGuHblPrice(Side side, Price valuation,
    const std::vector<HblOrderEvidence>& evidence, Price bestBid, Price bestAsk)
{
    if (side == Side::Buy && valuation == 0) return std::nullopt;
    const auto curve = guHblBeliefCurve(side, evidence, bestBid, bestAsk);


    Price best = std::max(Price{1}, valuation);
    long double bestScore = 0;
    const auto sign = side == Side::Buy ? -1.0L : 1.0L;
    for (const auto& segment : curve) {
        const auto& c = segment.coefficients;
        const auto width = segment.high - segment.low;
        const auto surplus0 = sign * (segment.low - static_cast<long double>(valuation));
        const auto change = sign * width;
        const auto consider = [&](long double position) {
            for (const auto price : {std::floor(position), std::ceil(position)}) {
                if (price < segment.low || price > segment.high || price < 1) continue;
                const auto surplus = sign * (price - static_cast<long double>(valuation));
                if (surplus <= 0) continue;
                const auto score = surplus * segment.probability(price);
                const auto tick = static_cast<Price>(price);
                if (score > bestScore || (score == bestScore && score > 0 && tick < best)) {
                    best = tick;
                    bestScore = score;
                }
            }
        };
        consider(segment.low);
        consider(segment.high);


        const std::array<long double, 4> q{
            surplus0 * c[1] + change * c[0],
            2 * (surplus0 * c[2] + change * c[1]),
            3 * (surplus0 * c[3] + change * c[2]),
            4 * change * c[3]};
        const auto derivative = [&](long double t) { return ((q[3] * t + q[2]) * t + q[1]) * t + q[0]; };
        std::vector<long double> boundaries{0, 1};
        const auto add = [&](long double t) { if (t > 0 && t < 1) boundaries.push_back(t); };
        const auto a = 3 * q[3], b = 2 * q[2], d = q[1];
        if (a == 0) {
            if (b != 0) add(-d / b);
        } else {
            const auto discriminant = b * b - 4 * a * d;
            if (discriminant >= 0) {
                const auto root = std::sqrt(discriminant);
                add((-b - root) / (2 * a));
                add((-b + root) / (2 * a));
            }
        }
        std::sort(boundaries.begin(), boundaries.end());
        for (const auto t : boundaries) consider(segment.low + width * t);
        for (std::size_t i = 0; i + 1 < boundaries.size(); ++i) {
            auto left = boundaries[i], right = boundaries[i + 1];
            auto fl = derivative(left);
            const auto fr = derivative(right);
            if ((fl < 0) == (fr < 0) || fl == 0 || fr == 0) continue;
            for (int iteration = 0; iteration < 64; ++iteration) {
                const auto mid = (left + right) / 2;
                const auto fm = derivative(mid);
                if ((fl < 0) == (fm < 0)) { left = mid; fl = fm; }
                else right = mid;
            }
            consider(segment.low + width * ((left + right) / 2));
        }
    }
    return best;
}

}
