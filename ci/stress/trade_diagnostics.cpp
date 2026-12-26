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
constexpr int default_target = 50;
constexpr int default_max_opportunities = 4000;
constexpr int default_budget_minutes = 30;
constexpr int loss_limit_percent = 15;
constexpr double cost_bps = 20;
constexpr double cost = cost_bps / 10000;
constexpr unsigned default_seed = 2026122601u;

struct Plan {
    int pair;
    unsigned market_seed;
    int symbol_index, horizon, signal_index, history_sessions, evaluation_start;
};

class PlanGenerator {
    std::mt19937_64 rng;
    std::vector<int> horizons;
    std::uniform_int_distribution<unsigned> seeds{1,std::numeric_limits<unsigned>::max()};
    std::uniform_int_distribution<int> tickers{0,static_cast<int>(stress_fixture::symbols.size())-1};
    std::set<unsigned> used_seeds;
    std::size_t position=0;
    int pair=0;
public:
    explicit PlanGenerator(unsigned seed):rng(seed){
        // Preserve the original first 80 pairs; subsequent blocks balance the same four horizons.
        for(int horizon:{5,21,42,126})for(int n=0;n<20;++n)horizons.push_back(horizon);
        std::shuffle(horizons.begin(),horizons.end(),rng);
    }
    Plan next(){
        if(position==horizons.size()){std::shuffle(horizons.begin(),horizons.end(),rng);position=0;}
        unsigned market_seed;
        do{market_seed=seeds(rng);}while(!used_seeds.insert(market_seed).second);
        const int horizon=horizons[position++];
        const int count=horizon>42?2300:stress_fixture::sessions;
        const int start=horizon>42?1500:440;
        std::uniform_int_distribution<int> dates(start,count-horizon-1);
        return {++pair,market_seed,tickers(rng),horizon,dates(rng),count,start};
    }
};

struct Trial {
    int id,trade_id=0;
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
    trial.signal_date=signal.date;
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
        if(f.decision=="CONSIDER ENTRY"&&(!f.validated||f.risk_off||f.regime_outside||f.heldout_win_lower<.5||f.risk_off_tail_loss<downside||(plan.horizon>42&&(!f.short_confirmation_ready||f.short_confirmation<.5))))trial.error="Entry escaped active model safety gates";
        trial.approved=f.decision=="CONSIDER ENTRY"&&trial.error.empty();
    }catch(const std::exception& error){trial.error=error.what();}
    // No entry, exit or future return is evaluated for rejected opportunities.
    if(!trial.approved)return trial;
    const auto& entry=bars.at(plan.signal_index+1);
    const auto& exit=bars.at(plan.signal_index+plan.horizon);
    trial.entry_date=entry.date;trial.exit_date=exit.date;
    trial.entry=entry.open;trial.exit=exit.close;
    // One share per approved trade. The denominator includes the entry fee.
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
    out<<"trade_id,opportunity_id,pair_id,environment,root_seed,market_seed,symbol,holding_sessions,signal_index,signal_date,entry_date,exit_date,quantity,entry_price_inr,exit_price_inr,cost_bps_per_side,gross_pnl_inr,fees_inr,net_pnl_inr,net_return_pct,trade_result,max_adverse_excursion_pct,max_favorable_excursion_pct,prior_peak_drawdown_pct,model_decision,model_approved,model_validated,predicted_mean_pct,predicted_median_pct,p05_pct,p95_pct,predicted_profit_probability_pct,p05_breach,interval_covered,heldout_win_lower_pct,independent_entry_signals,heldout_skill_pct,risk_off,regime_outside,regime_drift_cap_pct,risk_off_tail_loss_pct,short_confirmation_pct,decision_ms,model_reason,integrity_error\n";
}

void write_trial(std::ostream& out,const Trial& t,unsigned root_seed) {
    const auto& f=t.forecast;
    if(!t.approved||t.trade_id<=0||!f.fitted||f.scenarios.empty()||!t.error.empty())throw std::runtime_error("Only approved complete trades may be written to the trade CSV");
    out<<t.trade_id<<','<<t.id<<','<<t.plan.pair<<','<<t.regime<<','<<root_seed<<','<<t.plan.market_seed<<','<<t.symbol<<','<<t.plan.horizon<<','<<t.plan.signal_index<<','<<t.signal_date<<','<<t.entry_date<<','<<t.exit_date<<",1,"
       <<number(t.entry)<<','<<number(t.exit)<<','<<number(cost_bps)<<','<<number(t.gross_pnl)<<','<<number(t.fees)<<','<<number(t.net_pnl)<<','<<percentage(t.net_return)<<','<<outcome(t.net_return)<<','<<percentage(t.adverse)<<','<<percentage(t.favorable)<<','<<percentage(t.drawdown)<<','
       <<csv_text(f.decision)<<','<<t.approved<<','<<f.validated<<',';
    const auto& b=f.scenarios.front();out<<percentage(b.average)<<','<<percentage(b.median)<<','<<percentage(b.low)<<','<<percentage(b.high)<<','<<percentage(1-b.loss_chance)<<','<<(t.net_return<b.low)<<','<<(t.net_return>=b.low&&t.net_return<=b.high)<<',';
    out<<percentage(f.heldout_win_lower)<<','<<f.independent_entry_signals<<','<<percentage(f.skill)<<','<<f.risk_off<<','<<f.regime_outside<<','<<percentage(std::expm1(f.regime_drift_cap))<<','<<percentage(f.risk_off_tail_loss)<<','<<(f.short_confirmation_ready?percentage(f.short_confirmation):"")<<','<<number(t.decision_ms)<<','<<csv_text(f.reason)<<','<<csv_text(t.error)<<'\n';
    out.flush();
    if(!out)throw std::runtime_error("Could not write trade diagnostic CSV");
}

void write_opportunity_header(std::ostream& out){
    out<<"opportunity_id,trade_id,pair_id,environment,root_seed,market_seed,symbol,holding_sessions,signal_index,signal_date,model_decision,model_approved,model_validated,predicted_mean_pct,predicted_median_pct,p05_pct,p95_pct,predicted_profit_probability_pct,heldout_win_lower_pct,risk_off,regime_outside,decision_ms,model_reason,integrity_error\n";
}

void write_opportunity(std::ostream& out,const Trial& t,unsigned root_seed){
    const auto& f=t.forecast;const bool has=f.fitted&&!f.scenarios.empty();
    out<<t.id<<','<<(t.trade_id?std::to_string(t.trade_id):"")<<','<<t.plan.pair<<','<<t.regime<<','<<root_seed<<','<<t.plan.market_seed<<','<<t.symbol<<','<<t.plan.horizon<<','<<t.plan.signal_index<<','<<t.signal_date<<','<<csv_text(f.decision)<<','<<t.approved<<','<<f.validated<<',';
    if(has){const auto& b=f.scenarios.front();out<<percentage(b.average)<<','<<percentage(b.median)<<','<<percentage(b.low)<<','<<percentage(b.high)<<','<<percentage(1-b.loss_chance)<<','<<percentage(f.heldout_win_lower)<<','<<f.risk_off<<','<<f.regime_outside<<',';}
    else out<<",,,,,,,,";
    out<<number(t.decision_ms)<<','<<csv_text(f.reason)<<','<<csv_text(t.error)<<'\n';
    out.flush();if(!out)throw std::runtime_error("Could not write opportunity diagnostic CSV");
}

struct Metrics {
    std::vector<double> returns;
    int opportunities=0,waits=0,passes=0,wins=0,losses=0,flat=0,errors=0,forecasts=0,p05_breaches=0,covered=0;
    double sum=0,positive=0,negative=0,profit_probability=0,brier=0,elapsed_ms=0,pnl_inr=0;
    void add(const Trial& t) {
        ++opportunities;errors+=!t.error.empty();elapsed_ms+=t.decision_ms;
        if(!t.approved){waits+=t.forecast.decision=="WAIT";passes+=t.forecast.decision=="PASS";return;}
        returns.push_back(t.net_return);sum+=t.net_return;pnl_inr+=t.net_pnl;
        if(t.net_return<0){++losses;negative-=t.net_return;}else if(t.net_return>0){++wins;positive+=t.net_return;}else ++flat;
        if(t.forecast.fitted&&!t.forecast.scenarios.empty()){
            const auto& b=t.forecast.scenarios.front();const double p=1-b.loss_chance,y=t.net_return>0?1:0;
            ++forecasts;p05_breaches+=t.net_return<b.low;covered+=t.net_return>=b.low&&t.net_return<=b.high;profit_probability+=p;brier+=(p-y)*(p-y);
        }
    }
    static double ratio(double numerator,std::size_t denominator){return denominator?numerator/denominator:std::numeric_limits<double>::quiet_NaN();}
    double mean()const{return ratio(sum,returns.size());}
    double loss_rate()const{return ratio(losses,returns.size());}
    double approval_rate()const{return ratio(static_cast<double>(returns.size()),opportunities);}
    std::size_t rejected()const{return static_cast<std::size_t>(opportunities)-returns.size();}
    double median()const{if(returns.empty())return std::numeric_limits<double>::quiet_NaN();auto sorted=returns;std::sort(sorted.begin(),sorted.end());return (sorted[(sorted.size()-1)/2]+sorted[sorted.size()/2])/2;}
    double worst()const{return returns.empty()?std::numeric_limits<double>::quiet_NaN():*std::min_element(returns.begin(),returns.end());}
    double best()const{return returns.empty()?std::numeric_limits<double>::quiet_NaN():*std::max_element(returns.begin(),returns.end());}
    double deviation()const{const auto average=mean();double sum2=0;for(double r:returns)sum2+=(r-average)*(r-average);return std::sqrt(ratio(sum2,returns.size()));}
    bool within_loss_limit()const{return !returns.empty()&&losses*100<=static_cast<int>(returns.size())*loss_limit_percent;}
    const char* loss_result()const{return returns.empty()?"N/A":within_loss_limit()?"PASS":"FAIL";}
};

void metrics_csv(std::ostream& out,const std::string& group,int horizon,const Metrics& m) {
    out<<group<<','<<horizon<<','<<m.opportunities<<','<<m.returns.size()<<','<<m.rejected()<<','<<m.waits<<','<<m.passes<<','<<percentage(m.approval_rate())<<','<<m.wins<<','<<m.losses<<','<<m.flat<<','<<percentage(m.loss_rate())<<','<<percentage(m.mean())<<','<<percentage(m.median())<<','<<percentage(m.worst())<<','<<percentage(m.best())<<','<<percentage(m.deviation())<<','<<number(m.negative>0?m.positive/m.negative:std::numeric_limits<double>::quiet_NaN())<<','<<number(m.pnl_inr)<<','<<percentage(Metrics::ratio(m.sum,m.opportunities))<<','<<percentage(Metrics::ratio(m.profit_probability,m.forecasts))<<','<<percentage(Metrics::ratio(m.p05_breaches,m.forecasts))<<','<<percentage(Metrics::ratio(m.covered,m.forecasts))<<','<<number(Metrics::ratio(m.brier,m.forecasts))<<','<<number(Metrics::ratio(m.elapsed_ms,m.opportunities))<<','<<m.errors<<','<<m.loss_result()<<'\n';
}

bool write_diagnostics(const fs::path& directory,const std::vector<Trial>& trials,unsigned seed,const std::string& revision,int paths,int target,int max_opportunities,int budget_minutes,const std::string& error) {
    std::map<std::string,Metrics> groups;
    std::map<std::pair<std::string,int>,Metrics> horizons;
    std::map<std::pair<std::string,std::string>,int> rejection_reasons;
    for(const auto& t:trials){groups[t.regime].add(t);groups["all"].add(t);horizons[{t.regime,t.plan.horizon}].add(t);}
    for(const auto& t:trials)if(!t.approved)++rejection_reasons[{t.regime,t.error.empty()?t.forecast.reason:t.error}];
    const auto& all=groups["all"];
    const bool complete=all.returns.size()==static_cast<std::size_t>(target);
    const bool pass=complete&&error.empty()&&all.errors==0&&all.within_loss_limit();
    std::ofstream csv(directory/"scenario_summary.csv"),md(directory/"performance_diagnostics.md");
    if(!csv||!md)throw std::runtime_error("Cannot create performance diagnostics");
    csv<<"environment,holding_sessions,opportunities,completed_trades,rejected_opportunities,waits,passes,approval_rate_pct,wins,losses,flat,loss_rate_pct,mean_net_return_pct,median_net_return_pct,worst_net_return_pct,best_net_return_pct,return_stddev_pct,profit_factor,net_pnl_inr_one_share_per_trade,policy_mean_per_opportunity_pct,mean_predicted_profit_probability_pct,p05_breach_rate_pct,p05_p95_interval_coverage_pct,brier_score,mean_model_decision_ms,integrity_errors,loss_limit_result\n";
    md<<"# "<<target<<" model-approved trade diagnostics\n\nMain revision: `"<<revision<<"` | Root seed: `"<<seed<<"` | Monte Carlo paths per scenario: "<<paths<<"\n\n"
      <<"Synthetic long-only one-share trades. Pseudo-random paired bullish and bearish opportunities use the same market seed, symbol, signal date and holding period (5, 21, 42 or 126 sessions). Only CONSIDER ENTRY signals produce trades; rejected opportunities are logged without evaluating any future returns. Entry is next open, exit is horizon close and cost is 20 bps per side. The accepted trades need not be evenly distributed because model decisions control entry.\n\n"
      <<"**Result: "<<(pass?"PASS":"FAIL")<<"** | Approved trades: "<<all.returns.size()<<" / "<<target<<" | Opportunities: "<<all.opportunities<<" | Rejected: "<<all.rejected()<<" | Losing trades: "<<all.losses<<" | Loss rate: "<<display(all.loss_rate())<<" | Maximum allowed: "<<target*loss_limit_percent/100<<" of "<<target<<" (15%).\n\n"
      <<"Search limits: "<<max_opportunities<<" opportunities or "<<budget_minutes<<" minutes. A run that stops before reaching the requested trades fails completeness.\n\n"
      <<"| Environment | Opportunities | Approved trades | Rejected | Approval rate | Wins | Losses | Loss rate | Mean net return | Median | Worst | Best | Mean per opportunity | 15% diagnostic |\n"
      <<"|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|\n";
    for(const auto* group:{"bull","bear","all"}){
        const auto& m=groups[group];metrics_csv(csv,group,0,m);
        md<<"| "<<group<<" | "<<m.opportunities<<" | "<<m.returns.size()<<" | "<<m.rejected()<<" | "<<display(m.approval_rate())<<" | "<<m.wins<<" | "<<m.losses<<" | "<<display(m.loss_rate())<<" | "<<display(m.mean())<<" | "<<display(m.median())<<" | "<<display(m.worst())<<" | "<<display(m.best())<<" | "<<display(Metrics::ratio(m.sum,m.opportunities))<<" | "<<m.loss_result()<<" |\n";
    }
    md<<"\n## Holding period diagnostics\n\n| Environment | Sessions | Opportunities | Approved trades | Losses | Loss rate | Mean net return |\n|---|---:|---:|---:|---:|---:|---:|\n";
    for(const auto* regime:{"bull","bear"})for(int horizon:{5,21,42,126}){
        const auto& m=horizons[{regime,horizon}];metrics_csv(csv,regime,horizon,m);
        md<<"| "<<regime<<" | "<<horizon<<" | "<<m.opportunities<<" | "<<m.returns.size()<<" | "<<m.losses<<" | "<<display(m.loss_rate())<<" | "<<display(m.mean())<<" |\n";
    }
    md<<"\n## Forecast calibration on approved trades\n\n| Environment | Realized forecasts | Mean predicted profit probability | Realized win frequency | P05 breach rate | P05-P95 coverage | Brier score | Mean opportunity decision time (ms) | Integrity errors |\n|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
    for(const auto* group:{"bull","bear","all"}){
        const auto& m=groups[group];md<<"| "<<group<<" | "<<m.forecasts<<" | "<<display(Metrics::ratio(m.profit_probability,m.forecasts))<<" | "<<display(Metrics::ratio(m.wins,m.returns.size()))<<" | "<<display(Metrics::ratio(m.p05_breaches,m.forecasts))<<" | "<<display(Metrics::ratio(m.covered,m.forecasts))<<" | "<<number(Metrics::ratio(m.brier,m.forecasts))<<" | "<<number(Metrics::ratio(m.elapsed_ms,m.opportunities))<<" | "<<m.errors<<" |\n";
    }
    md<<"\n## Rejected opportunity reasons\n\n| Environment | Reason | Count |\n|---|---|---:|\n";
    for(const auto& [key,count]:rejection_reasons)md<<"| "<<key.first<<" | "<<key.second<<" | "<<count<<" |\n";
    if(!complete)md<<"\nFAIL: requested approved-trade target was not reached.\n";
    if(!error.empty())md<<"\nExecution error: "<<error<<"\n";
    md<<"\nThe overall gate uses only completed model-approved trades. Per-environment results and rejected opportunities are diagnostic. CSV percentage fields contain percentage points.\n";
    return pass;
}
}

int main(int argc,char** argv) {
    if(argc<3||argc>8){std::cerr<<"Usage: trade_diagnostics OUTPUT_DIR MAIN_SHA [ROOT_SEED] [MONTE_CARLO_PATHS] [TARGET_TRADES] [MAX_OPPORTUNITIES] [BUDGET_MINUTES]\n";return 2;}
    const fs::path directory=argv[1];const std::string revision=argv[2];
    unsigned seed=default_seed;int paths=10000,target=default_target,max_opportunities=default_max_opportunities,budget_minutes=default_budget_minutes;
    try {
        if(argc>=4){std::size_t parsed=0;const auto input=std::stoull(argv[3],&parsed);if(parsed!=std::string(argv[3]).size()||input>std::numeric_limits<unsigned>::max())throw std::invalid_argument("Root seed must be a 32-bit unsigned integer");seed=static_cast<unsigned>(input);}
        const auto integer=[](const char* text,int minimum,int maximum,const char* label){std::size_t parsed=0;const int value=std::stoi(text,&parsed);if(parsed!=std::string(text).size()||value<minimum||value>maximum)throw std::invalid_argument(std::string(label)+" is outside its permitted range");return value;};
        if(argc>=5)paths=integer(argv[4],100,50000,"Monte Carlo paths");
        if(argc>=6)target=integer(argv[5],1,10000,"Approved-trade target");
        if(argc>=7)max_opportunities=integer(argv[6],target,50000,"Opportunity limit");
        if(argc>=8)budget_minutes=integer(argv[7],1,35,"Execution budget in minutes");
        if(max_opportunities<target)throw std::invalid_argument("Opportunity limit must be at least the approved-trade target");
        fs::create_directories(directory);
        std::ofstream csv(directory/"trade_diagnostics.csv");if(!csv)throw std::runtime_error("Cannot open trade CSV");
        std::ofstream opportunities(directory/"opportunity_diagnostics.csv");if(!opportunities)throw std::runtime_error("Cannot open opportunity CSV");
        write_header(csv);
        write_opportunity_header(opportunities);
        std::vector<Trial> trials;std::string error;int approved=0;
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::minutes(budget_minutes);
        try {
            Metrics boundary;boundary.returns.resize(static_cast<std::size_t>(target));boundary.losses=target*loss_limit_percent/100;
            if(!boundary.within_loss_limit())throw std::runtime_error("Loss-rate boundary must pass at the maximum permitted number of losses");
            ++boundary.losses;
            if(boundary.within_loss_limit())throw std::runtime_error("Loss-rate boundary must fail above the maximum permitted number of losses");
            PlanGenerator generator(seed);
            while(approved<target&&static_cast<int>(trials.size())<max_opportunities&&std::chrono::steady_clock::now()<deadline){
                const auto plan=generator.next();
                for(const auto* regime:{"bull","bear"}){
                    if(approved==target||static_cast<int>(trials.size())>=max_opportunities||std::chrono::steady_clock::now()>=deadline)break;
                    auto trial=simulate(static_cast<int>(trials.size())+1,plan,regime,paths);
                    if(trial.approved){trial.trade_id=++approved;write_trial(csv,trial,seed);}
                    write_opportunity(opportunities,trial,seed);
                    if(trial.approved||trial.id%25==0)std::cout<<"Opportunities "<<trial.id<<" | approved "<<approved<<'/'<<target<<" | "<<regime<<" | "<<trial.plan.horizon<<" sessions | "<<(trial.approved?display(trial.net_return):trial.forecast.decision)<<'\n'<<std::flush;
                    trials.push_back(std::move(trial));
                }
            }
            if(approved<target)error=static_cast<int>(trials.size())>=max_opportunities?"Opportunity limit reached before obtaining the required approved trades":"Execution budget reached before obtaining the required approved trades";
        }catch(const std::exception& ex){error=ex.what();std::cerr<<error<<'\n';}
        const bool pass=write_diagnostics(directory,trials,seed,revision,paths,target,max_opportunities,budget_minutes,error);
        std::cout<<"Diagnostics: "<<(pass?"PASS":"FAIL")<<" | "<<directory.string()<<'\n';
        return pass?0:1;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 2;}
}
