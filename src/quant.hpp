#pragma once
#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace quant {
struct Bar { std::string date; double open, high, low, close, volume; double sentiment = 0; };
using Features = std::array<double, 8>;
struct Settings {
    double buy = 0.56, sell = 0.44, fee_bps = 12, slip_bps = 8;
    double position_cap = 0.20, exposure_cap = 0.80, drawdown_cap = 0.15;
};
struct Signal {
    bool ready = false;
    double probability = 0.5;
    std::size_t samples = 0;
    std::string action = "WAIT", reason;
};
struct Evaluation {
    bool ready = false;
    double strategy = 0, benchmark = 0, accuracy = 0, brier = 0, drawdown = 0;
    std::size_t samples = 0, trades = 0;
};
Signal signal(const std::vector<Bar>& bars, const Settings& settings);
Signal holding_signal(const std::vector<Bar>& bars, const Settings& settings, int sessions);
Evaluation evaluate(const std::vector<Bar>& bars, const Settings& settings);
}
