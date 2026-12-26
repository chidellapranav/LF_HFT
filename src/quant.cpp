#include "quant.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace quant {
namespace {
constexpr std::array<const char*, 8> names{"5-day momentum", "20-day momentum", "60-day momentum", "20-day trend", "20-day volatility", "relative volume", "RSI-14", "as-of-close event sentiment"};
struct Sample { Features x; double y; double future_return; };
struct Model { Features center{}, scale{}; std::array<double, 9> weights{}; };
double logistic(double value) { return 1 / (1 + std::exp(-std::clamp(value, -30.0, 30.0))); }

Features features(const std::vector<Bar>& bars, std::size_t i) {
    const double price = bars[i].close;
    double average = 0, volume = 0, gain = 0, loss = 0;
    std::array<double, 20> returns{};
    for (std::size_t k = 0; k < 20; ++k) {
        const auto j = i - 19 + k;
        average += bars[j].close / 20;
        volume += bars[j].volume / 20;
        returns[k] = bars[j].close / bars[j - 1].close - 1;
        if (k >= 6) { gain += std::max(0.0, returns[k]); loss += std::max(0.0, -returns[k]); }
    }
    const double mean = std::accumulate(returns.begin(), returns.end(), 0.0) / 20;
    double variance = 0;
    for (double value : returns) variance += (value - mean) * (value - mean) / 20;
    return {price / bars[i - 5].close - 1, price / bars[i - 20].close - 1,
            price / bars[i - 60].close - 1, price / average - 1, std::sqrt(variance),
            std::log((bars[i].volume + 1) / (volume + 1)), gain + loss > 0 ? gain / (gain + loss) - 0.5 : 0, bars[i].sentiment};
}

std::vector<Sample> observations(const std::vector<Bar>& bars) {
    std::vector<Sample> result;
    for (std::size_t i = 60; i + 2 < bars.size(); ++i) {
        // After close t, forecast next open to the following open.
        const double ret = bars[i + 2].open / bars[i + 1].open - 1;
        result.push_back({features(bars, i), ret > 0 ? 1.0 : 0.0, ret});
    }
    return result;
}

Features standardized(const Model& model, const Features& x) {
    Features result{};
    for (std::size_t j = 0; j < x.size(); ++j) result[j] = std::clamp((x[j] - model.center[j]) / model.scale[j], -8.0, 8.0);
    return result;
}

double score(const Model& model, const Features& x) {
    return logistic(std::inner_product(x.begin(), x.end(), model.weights.begin() + 1, model.weights[0]));
}

Model train(const std::vector<Sample>& samples, std::size_t count) {
    Model model;
    const double n = static_cast<double>(count);
    for (std::size_t i = 0; i < count; ++i)
        for (std::size_t j = 0; j < names.size(); ++j) model.center[j] += samples[i].x[j] / n;
    for (std::size_t i = 0; i < count; ++i)
        for (std::size_t j = 0; j < names.size(); ++j) model.scale[j] += std::pow(samples[i].x[j] - model.center[j], 2) / n;
    for (double& value : model.scale) value = value > 1e-20 ? std::sqrt(value) : 1;
    std::vector<Features> rows;
    rows.reserve(count);
    for (std::size_t i = 0; i < count; ++i) rows.push_back(standardized(model, samples[i].x));
    for (int epoch = 0; epoch < 160; ++epoch) {
        std::array<double, 9> gradient{};
        for (std::size_t i = 0; i < count; ++i) {
            const double error = score(model, rows[i]) - samples[i].y;
            gradient[0] += error;
            for (std::size_t j = 0; j < names.size(); ++j) gradient[j + 1] += error * rows[i][j];
        }
        for (std::size_t j = 0; j < gradient.size(); ++j) model.weights[j] -= 0.14 * (gradient[j] / n + (j == 0 ? 0 : 0.035 * model.weights[j]));
    }
    return model;
}
Signal classify(const std::vector<Bar>& bars,const Settings& settings,const std::vector<Sample>& samples) {
    if (samples.size() < 60) return {};
    auto model = train(samples, samples.size());
    auto x = standardized(model, features(bars, bars.size() - 1));
    double probability = score(model, x);
    Features contributions{};
    for (std::size_t j = 0; j < names.size(); ++j) contributions[j] = x[j] * model.weights[j + 1];
    auto driver = std::max_element(contributions.begin(), contributions.end(), [](double a, double b) { return std::abs(a) < std::abs(b); });
    const auto index = static_cast<std::size_t>(driver - contributions.begin());
    return {true, probability, samples.size(), probability >= settings.buy ? "BUY" : probability <= settings.sell ? "SELL" : "HOLD",
            std::string(names[index]) + (*driver >= 0 ? " supports forecast" : " weighs on forecast")};
}
}

Signal signal(const std::vector<Bar>& bars,const Settings& settings) {
    return classify(bars,settings,observations(bars));
}

Signal holding_signal(const std::vector<Bar>& bars,const Settings& settings,int sessions) {
    const double cost=(settings.fee_bps+settings.slip_bps)/10000;
    if(sessions<1||sessions>1260||!std::isfinite(cost)||cost<0||cost>.05)return{};
    std::vector<Sample> samples;
    for(std::size_t i=60;i+static_cast<std::size_t>(sessions)<bars.size();++i){
        const double net=bars[i+sessions].close/bars[i+1].open*(1-cost)/(1+cost)-1;
        if(std::isfinite(net))samples.push_back({features(bars,i),net>0?1.0:0.0,net});
    }
    return classify(bars,settings,samples);
}

Evaluation evaluate(const std::vector<Bar>& bars, const Settings& settings) {
    const auto samples = observations(bars);
    const std::size_t start = std::max<std::size_t>(61, samples.size() * 6 / 10);
    if (samples.size() < start + 20) return {};
    Evaluation result;
    result.ready = true;
    result.samples = samples.size() - start;
    double equity = 1, benchmark = 1, peak = 1;
    const double cost = (settings.fee_bps + settings.slip_bps) / 10000;
    bool held = false;
    Model model;
    for (std::size_t i = start; i < samples.size(); ++i) {
        // At close t the preceding label still depends on the next open. Purge it.
        if ((i - start) % 20 == 0) model = train(samples, i - 1);
        const auto& sample = samples[i];
        const double p = score(model, standardized(model, sample.x));
        result.accuracy += ((p >= 0.5) == (sample.y > 0)) ? 1.0 : 0.0;
        result.brier += std::pow(p - sample.y, 2);
        const bool target = p >= settings.buy || (p > settings.sell && held);
        if (target != held) { equity *= 1 - cost; ++result.trades; }
        held = target;
        if (held) equity *= 1 + sample.future_return;
        benchmark *= 1 + sample.future_return;
        if (i + 1 == samples.size() && held) { equity *= 1 - cost; ++result.trades; }
        peak = std::max(peak, equity);
        result.drawdown = std::max(result.drawdown, 1 - equity / peak);
    }
    result.strategy = equity - 1;
    result.benchmark = benchmark - 1;
    result.accuracy /= static_cast<double>(result.samples);
    result.brier /= static_cast<double>(result.samples);
    return result;
}
}
