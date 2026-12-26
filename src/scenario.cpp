#include "scenario.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <numeric>
#include <random>
#include <regex>
#include <stdexcept>

namespace scenario {
namespace {
constexpr double days_per_year = 252.0;

double percentile(const std::vector<double>& sorted,double probability) {
    const double position = probability * static_cast<double>(sorted.size()-1);
    const auto lower = static_cast<std::size_t>(position);
    const auto upper = std::min(lower+1,sorted.size()-1);
    return sorted[lower]+(sorted[upper]-sorted[lower])*(position-lower);
}
bool between(double value,double low,double high) { return std::isfinite(value) && value>=low && value<=high; }
}

void validate(const Assumptions& a) {
    if (!between(a.price,0.01,1e9) || !between(a.capital,100,1e12)) throw std::invalid_argument("Entry price and investment amount must be positive INR values");
    if (a.sessions<5 || a.sessions>1260) throw std::invalid_argument("Holding period must be 5-1260 trading sessions");
    if (a.paths<100 || a.paths>50000) throw std::invalid_argument("Simulation paths must be 100-50,000");
    if (!between(a.annual_return,-0.90,2.00) || !between(a.annual_volatility,0,1.50) || !between(a.dividend_yield,0,0.30) || !between(a.cost_bps,0,500)) throw std::invalid_argument("Annual return: -90% to 200%; volatility: 0-150%; dividend yield: 0-30%; costs: 0-500 bps per side");
    if (!between(a.stop_loss,0,0.95) || !between(a.take_profit,0,10)) throw std::invalid_argument("Stop loss: 0-95%; profit target: 0-1000%; zero disables either");
    if (a.capital<a.price*(1+a.cost_bps/10000)) throw std::invalid_argument("Investment amount cannot buy one whole share after assumed costs");
}

std::vector<Stress> stress_cases(const Assumptions& a) {
    return {
        {"Base assumptions",a.annual_return,a.annual_volatility,a.cost_bps,0},
        {"Lower growth",std::max(-0.95,a.annual_return-0.15),a.annual_volatility,a.cost_bps,0},
        {"Higher growth",std::min(2.50,a.annual_return+0.15),a.annual_volatility,a.cost_bps,0},
        {"Volatility +50%",a.annual_return,a.annual_volatility*1.5,a.cost_bps,0},
        {"Rare large price shocks",a.annual_return,a.annual_volatility,a.cost_bps,0,true},
        {"Day-one 10% gap down",a.annual_return,a.annual_volatility*1.25,a.cost_bps,-0.10},
        {"Higher trading costs",a.annual_return,a.annual_volatility,a.cost_bps*2,0}
    };
}

Result simulate(const Assumptions& a,const Stress& s) {
    validate(a);
    if (!between(s.annual_return,-0.95,2.50) || !between(s.volatility,0,2.25) || !between(s.cost_bps,0,1000) || !between(s.first_day_gap,-0.95,1)) throw std::invalid_argument("Invalid stress scenario");
    Result result; result.stress=s;
    const double cost=s.cost_bps/10000;
    result.shares=static_cast<long long>(std::floor(a.capital/(a.price*(1+cost))));
    result.unused_cash=a.capital-result.shares*a.price*(1+cost);
    const double sigma=s.volatility/std::sqrt(days_per_year);
    // The two-normal mixture increases kurtosis while preserving daily shock variance.
    constexpr double shock_probability=0.05,shock_scale=3.0;
    const double calm_scale=std::sqrt((1-shock_probability*shock_scale*shock_scale)/(1-shock_probability));
    const double log_moment=s.heavy_tails?std::log((1-shock_probability)*std::exp(0.5*sigma*sigma*calm_scale*calm_scale)+shock_probability*std::exp(0.5*sigma*sigma*shock_scale*shock_scale)):0.5*sigma*sigma;
    const double daily_drift=std::log1p(s.annual_return)/days_per_year-log_moment;
    const double daily_yield=a.dividend_yield/days_per_year;
    std::mt19937_64 rng(a.seed);
    std::mt19937_64 regime_rng(a.seed^0x9e3779b97f4a7c15ULL);
    std::normal_distribution<double> normal(0,1);
    std::bernoulli_distribution shock_day(shock_probability);
    std::vector<double> pnl, terminal_prices;
    pnl.reserve(a.paths); terminal_prices.reserve(a.paths);
    int losses=0, drawdowns=0, stops=0, targets=0;

    for (int i=0;i<a.paths;++i) {
        double price=a.price,cash=result.unused_cash,peak=a.capital,max_drawdown=0;
        bool exited=result.shares==0;
        double value=cash+result.shares*price*(1-cost);
        for (int day=0;day<a.sessions;++day) {
            const double z=normal(rng); // Draw even after an exit so cases share the same shocks.
            if (day==0) price*=1+s.first_day_gap;
            const double scale=s.heavy_tails?(shock_day(regime_rng)?shock_scale:calm_scale):1.0;
            price*=std::exp(daily_drift+sigma*z*scale);
            if (!std::isfinite(price) || price<=0) throw std::runtime_error("Price overflow in simulation; reduce horizon or volatility");
            if (!exited) {
                cash+=result.shares*price*daily_yield;
                value=cash+result.shares*price*(1-cost);
                peak=std::max(peak,value);
                max_drawdown=std::max(max_drawdown,1-value/peak);
                if (a.stop_loss>0 && price<=a.price*(1-a.stop_loss)) { exited=true; ++stops; }
                else if (a.take_profit>0 && price>=a.price*(1+a.take_profit)) { exited=true; ++targets; }
            }
        }
        const double profit=value-a.capital;
        pnl.push_back(profit); terminal_prices.push_back(price);
        losses+=profit<0; drawdowns+=max_drawdown+1e-12>=0.10;
    }
    std::sort(pnl.begin(),pnl.end()); std::sort(terminal_prices.begin(),terminal_prices.end());
    result.p05=percentile(pnl,0.05);result.median=percentile(pnl,0.50);result.p95=percentile(pnl,0.95);
    result.price_p05=percentile(terminal_prices,0.05);result.price_median=percentile(terminal_prices,0.50);result.price_p95=percentile(terminal_prices,0.95);
    result.mean=std::accumulate(pnl.begin(),pnl.end(),0.0)/a.paths;
    const auto tail=std::max<std::size_t>(1,pnl.size()/20);
    result.tail_mean=std::accumulate(pnl.begin(),pnl.begin()+static_cast<std::ptrdiff_t>(tail),0.0)/tail;
    result.loss_probability=static_cast<double>(losses)/a.paths;
    // Wilson score interval half-width; remains non-zero even if no losses are observed.
    const double n=a.paths,z95=1.96,p=result.loss_probability;
    const double center=(p+z95*z95/(2*n))/(1+z95*z95/n);
    const double half=z95*std::sqrt((p*(1-p)+z95*z95/(4*n))/n)/(1+z95*z95/n);
    result.loss_probability_low=std::max(0.0,center-half);
    result.loss_probability_high=std::min(1.0,center+half);
    result.drawdown_probability=static_cast<double>(drawdowns)/a.paths;
    result.stop_probability=static_cast<double>(stops)/a.paths;
    result.target_probability=static_cast<double>(targets)/a.paths;
    return result;
}

std::vector<Result> run(const Assumptions& inputs) {
    validate(inputs);
    std::vector<Result> results;
    for(const auto& stress:stress_cases(inputs)) results.push_back(simulate(inputs,stress));
    return results;
}

int parse_holding_period(const std::string& value,const std::string& duration) {
    std::smatch match;
    if (!std::regex_match(value,match,std::regex(R"(^\s*([0-9]{1,4})\s*(d|days?|w|weeks?|m|months?|y|years?)?\s*$)",std::regex::icase))) throw std::invalid_argument("Use a holding period such as 3w, 30d, 2m or 5y");
    const int count=std::stoi(match[1]);
    std::string unit=match[2];
    if (!unit.empty()) unit[0]=static_cast<char>(std::tolower(static_cast<unsigned char>(unit[0])));
    const int multiplier=unit.empty()||unit[0]=='d'?1:unit[0]=='w'?5:unit[0]=='m'?21:252;
    const int sessions=count*multiplier;
    if (duration=="SHORT" && (sessions<5 || sessions>42)) throw std::invalid_argument("SHORT duration must be 5-42 trading sessions (1 week to 2 months)");
    if (duration=="LONG" && (sessions<43 || sessions>1260)) throw std::invalid_argument("LONG duration must be 43-1260 trading sessions (over 2 months to 5 years)");
    if (duration!="SHORT" && duration!="LONG") throw std::invalid_argument("Choose SHORT or LONG investment duration");
    return sessions;
}
}
