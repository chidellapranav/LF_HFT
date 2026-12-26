#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace scenario {
struct Assumptions {
    double price = 0;
    double capital = 100000;
    int sessions = 21;
    int paths = 10000;
    double annual_return = 0;
    double annual_volatility = 0.25;
    double dividend_yield = 0;
    double cost_bps = 20;
    double stop_loss = 0;
    double take_profit = 0;
    std::uint64_t seed = 42;
};

struct Stress {
    std::string name;
    double annual_return = 0, volatility = 0, cost_bps = 0, first_day_gap = 0;
    bool heavy_tails = false;
};

struct Result {
    Stress stress;
    double p05 = 0, median = 0, p95 = 0, mean = 0, tail_mean = 0;
    double loss_probability = 0, loss_probability_low = 0, loss_probability_high = 0, drawdown_probability = 0;
    double stop_probability = 0, target_probability = 0;
    double price_p05 = 0, price_median = 0, price_p95 = 0;
    long long shares = 0;
    double unused_cash = 0;
};

void validate(const Assumptions& inputs);
std::vector<Stress> stress_cases(const Assumptions& inputs);
Result simulate(const Assumptions& inputs, const Stress& stress);
std::vector<Result> run(const Assumptions& inputs);
int parse_holding_period(const std::string& value, const std::string& duration);
}
