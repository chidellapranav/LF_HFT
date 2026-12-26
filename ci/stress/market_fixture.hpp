#pragma once

#include "factor_model.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace stress_fixture {
inline constexpr int sessions = 1040;
inline const std::vector<std::string> symbols = {"SIM01", "SIM02", "SIM03", "SIM04", "SIM05", "SIM06"};

struct Dataset {
    factor::History prices;
    std::vector<factor::Point> factors;
};

inline std::string iso(std::chrono::sys_days day) {
    const std::chrono::year_month_day date{day};
    std::ostringstream out;
    out << int(date.year()) << '-' << std::setfill('0') << std::setw(2) << unsigned(date.month())
        << '-' << std::setw(2) << unsigned(date.day());
    return out.str();
}

inline Dataset market(const std::string& regime, unsigned seed, int count=sessions, int evaluation_start=440) {
    using namespace std::chrono;
    Dataset data;
    std::mt19937_64 random(seed);
    std::normal_distribution<double> normal(0, 1);
    std::vector<double> price{100, 220, 350, 500, 850, 1250};
    std::vector<double> business(symbols.size());
    double gold=1800, oil=80, copper=8500, fx=75;
    sys_days date = year{2020}/1/1;
    for (int i=0; i<count; ++date) {
        const weekday wd{date};
        if (wd == Saturday || wd == Sunday) continue;
        const std::string day=iso(date);
        const bool evaluation=i>=evaluation_start;
        const int evaluation_day=i-evaluation_start;
        const double cycle=std::sin(i/40.0);
        double drift=.0003 + .0008*cycle, volatility=.009, gap=0;
        double repo=5+.75*std::sin(i/105.0), fed=3+.8*std::cos(i/130.0);
        if(evaluation) {
            if(regime=="bull") drift+=.0015;
            if(regime=="bear") drift-=.0018;
            if(regime=="sideways") drift=-.0009*cycle;
            if(regime=="volatile") volatility=.028;
            if(regime=="crash") {
                if(evaluation_day==60||evaluation_day==290||evaluation_day==470) gap=-.22;
                if((evaluation_day>=60&&evaluation_day<95)||(evaluation_day>=290&&evaluation_day<325)||(evaluation_day>=470&&evaluation_day<505)) {drift=-.002;volatility=.025;}
            }
            if(regime=="macro") {repo+=1.8;fed+=1.2;drift-=.0007;volatility=.017;}
            if(regime=="liquidity") volatility=.018;
        }
        const double common=normal(random);
        gold*=std::exp(.0003+.006*normal(random));
        oil*=std::exp((regime=="macro"&&evaluation?.0012:0)+.011*normal(random));
        copper*=std::exp(.0001+.007*normal(random));
        fx*=std::exp((regime=="macro"&&evaluation?.0006:.0001)+.002*normal(random));
        if(i%5==0) {
            for(const auto& [name,value]:std::map<std::string,double>{{"repo_rate",repo},{"fed_rate",fed},{"gold_usd",gold},{"oil_usd",oil},{"copper_usd",copper},{"usd_inr",fx}})
                data.factors.push_back({"GLOBAL",day,name,value});
        }
        for(std::size_t s=0;s<symbols.size();++s) {
            if(i%63==0) {
                business[s]=.07*std::sin(i/90.0+s)+.045*normal(random);
                for(const auto& [name,value]:std::map<std::string,double>{{"revenue_qoq",business[s]},{"profit_qoq",business[s]*1.3},{"net_margin",.14+business[s]*.3},{"debt_equity",.35+.08*s},{"orderbook_qoq",business[s]+.03},{"raw_material_share",.25+.045*s},{"export_share",.10+.07*s}})
                    data.factors.push_back({symbols[s],day,name,value});
            }
            const double overnight=gap + volatility*.25*normal(random);
            const double open=price[s]*std::exp(overnight);
            const double move=drift+business[s]*.008+volatility*(.6*common+.8*normal(random));
            const double close=open*std::exp(move);
            const double spread=std::abs(normal(random))*volatility*.35;
            const double volume=(regime=="liquidity"&&evaluation?10000:1000000)*std::exp(.35*normal(random));
            data.prices[symbols[s]].push_back({day,open,std::max(open,close)*std::exp(spread),std::min(open,close)*std::exp(-spread),close,volume});
            price[s]=close;
        }
        ++i;
    }
    return data;
}
}
