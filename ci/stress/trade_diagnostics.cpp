#include "market_fixture.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
constexpr int trades_per_environment = 80;
constexpr int trade_count = 2 * trades_per_environment;
constexpr int loss_limit_percent = 15;
constexpr double cost_bps = 20;
constexpr double cost = cost_bps / 10000;
constexpr unsigned default_seed = 2026122601u;

struct Plan {
    int pair;
    unsigned market_seed;
    int symbol_index, horizon, signal_index, history_sessions, evaluation_start;
};

std::vector<Plan> make_plan(unsigned seed) {
    std::mt19937_64 rng(seed);
    std::vector<int> horizons;
    for(int horizon:{5,21,42,126})for(int n=0;n<trades_per_environment/4;++n)horizons.push_back(horizon);
    std::shuffle(horizons.begin(),horizons.end(),rng);
    std::uniform_int_distribution<unsigned> seeds(1,std::numeric_limits<unsigned>::max());
    std::uniform_int_distribution<int> tickers(0,static_cast<int>(stress_fixture::symbols.size())-1);
    std::set<unsigned> used_seeds;
    std::vector<Plan> plans;
    for(int i=0;i<trades_per_environment;++i) {
        unsigned market_seed;
        do {market_seed=seeds(rng);} while(!used_seeds.insert(market_seed).second);
        const int horizon=horizons[i];
        const int count=horizon>42?2300:stress_fixture::sessions;
        const int start=horizon>42?1500:440;
        std::uniform_int_distribution<int> dates(start,count-horizon-1);
        plans.push_back({i+1,market_seed,tickers(rng),horizon,dates(rng),count,start});
    }
    return plans;
}

struct Trial {
    int id;
    Plan plan;
    std::string regime,symbol,signal_date,entry_date,exit_date,error;
    double entry=0,exit=0,gross_pnl=0,fees=0,net_pnl=0,net_return=0,adverse=0,favorable=0,drawdown=0,decision_ms=0;
    factor::Forecast forecast;
    bool approved=false;
};

Trial simulate(int id,const Plan& plan,const std::string& regime,int paths) {
    const auto data=stress_fixture::market(regime,plan.market_seed,plan.history_sessions,plan.evaluation_start);
    Trial trial{};trial.id=id;trial.plan=plan;trial.regime=regime;
    trial.symbol=stress_fixture::symbols.at(plan.symbol_index);
    const auto& bars=data.prices.at(trial.symbol);
    const auto& signal=bars.at(plan.signal_index);
    const auto& entry=bars.at(plan.signal_index+1);
    const auto& exit=bars.at(plan.signal_index+plan.horizon);
    trial.signal_date=signal.date;trial.entry_date=entry.date;trial.exit_date=exit.date;
    trial.entry=entry.open;trial.exit=exit.close;
    // One share per trial. The denominator includes the entry fee.
    trial.gross_pnl=trial.exit-trial.entry;
    trial.fees=cost*(trial.entry+trial.exit);
    trial.net_pnl=trial.gross_pnl-trial.fees;
    trial.net_return=trial.net_pnl/(trial.entry*(1+cost));
    double low=trial.entry,high=trial.entry,prior_peak=trial.entry;
    for(int i=plan.signal_index+1;i<=plan.signal_index+plan.horizon;++i) {
        const auto& bar=bars.at(i);
        low=std::min(low,bar.low);high=std::max(high,bar.high);
        // Use the peak known before the day's low; daily OHLC does not establish intraday ordering.
        trial.drawdown=std::max(trial.drawdown,1-bar.low/prior_peak);
        prior_peak=std::max(prior_peak,bar.high);
    }
    trial.adverse=low/trial.entry-1;trial.favorable=high/trial.entry-1;
    try {
        const auto start=std::chrono::steady_clock::now();
        // The isolated fixture exercises the production decision logic, never a real-data trade.
        trial.forecast=factor::forecast(data.prices,data.factors,trial.symbol,signal.date,plan.horizon,signal.close,cost_bps,true,"Seeded CI synthetic diagnostic",paths);
        trial.decision_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        const auto& f=trial.forecast;
        if(!f.fitted||f.scenarios.size()!=7||!f.direct)trial.error="No fitted direct seven-scenario forecast";
        else {
            for(const auto& s:f.scenarios)if(!std::isfinite(s.average)||!std::isfinite(s.median)||!std::isfinite(s.low)||!std::isfinite(s.high)||!std::isfinite(s.loss_chance)||s.low>s.median||s.median>s.high||s.loss_chance<0||s.loss_chance>1)trial.error="Invalid forecast distribution";
        }
        const double downside=plan.horizon<=42?-.30:-.50;
        if(f.decision=="CONSIDER ENTRY"&&(!f.validated||f.risk_off||f.regime_outside||f.heldout_win_lower<.5||f.risk_off_tail_loss<downside))trial.error="Entry escaped active model safety gates";
        trial.approved=f.decision=="CONSIDER ENTRY"&&trial.error.empty();
    }catch(const std::exception& error){trial.error=error.what();}
    return trial;
}

std::string csv_text(const std::string& s) {
    std::string escaped="\"";
    for(char c:s){if(c=='"')escaped+='"';escaped+=c;}
    return escaped+'"';
}

std::string number(double value) {
    if(!std::isfinite(value))return {};
    std::ostringstream out;out<<std::fixed<<std::setprecision(6)<<value;return out.str();
}
std::string percentage(double value){return std::isfinite(value)?number(100*value):"";}
std::string display(double value) {if(!std::isfinite(value))return "N/A";std::ostringstream out;out<<std::fixed<<std::setprecision(2)<<100*value<<'%';return out.str();}
std::string outcome(double r){return r<0?"LOSS":r>0?"WIN":"FLAT";}

void write_header(std::ostream& out) {
    out<<"trial_id,pair_id,environment,root_seed,market_seed,symbol,holding_sessions,signal_index,signal_date,entry_date,exit_date,quantity,entry_price_inr,exit_price_inr,cost_bps_per_side,gross_pnl_inr,fees_inr,net_pnl_inr,net_return_pct,trade_result,max_adverse_excursion_pct,max_favorable_excursion_pct,prior_peak_drawdown_pct,model_decision,model_approved,model_validated,model_policy_return_pct,predicted_mean_pct,predicted_median_pct,p05_pct,p95_pct,predicted_profit_probability_pct,p05_breach,interval_covered,heldout_win_lower_pct,independent_entry_signals,heldout_skill_pct,risk_off,regime_outside,regime_drift_cap_pct,risk_off_tail_loss_pct,short_confirmation_pct,decision_ms,model_reason,integrity_error\n";
}

void write_trial(std::ostream& out,const Trial& t,unsigned root_seed) {
    const auto& f=t.forecast;
    const bool has=f.fitted&&!f.scenarios.empty();
    out<<t.id<<','<<t.plan.pair<<','<<t.regime<<','<<root_seed<<','<<t.plan.market_seed<<','<<t.symbol<<','<<t.plan.horizon<<','<<t.plan.signal_index<<','<<t.signal_date<<','<<t.entry_date<<','<<t.exit_date<<",1,"
       <<number(t.entry)<<','<<number(t.exit)<<','<<number(cost_bps)<<','<<number(t.gross_pnl)<<','<<number(t.fees)<<','<<number(t.net_pnl)<<','<<percentage(t.net_return)<<','<<outcome(t.net_return)<<','<<percentage(t.adverse)<<','<<percentage(t.favorable)<<','<<percentage(t.drawdown)<<','
       <<csv_text(f.decision)<<','<<t.approved<<','<<f.validated<<','<<percentage(t.approved?t.net_return:0)<<',';
    if(has){const auto& b=f.scenarios.front();out<<percentage(b.average)<<','<<percentage(b.median)<<','<<percentage(b.low)<<','<<percentage(b.high)<<','<<percentage(1-b.loss_chance)<<','<<(t.net_return<b.low)<<','<<(t.net_return>=b.low&&t.net_return<=b.high)<<',';}
    else out<<",,,,,,,";
    out<<(has?percentage(f.heldout_win_lower):"")<<','<<(has?std::to_string(f.independent_entry_signals):"")<<','<<(has?percentage(f.skill):"")<<','<<(has?std::to_string(f.risk_off):"")<<','<<(has?std::to_string(f.regime_outside):"")<<','<<(has?percentage(std::expm1(f.regime_drift_cap)):"")<<','<<(has?percentage(f.risk_off_tail_loss):"")<<','<<(f.short_confirmation_ready?percentage(f.short_confirmation):"")<<','<<number(t.decision_ms)<<','<<csv_text(f.reason)<<','<<csv_text(t.error)<<'\n';
    out.flush();
    if(!out)throw std::runtime_error("Could not write trade diagnostic CSV");
}

struct Metrics {
    std::vector<double> returns;
    int wins=0, losses=0, flat=0, approved=0, approved_losses=0, errors=0, forecasts=0, p05_breaches=0, covered=0;
    double sum=0, positive=0, negative=0, approved_sum=0, profit_probability=0, brier=0, elapsed_ms=0, pnl_inr=0;
    void add(const Trial& t) {
        returns.push_back(t.net_return);sum+=t.net_return;pnl_inr+=t.net_pnl;
        if(t.net_return<0){++losses;negative-=t.net_return;}else if(t.net_return>0){++wins;positive+=t.net_return;}else ++flat;
        if(t.approved){++approved;approved_sum+=t.net_return;approved_losses+=t.net_return<0;}
        errors+=!t.error.empty();elapsed_ms+=t.decision_ms;
        if(t.forecast.fitted&&!t.forecast.scenarios.empty()){
            const auto& b=t.forecast.scenarios.front();const double p=1-b.loss_chance,y=t.net_return>0?1:0;
            ++forecasts;p05_breaches+=t.net_return<b.low;covered+=t.net_return>=b.low&&t.net_return<=b.high;profit_probability+=p;brier+=(p-y)*(p-y);
        }
    }
    static double ratio(double numerator,std::size_t denominator){return denominator?numerator/denominator:std::numeric_limits<double>::quiet_NaN();}
    double mean()const{return ratio(sum,returns.size());}
    double loss_rate()const{return ratio(losses,returns.size());}
    double approved_mean()const{return ratio(approved_sum,approved);}
    double approved_loss_rate()const{return ratio(approved_losses,approved);}
    double median()const{if(returns.empty())return std::numeric_limits<double>::quiet_NaN();auto sorted=returns;std::sort(sorted.begin(),sorted.end());return (sorted[(sorted.size()-1)/2]+sorted[sorted.size()/2])/2;}
    double worst()const{return returns.empty()?std::numeric_limits<double>::quiet_NaN():*std::min_element(returns.begin(),returns.end());}
    double best()const{return returns.empty()?std::numeric_limits<double>::quiet_NaN():*std::max_element(returns.begin(),returns.end());}
    double deviation()const{const auto average=mean();double sum2=0;for(double r:returns)sum2+=(r-average)*(r-average);return std::sqrt(ratio(sum2,returns.size()));}
    bool within_loss_limit()const{return !returns.empty()&&losses*100<=static_cast<int>(returns.size())*loss_limit_percent;}
};

void metrics_csv(std::ostream& out,const std::string& group,int horizon,const Metrics& m) {
    out<<group<<','<<horizon<<','<<m.returns.size()<<','<<m.wins<<','<<m.losses<<','<<m.flat<<','<<percentage(m.loss_rate())<<','<<percentage(m.mean())<<','<<percentage(m.median())<<','<<percentage(m.worst())<<','<<percentage(m.best())<<','<<percentage(m.deviation())<<','<<number(m.negative>0?m.positive/m.negative:std::numeric_limits<double>::quiet_NaN())<<','<<number(m.pnl_inr)<<','<<m.approved<<','<<m.approved_losses<<','<<percentage(m.approved_loss_rate())<<','<<percentage(m.approved_mean())<<','<<percentage(Metrics::ratio(m.approved_sum,m.returns.size()))<<','<<percentage(Metrics::ratio(m.profit_probability,m.forecasts))<<','<<percentage(Metrics::ratio(m.p05_breaches,m.forecasts))<<','<<percentage(Metrics::ratio(m.covered,m.forecasts))<<','<<number(Metrics::ratio(m.brier,m.forecasts))<<','<<number(Metrics::ratio(m.elapsed_ms,m.returns.size()))<<','<<m.errors<<','<<(m.within_loss_limit()?"PASS":"FAIL")<<'\n';
}

bool write_diagnostics(const fs::path& directory,const std::vector<Trial>& trials,unsigned seed,const std::string& revision,int paths,const std::string& error) {
    std::map<std::string,Metrics> groups;
    std::map<std::pair<std::string,int>,Metrics> horizons;
    for(const auto& t:trials){groups[t.regime].add(t);groups["all"].add(t);horizons[{t.regime,t.plan.horizon}].add(t);}
    const auto& all=groups["all"];
    bool complete=all.returns.size()==trade_count&&groups["bull"].returns.size()==trades_per_environment&&groups["bear"].returns.size()==trades_per_environment;
    for(const auto* regime:{"bull","bear"})for(int horizon:{5,21,42,126})complete=complete&&horizons[{regime,horizon}].returns.size()==trades_per_environment/4;
    const bool pass=complete&&error.empty()&&all.errors==0&&all.within_loss_limit();
    std::ofstream csv(directory/"scenario_summary.csv"),md(directory/"performance_diagnostics.md");
    if(!csv||!md)throw std::runtime_error("Cannot create performance diagnostics");
    csv<<"environment,holding_sessions,completed_trades,wins,losses,flat,loss_rate_pct,mean_net_return_pct,median_net_return_pct,worst_net_return_pct,best_net_return_pct,return_stddev_pct,profit_factor,net_pnl_inr_one_share_per_trial,model_approved_trades,model_approved_losses,model_approved_loss_rate_pct,model_approved_mean_return_pct,model_policy_mean_per_opportunity_pct,mean_predicted_profit_probability_pct,p05_breach_rate_pct,p05_p95_interval_coverage_pct,brier_score,mean_model_decision_ms,integrity_errors,loss_limit_result\n";
    md<<"# 160-trade performance diagnostics\n\nMain revision: `"<<revision<<"` | Root seed: `"<<seed<<"` | Monte Carlo paths per scenario: "<<paths<<"\n\n"
      <<"Synthetic long-only one-share trials. Exactly 80 paired pseudo-random opportunities per environment, stratified into 20 trials each at 5, 21, 42 and 126 trading sessions. Paired trials use the same market seed, symbol, entry date and holding period. Entry is next open, exit is horizon close, estimated cost is 20 bps per side. Every trial's hypothetical return is recorded, including WAIT/PASS; model-approved trades and returns from holding cash when the model abstains are shown separately.\n\n"
      <<"**Result: "<<(pass?"PASS":"FAIL")<<"** | Completed: "<<all.returns.size()<<" / "<<trade_count<<" | Losing trades: "<<all.losses<<" | Loss rate: "<<display(all.loss_rate())<<" | Maximum allowed: 24 of 160 (15%). More than 24 fails.\n\n"
      <<"| Environment | Trades | Wins | Losses | Loss rate | Mean net return | Median | Worst | Best | Model-approved | Approved losses | Approved mean | Policy mean/opportunity | 15% diagnostic |\n"
      <<"|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|\n";
    for(const auto* group:{"bull","bear","all"}){
        const auto& m=groups[group];metrics_csv(csv,group,0,m);
        md<<"| "<<group<<" | "<<m.returns.size()<<" | "<<m.wins<<" | "<<m.losses<<" | "<<display(m.loss_rate())<<" | "<<display(m.mean())<<" | "<<display(m.median())<<" | "<<display(m.worst())<<" | "<<display(m.best())<<" | "<<m.approved<<" | "<<m.approved_losses<<" | "<<display(m.approved_mean())<<" | "<<display(Metrics::ratio(m.approved_sum,m.returns.size()))<<" | "<<(m.within_loss_limit()?"PASS":"FAIL")<<" |\n";
    }
    md<<"\n## Holding period diagnostics\n\n| Environment | Sessions | Trades | Loss rate | Mean net return | Approved | Approved loss rate |\n|---|---:|---:|---:|---:|---:|---:|\n";
    for(const auto* regime:{"bull","bear"})for(int horizon:{5,21,42,126}){
        const auto& m=horizons[{regime,horizon}];metrics_csv(csv,regime,horizon,m);
        md<<"| "<<regime<<" | "<<horizon<<" | "<<m.returns.size()<<" | "<<display(m.loss_rate())<<" | "<<display(m.mean())<<" | "<<m.approved<<" | "<<display(m.approved_loss_rate())<<" |\n";
    }
    md<<"\n## Forecast calibration\n\n| Environment | Forecasts | Mean predicted profit probability | Realized win frequency | P05 breach rate | P05-P95 coverage | Brier score | Mean decision time (ms) | Integrity errors |\n|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
    for(const auto* group:{"bull","bear","all"}){
        const auto& m=groups[group];md<<"| "<<group<<" | "<<m.forecasts<<" | "<<display(Metrics::ratio(m.profit_probability,m.forecasts))<<" | "<<display(Metrics::ratio(m.wins,m.returns.size()))<<" | "<<display(Metrics::ratio(m.p05_breaches,m.forecasts))<<" | "<<display(Metrics::ratio(m.covered,m.forecasts))<<" | "<<number(Metrics::ratio(m.brier,m.forecasts))<<" | "<<number(Metrics::ratio(m.elapsed_ms,m.returns.size()))<<" | "<<m.errors<<" |\n";
    }
    if(!complete)md<<"\nFAIL: incomplete 80/80 trade allocation or incorrect holding-period count.\n";
    if(!error.empty())md<<"\nExecution error: "<<error<<"\n";
    md<<"\nOverall gate uses the 160 hypothetical trial losses. Per-environment and model-policy results are diagnostic. CSV percentage fields contain percentage points, not fractions.\n";
    return pass;
}
}

int main(int argc,char** argv) {
    if(argc<3||argc>5){std::cerr<<"Usage: trade_diagnostics OUTPUT_DIR MAIN_SHA [ROOT_SEED] [MONTE_CARLO_PATHS]\n";return 2;}
    const fs::path directory=argv[1];const std::string revision=argv[2];
    unsigned seed=default_seed;int paths=10000;
    try {
        if(argc>=4){std::size_t parsed=0;const auto input=std::stoull(argv[3],&parsed);if(parsed!=std::string(argv[3]).size()||input>std::numeric_limits<unsigned>::max())throw std::invalid_argument("Root seed must be a 32-bit unsigned integer");seed=static_cast<unsigned>(input);}
        if(argc>=5){std::size_t parsed=0;paths=std::stoi(argv[4],&parsed);if(parsed!=std::string(argv[4]).size()||paths<100||paths>50000)throw std::invalid_argument("Paths must be 100 to 50000");}
        fs::create_directories(directory);
        std::ofstream csv(directory/"trade_diagnostics.csv");if(!csv)throw std::runtime_error("Cannot open trade CSV");
        write_header(csv);
        std::vector<Trial> trials;trials.reserve(trade_count);std::string error;
        try {
            Metrics boundary;boundary.returns.resize(trade_count);boundary.losses=24;
            if(!boundary.within_loss_limit())throw std::runtime_error("15-percent boundary must pass at 24 losses");
            boundary.losses=25;
            if(boundary.within_loss_limit())throw std::runtime_error("15-percent boundary must fail at 25 losses");
            const auto plans=make_plan(seed);
            for(const auto& plan:plans)for(const auto* regime:{"bull","bear"}){
                auto trial=simulate(static_cast<int>(trials.size())+1,plan,regime,paths);
                write_trial(csv,trial,seed);
                std::cout<<"Trial "<<trial.id<<'/'<<trade_count<<" | "<<regime<<" | "<<trial.plan.horizon<<" sessions | "<<display(trial.net_return)<<" | "<<trial.forecast.decision<<'\n';
                trials.push_back(std::move(trial));
            }
        }catch(const std::exception& ex){error=ex.what();std::cerr<<error<<'\n';}
        const bool pass=write_diagnostics(directory,trials,seed,revision,paths,error);
        std::cout<<"Diagnostics: "<<(pass?"PASS":"FAIL")<<" | "<<directory.string()<<'\n';
        return pass?0:1;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 2;}
}
