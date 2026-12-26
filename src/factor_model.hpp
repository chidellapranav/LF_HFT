#pragma once
#include "quant.hpp"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace factor {
using History = std::map<std::string,std::vector<quant::Bar>>;
struct Point { std::string symbol, date, name; double value; };
struct FeatureEffect { std::string name, group; double value=0, contribution=0; bool present=false; };
struct StressResult {
    std::string name;
    double best=0,worst=0,low=0,median=0,high=0,average=0,loss_chance=0,tail_loss=0;
    double target75=0,target90=0,adverse10=0,drawdown_chance=0;
    std::size_t changed=0;
};
struct Forecast {
    bool fitted=false, validated=false, direct=false;
    std::string reason, decision="WAIT", last_date, source;
    int requested_sessions=0, modeled_sessions=0;
    std::size_t training_rows=0, validation_rows=0, independent_windows=0, features=0, current_features=0;
    std::size_t fundamental_features=0, macro_features=0, training_symbols=0;
    double model_mae=0, baseline_mae=0, direction_accuracy=0, skill=0, ridge_weight=1, reference_price=0, cost_fraction=0;
    std::size_t independent_entry_signals=0;
    double heldout_trade_mean=0, heldout_trade_win_rate=0, training_fraction=1;
    double heldout_win_lower=0, market_trend_20=0, market_trend_60=0, volatility_floor=0, max_regime_z=0, short_confirmation=0, risk_off_tail_loss=0, regime_drift_cap=0;
    bool broad_market_available=false, risk_off=false, regime_outside=false, short_confirmation_ready=false;
    std::vector<FeatureEffect> effects;
    std::vector<std::string> gaps;
    std::vector<StressResult> scenarios;
};

// Point dates are actual availability dates, not fiscal period ends.
std::vector<Point> read_points(const std::string& filename);
Forecast forecast(const History& history,const std::vector<Point>& points,const std::string& symbol,const std::string& asof,int sessions,double price,double cost_bps,bool actual_data,const std::string& source,int paths=10000);
}
