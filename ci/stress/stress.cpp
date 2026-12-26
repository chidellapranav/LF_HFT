#include "factor_model.hpp"
#include "quant.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
constexpr double benchmark = .08;
constexpr int sessions = 1040;
const std::vector<std::string> symbols = {"SIM01", "SIM02", "SIM03", "SIM04", "SIM05", "SIM06"};

struct Dataset {
    factor::History prices;
    std::vector<factor::Point> factors;
};

std::string iso(std::chrono::sys_days day) {
    const std::chrono::year_month_day date{day};
    std::ostringstream out;
    out << int(date.year()) << '-' << std::setfill('0') << std::setw(2) << unsigned(date.month())
        << '-' << std::setw(2) << unsigned(date.day());
    return out.str();
}

Dataset market(const std::string& regime, unsigned seed,int count=sessions,int evaluation_start=440) {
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

struct Trade {
    unsigned seed;
    std::string symbol, signal, entry, exit;
    double open, close, pnl, forecast, cost;
    double profit_probability=0, p05=0, p95=0, heldout_win_rate=0, win_lower=0, regime_z=0, risk_tail=0;
    bool wizard=false;
};
struct Group {
    std::string model;
    int horizon;
    int considered=0, waits=0, passes=0, fit_failures=0, overlaps=0;
    int fitted=0,economic_decisions=0;
    int risk_off_count=0,outside_count=0,confirmation_blocks=0,calibration_count=0,lower_breaches=0,covered=0,realized_wins=0;
    double total_ms=0, skill=0, direction_accuracy=0, economic_mean=0, economic_win_rate=0, economic_signals=0;
    double estimated_profit=0,brier=0,estimated_median=0,realized_mean=0;
    std::vector<Trade> trades;
    std::map<std::string,int> reasons;
    Group(std::string name,int hold):model(std::move(name)),horizon(hold){}
};

bool batch_pass(double mean,std::size_t losses) {
    return mean+1e-12>=benchmark&&losses==0;
}

std::string percent(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << value*100 << '%';
    return out.str();
}

Trade complete(unsigned seed,const std::string& symbol,const std::vector<quant::Bar>& bars,int index,int hold,double cost,double estimate) {
    const auto& entry=bars.at(index+1);
    const auto& exit=bars.at(index+hold);
    return {seed,symbol,bars.at(index).date,entry.date,exit.date,entry.open,exit.close,exit.close/entry.open*(1-cost)/(1+cost)-1,estimate,cost};
}

bool report(const fs::path& output,const std::string& regime,const std::string& revision,const std::vector<Group>& groups,const std::vector<std::string>& errors,bool finished,int elapsed) {
    fs::create_directories(output);
    std::ofstream summary(output/"stress-results.md"), losses(output/"failed-trades.md");
    if(!summary||!losses) throw std::runtime_error("Cannot create stress reports");
    summary<<"# Stress simulation — "<<regime<<"\n\nMain commit: `"<<revision<<"`\n\n"
        <<"**SYNTHETIC CI FIXTURES ONLY.** The test enables the internal decision gate for the generated data in memory. This is not actual investment performance.\n\n"
        <<"Long-only, entry at the next session open, exit at the chosen horizon close, costs on both sides. Each complete batch of ten trades requires an arithmetic mean net return of at least 8%. Every negative net return fails the trade and the suite. No complete batch means insufficient evidence and fails the suite. Partial batches are reported and their losses still fail.\n\n"
        <<"Elapsed seconds: "<<elapsed<<" | Completed: "<<(finished?"yes":"no")<<"\n\n";
    summary<<"Integrity checks: "<<(finished&&errors.empty()?"PASS":"INCOMPLETE/FAIL")<<" (future-price and factor isolation, synthetic-data gate, missing-fundamental gate, stale-price gate, five-year projection gate, risk-off gate, confidence and stressed-tail gates, distribution invariants, benchmark boundary).\n\n";
    losses<<"# Failed trades — "<<regime<<"\n\nMain commit: `"<<revision<<"`\n\nSynthetic paper trades with negative net returns.\n\n"
          <<"| Model | Holding sessions | Seed | Symbol | Signal | Entry date | Exit date | Entry | Exit | Net return | Cost/side | Predicted profit score | Predicted median | Held-out win rate | P05 | Win lower bound | Regime deviation | Risk-off tail |\n|---|---:|---:|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n";
    bool passed=finished&&errors.empty();
    std::size_t loss_count=0,total_trades=0,passed_batches=0,failed_batches=0;
    for(const auto& group:groups) {
        const auto n=group.trades.size();
        total_trades+=n;
        const auto negative=std::count_if(group.trades.begin(),group.trades.end(),[](const Trade& t){return t.pnl<0;});
        const double total=std::accumulate(group.trades.begin(),group.trades.end(),0.0,[](double sum,const Trade& t){return sum+t.pnl;});
        bool group_pass=n>=10&&negative==0&&group.fit_failures==0;
        summary<<"## "<<group.model<<" / "<<group.horizon<<" sessions\n\n"
               <<"Candidates: "<<group.considered<<" | Completed: "<<n<<" | WAIT/HOLD: "<<group.waits<<" | PASS/SELL: "<<group.passes<<" | Fit failures: "<<group.fit_failures<<" | Losses: "<<negative<<" | Mean net return: "<<(n?percent(total/n):"N/A")<<"\n\n"
               <<"Mean decision time (ms): "<<(group.considered?group.total_ms/group.considered:0)<<" | Fitted decisions: "<<group.fitted<<"\n\n";
        if(group.model=="Wizard factor ML"&&group.fitted){
            summary<<"Mean held-out skill over baseline: "<<percent(group.skill/group.fitted)<<" | Mean held-out direction accuracy: "<<percent(group.direction_accuracy/group.fitted)<<" | Mean independent cost-clearing signals: "<<group.economic_signals/group.fitted<<" | Decisions with economic evidence: "<<group.economic_decisions<<" | Mean held-out net return: "<<(group.economic_decisions?percent(group.economic_mean/group.economic_decisions):"N/A")<<" | Mean held-out net-win frequency: "<<(group.economic_decisions?percent(group.economic_win_rate/group.economic_decisions):"N/A")<<"\n\n";
            summary<<"Risk-off observations: "<<group.risk_off_count<<" | Out-of-range observations: "<<group.outside_count<<" | Long-horizon confirmation failures: "<<group.confirmation_blocks<<" | Overlapping entries skipped: "<<group.overlaps<<"\n\n";
            if(group.calibration_count){const double count=group.calibration_count;
                summary<<"All direct forecast windows (including WAIT/PASS; diagnostic only): "<<group.calibration_count<<" | P05 breaches: "<<percent(group.lower_breaches/count)<<" | P05-P95 interval coverage: "<<percent(group.covered/count)<<" | Predicted profit frequency: "<<percent(group.estimated_profit/count)<<" | Realized profit frequency: "<<percent(group.realized_wins/count)<<" | Brier score: "<<group.brier/count<<" | Mean predicted median: "<<percent(group.estimated_median/count)<<" | Mean realized return: "<<percent(group.realized_mean/count)<<"\n\n";
            }
            if(n){const auto breaches=std::count_if(group.trades.begin(),group.trades.end(),[](const Trade& t){return t.pnl<t.p05;});summary<<"Executed wizard P05 breaches: "<<breaches<<" / "<<n<<" ("<<percent(static_cast<double>(breaches)/n)<<")\n\n";}
        }
        summary
               <<"| Batch | Trades | Average net return | Losses | Benchmark |\n|---:|---:|---:|---:|---|\n";
        for(std::size_t start=0;start<n;start+=10) {
            const auto end=std::min(start+10,n);
            const auto first=group.trades.begin()+static_cast<std::ptrdiff_t>(start), last=group.trades.begin()+static_cast<std::ptrdiff_t>(end);
            const auto count=end-start;
            const double mean=std::accumulate(first,last,0.0,[](double sum,const Trade& t){return sum+t.pnl;})/count;
            const auto batch_losses=std::count_if(first,last,[](const Trade& t){return t.pnl<0;});
            const bool meets=batch_pass(mean,batch_losses);
            if(count==10){if(meets)++passed_batches;else{++failed_batches;group_pass=false;}}
            summary<<"| "<<(start/10+1)<<" | "<<count<<" | "<<percent(mean)<<" | "<<batch_losses<<" | "<<(count<10?"INCOMPLETE":meets?"PASS":"FAIL")<<" |\n";
        }
        if(n<10)summary<<"\n**INSUFFICIENT:** fewer than ten completed trades.\n";
        for(int cohort:{0,1,2}){
            std::size_t cohort_count=0,cohort_losses=0;double cohort_total=0;
            for(const auto& t:group.trades){const int bucket=t.seed<20261226u+104729u*6?0:t.seed<20261226u+104729u*8?1:2;if(bucket==cohort){++cohort_count;cohort_losses+=t.pnl<0;cohort_total+=t.pnl;}}
            summary<<"\n"<<(cohort==0?"Original seed cohort":cohort==1?"First extension cohort":"New unseen seed cohort")<<": "<<cohort_count<<" trades | "<<cohort_losses<<" losses | mean net return "<<(cohort_count?percent(cohort_total/cohort_count):"N/A")<<".\n";
        }
        summary<<"\nGroup status: **"<<(group_pass?"PASS":"FAIL")<<"**\n\n";
        for(const auto& [reason,count]:group.reasons)summary<<"- "<<count<<" × "<<reason<<'\n';
        summary<<"\n| Seed | Symbol | Signal | Entry date | Exit date | Net return | Predicted median | Profit score | P05 | P95 | Trade result |\n|---:|---|---|---|---|---:|---:|---:|---:|---:|---|\n";
        for(const auto& t:group.trades) {
            summary<<"| "<<t.seed<<" | "<<t.symbol<<" | "<<t.signal<<" | "<<t.entry<<" | "<<t.exit<<" | "<<percent(t.pnl)<<" | "<<(t.wizard?percent(t.forecast):"N/A")<<" | "<<percent(t.profit_probability)<<" | "<<(t.wizard?percent(t.p05):"N/A")<<" | "<<(t.wizard?percent(t.p95):"N/A")<<" | "<<(t.pnl<0?"FAIL":"PASS")<<" |\n";
            if(t.pnl<0) {
                ++loss_count;
                losses<<"| "<<group.model<<" | "<<group.horizon<<" | "<<t.seed<<" | "<<t.symbol<<" | "<<t.signal<<" | "<<t.entry<<" | "<<t.exit<<" | "<<std::setprecision(8)<<t.open<<" | "<<t.close<<" | "<<percent(t.pnl)<<" | "<<percent(t.cost)<<" | "<<percent(t.profit_probability)<<" | "<<(t.wizard?percent(t.forecast):"N/A")<<" | "<<(t.wizard?percent(t.heldout_win_rate):"N/A")<<" | "<<(t.wizard?percent(t.p05):"N/A")<<" | "<<(t.wizard?percent(t.win_lower):"N/A")<<" | "<<(t.wizard?std::to_string(t.regime_z):"N/A")<<" | "<<(t.wizard?percent(t.risk_tail):"N/A")<<" |\n";
            }
        }
        summary<<"\nProfit score is the wizard's simulated net-profit probability or the technical classifier's net-profit score.\n\n";
        passed=passed&&group_pass;
    }
    losses<<"\n**Total failed trades: "<<loss_count<<"**\n";
    for(const auto& error:errors)summary<<"- ERROR: "<<error<<'\n';
    summary<<"\nTotal completed trades: "<<total_trades<<" | Losing trades: "<<loss_count<<" | Passed 10-trade batches: "<<passed_batches<<" | Failed 10-trade batches: "<<failed_batches<<"\n\n## Overall result: "<<(passed?"PASS":"FAIL")<<"\n";
    return passed;
}

void verify_forecast(const factor::Forecast& f) {
    if(!f.fitted)return;
    if(f.scenarios.size()!=7)throw std::runtime_error("Missing stress scenario");
    for(const auto& s:f.scenarios) {
        if(!std::isfinite(s.average)||!std::isfinite(s.low)||!std::isfinite(s.high)||!std::isfinite(s.median)||!std::isfinite(s.loss_chance)||s.worst>s.low||s.low>s.median||s.median>s.high||s.high>s.best||s.loss_chance<0||s.loss_chance>1||s.tail_loss>s.low+1e-10||s.adverse10>0)
            throw std::runtime_error("Invalid Monte Carlo ordering, loss probability or tail risk");
    }
    if(!std::isfinite(f.volatility_floor)||f.volatility_floor<=0||!std::isfinite(f.regime_drift_cap)||f.regime_drift_cap>0||f.heldout_win_lower<0||f.heldout_win_lower>f.heldout_trade_win_rate+1e-12)throw std::runtime_error("Invalid uncertainty calibration diagnostics");
    const double downside=f.requested_sessions<=42?-.30:-.50;
    if(f.decision=="CONSIDER ENTRY"&&(!f.validated||f.independent_entry_signals<3||f.heldout_trade_mean<=0||f.heldout_win_lower<.5||f.risk_off||f.regime_outside||f.scenarios.front().tail_loss<downside||f.risk_off_tail_loss<downside||(f.requested_sessions>42&&(!f.short_confirmation_ready||f.short_confirmation<.5))))throw std::runtime_error("Entry escaped the economic, regime or downside validation gate");
}
}

int main(int argc,char** argv) {
    if(argc!=8) {std::cerr<<"Usage: stress REGIME REPORT_DIR MAIN_SHA WINDOWS SEEDS PATHS BUDGET_MINUTES\n";return 2;}
    const std::string regime=argv[1], revision=argv[3];
    const fs::path output=argv[2];
    const int windows=std::stoi(argv[4]), seeds=std::stoi(argv[5]), paths=std::stoi(argv[6]), budget=std::stoi(argv[7]);
    const std::vector<std::string> regimes={"normal","bull","bear","sideways","crash","volatile","macro","liquidity"};
    if(std::find(regimes.begin(),regimes.end(),regime)==regimes.end()||windows<2||windows>100||seeds<1||seeds>10||paths<100||paths>50000||budget<1||budget>35)return 2;
    const auto started=std::chrono::steady_clock::now();
    const auto elapsed=[&]{return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now()-started).count());};
    std::vector<Group> groups;
    for(int hold:{5,21,42,126}){groups.emplace_back("Wizard factor ML",hold);groups.emplace_back("Technical horizon baseline",hold);}
    std::vector<std::string> errors;
    const double cost_bps=regime=="liquidity"?100:regime=="volatile"?40:20;
    quant::Settings settings;settings.fee_bps=cost_bps*.6;settings.slip_bps=cost_bps*.4;
    report(output,regime,revision,groups,errors,false,elapsed());
    try {
        if(!batch_pass(.08,0)||batch_pass(.0799,0)||batch_pass(.20,1))throw std::runtime_error("Benchmark boundary or losing-trade gate failed");
        for(int seed_index=0;seed_index<seeds;++seed_index) {
            const unsigned seed=20261226u+104729u*static_cast<unsigned>(seed_index);
            const auto data=market(regime,seed);
            // A six-month model needs enough mature, independent outer-fold observations.
            const auto long_data=market(regime,seed,2300,1500);
            if(seed_index==0) {
                const auto& bars=data.prices.at(symbols.front());
                const auto long_projection=factor::forecast(data.prices,data.factors,symbols.front(),bars.back().date,1260,bars.back().close,cost_bps,true,"CI synthetic fixture",paths);
                verify_forecast(long_projection);
                if(long_projection.direct||long_projection.validated||long_projection.decision!="WAIT")throw std::runtime_error("Five-year projection incorrectly qualified for entry");
                auto missing=data.factors;
                std::erase_if(missing,[](const factor::Point& p){return p.symbol!="GLOBAL";});
                const auto no_business=factor::forecast(data.prices,missing,symbols.front(),bars.back().date,21,bars.back().close,cost_bps,true,"CI synthetic fixture",paths);
                if(no_business.validated||no_business.decision!="WAIT")throw std::runtime_error("Missing-fundamental safety gate failed");
                const auto stale=factor::forecast(data.prices,data.factors,symbols.front(),"2030-01-01",21,bars.back().close,cost_bps,true,"CI synthetic fixture",paths);
                if(stale.validated||stale.decision!="WAIT")throw std::runtime_error("Stale-price safety gate failed");
                auto decline=data.prices;
                for(auto& [ticker,series]:decline){double price=series[series.size()-61].close;for(std::size_t i=series.size()-60;i<series.size();++i){const double open=price;price*=.995;series[i].open=open;series[i].close=price;series[i].high=open*1.001;series[i].low=price*.999;}}
                const auto declining=factor::forecast(decline,data.factors,symbols.front(),bars.back().date,21,decline.at(symbols.front()).back().close,cost_bps,true,"CI declining fixture",paths);
                if(!declining.fitted||!declining.risk_off||declining.regime_drift_cap>=0||declining.decision=="CONSIDER ENTRY")throw std::runtime_error("Confirmed declining-market gate failed");
            }
            for(std::size_t group_index=0;group_index<groups.size();group_index+=2) {
                auto& wizard=groups[group_index];auto& legacy=groups[group_index+1];
                const int hold=wizard.horizon;
                const auto& fixture=hold>42?long_data:data;
                const int evaluation_start=hold>42?1500:440;
                const int count=static_cast<int>(fixture.prices.at(symbols.front()).size());
                std::map<std::string,int> wizard_busy,legacy_busy;
                for(int window=0;window<windows;++window) {
                    if(elapsed()>=budget*60)throw std::runtime_error("Time budget reached before all windows completed");
                    const int index=evaluation_start+window*(count-hold-1-evaluation_start)/(windows-1);
                    const auto& symbol=symbols[(static_cast<std::size_t>(window)+seed_index)%symbols.size()];
                    const auto& bars=fixture.prices.at(symbol);
                    {
                        ++wizard.considered;
                        const bool can_enter=wizard_busy[symbol]<=index;
                        // An isolated fixture deliberately exercises the real decision gate. Production synthetic inputs still WAIT.
                        const auto decision_start=std::chrono::steady_clock::now();
                        const auto f=factor::forecast(fixture.prices,fixture.factors,symbol,bars[index].date,hold,bars[index].close,cost_bps,true,"CI synthetic fixture",paths);
                        wizard.total_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-decision_start).count();
                        verify_forecast(f);
                        if(f.fitted){
                            ++wizard.fitted;wizard.skill+=f.skill;wizard.direction_accuracy+=f.direction_accuracy;wizard.economic_signals+=f.independent_entry_signals;
                            if(f.independent_entry_signals){++wizard.economic_decisions;wizard.economic_mean+=f.heldout_trade_mean;wizard.economic_win_rate+=f.heldout_trade_win_rate;}
                            wizard.risk_off_count+=f.risk_off;wizard.outside_count+=f.regime_outside;
                            wizard.confirmation_blocks+=hold>42&&(!f.short_confirmation_ready||f.short_confirmation<.5);
                            if(f.direct){
                                const auto realized=complete(seed,symbol,bars,index,hold,cost_bps/10000,0).pnl;
                                const auto& base=f.scenarios.front();const double probability=1-base.loss_chance,won=realized>0?1:0;
                                ++wizard.calibration_count;wizard.lower_breaches+=realized<base.low;wizard.covered+=realized>=base.low&&realized<=base.high;wizard.realized_wins+=won>0;
                                wizard.estimated_profit+=probability;wizard.brier+=(probability-won)*(probability-won);wizard.estimated_median+=base.median;wizard.realized_mean+=realized;
                            }
                        }
                        if(!f.fitted){++wizard.fit_failures;++wizard.reasons[f.reason];}
                        else if(f.decision=="CONSIDER ENTRY"&&can_enter) {
                            auto trade=complete(seed,symbol,bars,index,hold,cost_bps/10000,f.scenarios.front().median);
                            trade.wizard=true;trade.profit_probability=1-f.scenarios.front().loss_chance;trade.p05=f.scenarios.front().low;trade.p95=f.scenarios.front().high;trade.heldout_win_rate=f.heldout_trade_win_rate;
                            trade.win_lower=f.heldout_win_lower;trade.regime_z=f.max_regime_z;trade.risk_tail=f.risk_off_tail_loss;
                            wizard.trades.push_back(trade);wizard_busy[symbol]=index+hold;
                        } else if(f.decision=="CONSIDER ENTRY") {++wizard.overlaps;}
                        else {if(f.decision=="WAIT")++wizard.waits;else ++wizard.passes;++wizard.reasons[f.reason];}
                        if(window==0&&seed_index==0) {
                            auto future=fixture.prices;
                            for(auto& [ticker,series]:future)for(std::size_t j=index+1;j<series.size();++j){series[j].open*=4;series[j].high*=4;series[j].low*=4;series[j].close*=4;}
                            auto points=fixture.factors;
                            for(auto& point:points)if(point.date>bars[index].date)point.value*=10;
                            const auto no_leak=factor::forecast(future,points,symbol,bars[index].date,hold,bars[index].close,cost_bps,true,"CI synthetic fixture",paths);
                            if(no_leak.fitted!=f.fitted||no_leak.decision!=f.decision||(f.fitted&&no_leak.scenarios.front().median!=f.scenarios.front().median))throw std::runtime_error("Future-price or future-factor leakage detected");
                            const auto guarded=factor::forecast(fixture.prices,fixture.factors,symbol,bars[index].date,hold,bars[index].close,cost_bps,false,"CI synthetic fixture",paths);
                            if(guarded.decision!="WAIT"||guarded.validated)throw std::runtime_error("Synthetic-data safety gate failed");
                        }
                    }
                    if(legacy_busy[symbol]<=index) {
                        ++legacy.considered;
                        const std::vector<quant::Bar> prefix(bars.begin(),bars.begin()+index+1);
                        const auto decision_start=std::chrono::steady_clock::now();
                        const auto signal=quant::holding_signal(prefix,settings,hold);
                        legacy.total_ms+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-decision_start).count();
                        if(signal.ready)++legacy.fitted;
                        if(!signal.ready)++legacy.fit_failures;
                        else if(signal.action=="BUY") {auto trade=complete(seed,symbol,bars,index,hold,cost_bps/10000,0);trade.profit_probability=signal.probability;legacy.trades.push_back(trade);legacy_busy[symbol]=index+hold;}
                        else if(signal.action=="SELL")++legacy.passes;else ++legacy.waits;
                    }
                    report(output,regime,revision,groups,errors,false,elapsed());
                    std::cout<<regime<<" seed "<<seed<<" horizon "<<hold<<" window "<<window+1<<'/'<<windows<<" elapsed "<<elapsed()<<"s\n"<<std::flush;
                }
            }
        }
    } catch(const std::exception& error) {errors.push_back(error.what());}
    const bool pass=report(output,regime,revision,groups,errors,errors.empty(),elapsed());
    std::cout<<"Stress result: "<<(pass?"PASS":"FAIL")<<"; reports in "<<output<<'\n';
    return pass?0:1;
}
