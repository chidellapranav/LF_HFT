#define main lfhft_cli_main
#include "../src/main.cpp"
#undef main
#include <cassert>
#include "../src/scenario.hpp"

int main() {
    const char* configured_paths=std::getenv("MC_PATHS");
    const int model_paths=configured_paths?std::stoi(configured_paths):500;
    assert(model_paths>=100&&model_paths<=50000);
    assert(scenario::parse_holding_period("2m","SHORT")==42);
    assert(scenario::parse_holding_period("5 years","LONG")==1260);
    bool invalidHorizon=false;
    try{scenario::parse_holding_period("3m","SHORT");}catch(const std::invalid_argument&){invalidHorizon=true;}
    assert(invalidHorizon);
    scenario::Assumptions mc;mc.price=100;mc.capital=10000;mc.annual_volatility=0;mc.cost_bps=0;mc.paths=100;
    const auto zero=scenario::simulate(mc,{"flat",0,0,0,0});
    assert(zero.shares==100 && std::abs(zero.median)<1e-9 && zero.loss_probability==0);
    mc.stop_loss=0.05;
    const auto gap=scenario::simulate(mc,{"gap",0,0,0,-0.10});
    assert(std::abs(gap.median+1000)<1e-6 && gap.stop_probability==1 && gap.drawdown_probability>0.99);
    mc.stop_loss=0;mc.annual_volatility=0.3;mc.paths=std::max(1000,model_paths);
    const auto run1=scenario::run(mc),run2=scenario::run(mc);
    assert(run1.size()==7 && run2.size()==7);
    for(std::size_t i=0;i<run1.size();++i){const auto& r=run1[i];assert(r.p05<=r.median&&r.median<=r.p95&&r.tail_mean<=r.p05&&r.loss_probability_low<=r.loss_probability&&r.loss_probability_high>=r.loss_probability);assert(r.median==run2[i].median&&r.tail_mean==run2[i].tail_mean);}
    assert(run1[1].median<run1[0].median&&run1[2].median>run1[0].median);
    // Synthetic data only: learn a horizon, preserve chronology and exercise conditional stress tests.
    const auto model_history=get_history(Account{},"demo");
    const auto& model_bars=model_history.at("TCS");
    std::vector<factor::Point> model_points;
    for(std::size_t i=0;i<model_bars.size();i+=5){
        const auto& date=model_bars[i].date;
        for(const auto& [ticker,bars]:model_history)if(ticker!="NIFTY"){
            model_points.push_back({ticker,date,"revenue_qoq",std::sin(i*.025)});
            model_points.push_back({ticker,date,"net_margin",.15+.03*std::cos(i*.025)});
        }
        model_points.push_back({"GLOBAL",date,"repo_rate",5.0+std::sin(i*.02)});
        model_points.push_back({"GLOBAL",date,"fed_rate",3.0+std::cos(i*.02)});
        model_points.push_back({"GLOBAL",date,"gold_usd",1700.0+static_cast<double>(i)});
    }
    const auto forecast=factor::forecast(model_history,model_points,"TCS",model_bars.back().date,21,model_bars.back().close,20,false,"synthetic",model_paths);
    assert(forecast.fitted && forecast.direct && !forecast.validated && forecast.decision=="WAIT");
    assert(forecast.training_rows>100 && forecast.validation_rows>10 && forecast.fundamental_features>=1 && forecast.macro_features>=2);
    assert(forecast.training_fraction==.5||forecast.training_fraction==1);
    assert(forecast.independent_entry_signals<=forecast.validation_rows&&std::isfinite(forecast.heldout_trade_mean)&&forecast.heldout_trade_win_rate>=0&&forecast.heldout_trade_win_rate<=1);
    assert(forecast.heldout_win_lower>=0&&forecast.heldout_win_lower<=forecast.heldout_trade_win_rate&&forecast.volatility_floor>0);
    assert(forecast.scenarios.size()==7);
    for(const auto& s:forecast.scenarios)assert(s.worst<=s.low&&s.low<=s.median&&s.median<=s.high&&s.high<=s.best&&s.loss_chance>=0&&s.loss_chance<=1&&s.adverse10<=0);
    auto future=model_points;future.push_back({"TCS","2099-01-01","revenue_qoq",99});
    const auto no_leak=factor::forecast(model_history,future,"TCS",model_bars.back().date,21,model_bars.back().close,20,false,"synthetic",model_paths);
    assert(no_leak.scenarios.front().median==forecast.scenarios.front().median);
    const auto economic=factor::forecast(model_history,model_points,"TCS",model_bars.back().date,21,model_bars.back().close,20,true,"isolated synthetic test fixture",model_paths);
    if(economic.decision=="CONSIDER ENTRY")assert(economic.independent_entry_signals>=3&&economic.heldout_trade_mean>0&&economic.heldout_win_lower>=.5&&!economic.risk_off&&!economic.regime_outside&&economic.scenarios.front().tail_loss>=-.30&&economic.risk_off_tail_loss>=-.30);
    auto declining=model_history;
    for(auto& [ticker,bars]:declining){
        double price=bars[bars.size()-61].close;
        for(std::size_t i=bars.size()-60;i<bars.size();++i){const double open=price;price*=.995;bars[i].open=open;bars[i].close=price;bars[i].high=open*1.001;bars[i].low=price*.999;}
    }
    const auto risk_off=factor::forecast(declining,model_points,"TCS",model_bars.back().date,21,declining.at("TCS").back().close,20,true,"isolated declining fixture",model_paths);
    assert(risk_off.fitted&&risk_off.risk_off&&risk_off.market_trend_20<0&&risk_off.market_trend_60<0&&risk_off.regime_drift_cap<0&&risk_off.decision!="CONSIDER ENTRY");
    const auto long_term=factor::forecast(model_history,model_points,"TCS",model_bars.back().date,1260,model_bars.back().close,20,false,"synthetic",model_paths);
    assert(long_term.fitted&&!long_term.direct&&long_term.modeled_sessions==21&&long_term.decision=="WAIT");
    assert(!factor::forecast({}, {}, "TCS", "2026-12-26", 21, 100, 20, true, "empty", 500).fitted);
    {
        fs::create_directories("data");std::ofstream journal("data/ml_paper.csv");
        journal<<"symbol,signal_date,sessions,decision,p05,median,p95,profit_probability,cost_fraction\nTCS,"<<model_bars[500].date<<",21,ENTRY,-1,0,10,0.6,0.002\n";
    }
    std::ostringstream paper;analysis::paper_results(model_history,paper);
    assert(paper.str().find("mature 1 | simulated entries 1")!=std::string::npos);
    // The interactive dashboard stays compact, while the full source evidence is saved.
    const auto fixture_bridge=[](const std::vector<std::string>& args){
        if(args.at(0)=="analysis-data"){
            std::ifstream request("data/analysis-request-"+args.at(1)+".txt");std::string symbol;std::getline(request,symbol);
            std::ofstream response("data/analysis-research-"+args.at(1)+".txt");
            response<<"LFHFT_RESEARCH1\n"<<symbol<<"\n100\n20\n2026-12-24\nUI Fixture Security\nNA\nNA\nno\n1000\n  RSI-14 50.0 | middle range\nFULL_REPORT_EVIDENCE_FIXTURE\n";
            return response?0:1;
        }
        return args.at(0)=="macro-refresh"?0:1;
    };
    std::ostringstream dashboard;std::istringstream no_input;
    auto* previous_buffer=std::cout.rdbuf(dashboard.rdbuf());
    try{analysis::wizard({"UIFIX","1m"},no_input,fixture_bridge,20,{},"");}catch(...){std::cout.rdbuf(previous_buffer);throw;}
    std::cout.rdbuf(previous_buffer);
    const auto screen=dashboard.str();
    assert(screen.find("INVESTMENT DASHBOARD")!=std::string::npos&&screen.find("DECISION  WAIT")!=std::string::npos&&screen.find("ILLUSTRATIVE SCENARIOS")!=std::string::npos);
    assert(screen.find("Full report:")!=std::string::npos&&screen.find("FULL_REPORT_EVIDENCE_FIXTURE")==std::string::npos);
    bool evidence_saved=false;
    for(const auto& entry:fs::directory_iterator("data/reports"))if(entry.path().filename().string().starts_with("UIFIX-wizard-")){
        std::ifstream file(entry.path());std::ostringstream contents;contents<<file.rdbuf();
        evidence_saved|=contents.str().find("FULL_REPORT_EVIDENCE_FIXTURE")!=std::string::npos;
    }
    assert(evidence_saved);
    auto fitted_history=model_history;fitted_history["UIFIT"]=model_history.at("TCS");
    std::ostringstream fitted_dashboard;previous_buffer=std::cout.rdbuf(fitted_dashboard.rdbuf());
    try{analysis::wizard({"UIFIT","1m"},no_input,fixture_bridge,20,fitted_history,"");}catch(...){std::cout.rdbuf(previous_buffer);throw;}
    std::cout.rdbuf(previous_buffer);
    assert(fitted_dashboard.str().find("CONDITIONAL MODEL OUTCOMES")!=std::string::npos&&fitted_dashboard.str().find("STRESS TESTS")!=std::string::npos&&fitted_dashboard.str().find("FULL_REPORT_EVIDENCE_FIXTURE")==std::string::npos);
    fs::create_directories("bhavcopy-fixture");
    {
        std::ofstream udf("bhavcopy-fixture/current.csv");
        udf << "TradDt,TckrSymb,SctySrs,OpnPric,HghPric,LwPric,ClsPric,TtlTradgVol\n2024-06-21,TCS,EQ,101,103,100,102,500\n2024-06-21,TCS,BE,101,103,100,102,10\n";
        std::ofstream old("bhavcopy-fixture/legacy.csv");
        old << "SYMBOL,SERIES,OPEN,HIGH,LOW,CLOSE,TOTTRDQTY,TIMESTAMP\nTCS,EQ,200,206,198,204,100,20-JUN-2024\n";
    }
    auto imported=read_bhavcopy_folder("bhavcopy-fixture",{"TCS"});
    assert(imported.at("TCS").size()==2 && imported.at("TCS").front().date=="2024-06-20");
    {
        std::ofstream adj("bhavcopy-adjustments.csv");
        adj << "symbol,date,price_factor,volume_factor\nTCS,2024-06-21,0.5,2\n";
    }
    adjust_history(imported,"bhavcopy-adjustments.csv");
    assert(imported.at("TCS").front().close==102 && imported.at("TCS").front().volume==200);
    assert(imported.at("TCS").back().volume==500);
    write_history(imported,"bhavcopy-normalized.csv");
    assert(read_history("bhavcopy-normalized.csv").at("TCS").size()==2);
    Account account;
    account.capital=account.cash=account.peak=250000;
    auto history = get_history(account,"demo");
    initialize(account,history);
    const auto initial_date = account.date;
    const auto prefix = known(history.at("TCS"),initial_date);
    const auto first = quant::signal(prefix,account.settings);
    assert(first.ready && first.probability >= 0 && first.probability <= 1);
    const auto holding=quant::holding_signal(prefix,account.settings,21);
    assert(holding.ready&&holding.probability>=0&&holding.probability<=1);
    assert(!quant::holding_signal(prefix,account.settings,1260).ready);
    auto high_cost=account.settings;high_cost.fee_bps=400;high_cost.slip_bps=100;
    const auto costly=quant::holding_signal(prefix,high_cost,21);
    assert(costly.ready&&costly.probability>=0&&costly.probability<=1);
    auto rising=prefix;
    for(std::size_t i=0;i<rising.size();++i){const double price=100*std::pow(1.002,static_cast<double>(i));rising[i].open=price;rising[i].close=price*1.001;rising[i].high=price*1.002;rising[i].low=price*.999;}
    const auto cheap_signal=quant::holding_signal(rising,account.settings,5);
    const auto costly_signal=quant::holding_signal(rising,high_cost,5);
    assert(cheap_signal.ready&&costly_signal.ready&&cheap_signal.probability>costly_signal.probability);
    const auto eval = quant::evaluate(prefix,account.settings);
    assert(eval.ready && eval.samples > 0 && eval.accuracy >= 0 && eval.accuracy <= 1);

    // The replay trains exclusively through the current close and fills at the next open.
    for (int i=0;i<25;++i) assert(replay(account,history));
    assert(account.date > initial_date && !account.fills.empty() && !account.decisions.empty());
    assert(account.cash >= 0 && std::isfinite(equity(account)));
    for (const auto& [ticker,pos] : account.positions) assert(pos.shares > 0 && pos.mark > 0);
    for (const auto& order : account.fills) assert(order.date > initial_date && order.price > 0 && order.fee >= 0);
    save(account,"test");
    auto restored = load("test");
    assert(restored.date == account.date && restored.fills.size() == account.fills.size());
    assert(restored.decisions.size() == account.decisions.size());
    assert(restored.capital == 250000 && restored.equity_history.size() == 25);
    assert(restored.equity_history.back().value == equity(restored));
    assert(std::abs(equity(restored)-equity(account)) < 1e-6);

    // Exercise the feed path with synthetic data and a controlled session clock.
    Account live;
    live.watch = {"TCS","ICICIBANK"};
    auto feed = get_history(live,"demo");
    const std::string previous = feed.at("TCS")[299].date;
    const std::string session = feed.at("TCS")[300].date;
    using namespace std::chrono;
    const auto day = sys_days{year{std::stoi(session.substr(0,4))}/static_cast<unsigned>(std::stoi(session.substr(5,2)))/static_cast<unsigned>(std::stoi(session.substr(8,2)))};
    const auto fake_now = day + hours(4) + minutes(30); // 10:00 IST
    const auto epoch = duration_cast<seconds>(fake_now.time_since_epoch()).count();
    std::ofstream bars("data/feed_bars.csv");
    bars << "symbol,date,open,high,low,close,volume\n" << std::setprecision(17);
    for (const auto& [ticker,series] : feed) for (const auto& bar : known(series,previous)) bars << ticker << ',' << bar.date << ',' << bar.open << ',' << bar.high << ',' << bar.low << ',' << bar.close << ',' << bar.volume << '\n';
    bars.close();
    const auto snapshot = [&](long long time) {
        std::ofstream quotes("data/feed_quotes.csv");
        quotes << session << ' ' << previous << ' ' << time << '\n';
        for (const auto& [ticker,series] : feed) {
            const auto price = series[300].open;
            quotes << ticker << ' ' << price-0.01 << ' ' << price+0.01 << ' ' << price << ' ' << time << " 100000 100000\n";
        }
    };
    snapshot(epoch);
    feed_refresh(live,fake_now);
    assert(live.date == session && live.last_quote_epoch == epoch);
    const auto fills = live.fills.size();
    assert(fills > 0);
    bool rejected = false;
    try { feed_refresh(live,fake_now); } catch (const std::exception&) { rejected = true; }
    assert(rejected && live.fills.size() == fills);
    snapshot(epoch+10);
    feed_refresh(live,fake_now+seconds(10));
    assert(live.fills.size() == fills);
    assert(live.equity_history.size() == 1);
    rejected=false;
    try { feed_refresh(live,fake_now+minutes(3)); } catch (const std::exception&) { rejected=true; }
    assert(rejected && live.fills.size() == fills);
    std::cout << "Native replay, walk-forward, persistence, session deduplication and freshness checks passed.\n";
}
