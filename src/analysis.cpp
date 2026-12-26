#include "analysis.hpp"
#include "scenario.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace analysis {
namespace {
namespace fs=std::filesystem;
struct Dossier {
    std::string symbol,asof,company,annual_end,text;
    std::optional<double> price,volatility,annual_eps,average_volume;
    bool fundamentals=false;
};

std::string trim(std::string s) {
    const auto first=s.find_first_not_of(" \t\r\n");
    return first==std::string::npos?std::string{}:s.substr(first,s.find_last_not_of(" \t\r\n")-first+1);
}
std::string upper(std::string s){for(char& c:s)c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));return s;}
std::string money(double value){std::ostringstream out;out<<std::fixed<<std::setprecision(2)<<value;return out.str();}
std::string percent(double value){return money(value*100)+"%";}
std::string id(){static unsigned sequence=0;const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();return std::to_string(ms)+"-"+std::to_string(++sequence);}
bool valid_symbol(const std::string& s){return std::regex_match(s,std::regex("[A-Z0-9][A-Z0-9&._-]{0,24}"));}

double number(std::string raw) {
    raw=trim(std::move(raw));
    if(!raw.empty()&&raw.back()=='%')raw.pop_back();
    std::erase(raw,',');
    std::size_t used=0;
    const auto result=std::stod(raw,&used);
    if(used!=raw.size()||!std::isfinite(result))throw std::invalid_argument("Enter a finite number");
    return result;
}
std::optional<double> optional_number(const std::string& raw){return raw=="NA"?std::nullopt:std::optional<double>(number(raw));}
std::string prompt(std::istream& input,const std::string& question,const std::string& fallback={}) {
    std::cout<<question;
    if(!fallback.empty())std::cout<<" ["<<fallback<<']';
    std::cout<<": "<<std::flush;
    std::string line;
    if(!std::getline(input,line))throw std::runtime_error("Input ended; analysis cancelled");
    line=trim(std::move(line));
    return line.empty()?fallback:line;
}
double ask_number(std::istream& input,const std::string& question,double fallback,double min,double max) {
    for(;;) {
        try {const double v=number(prompt(input,question,money(fallback)));if(v<min||v>max)throw std::invalid_argument("Value outside allowed range");return v;}
        catch(const std::invalid_argument& error){std::cout<<"  "<<error.what()<<". Enter "<<min<<" to "<<max<<".\n";}
        catch(const std::out_of_range&){std::cout<<"  Number is too large.\n";}
    }
}
double ask_required_price(std::istream& input) {
    for(;;){try{const auto value=number(prompt(input,"Enter an independently checked reference entry price INR (required)"));if(value<0.01||value>1e9)throw std::invalid_argument("Price outside allowed range");return value;}
        catch(const std::invalid_argument&){std::cout<<"  Enter an actual positive reference price, or end input to cancel.\n";}
        catch(const std::out_of_range&){std::cout<<"  Number is too large.\n";}}
}
std::string duration_value(std::string value) {
    value=upper(trim(std::move(value)));
    if(value=="1"||value=="S"||value=="SHORT")return "SHORT";
    if(value=="2"||value=="L"||value=="LONG")return "LONG";
    throw std::invalid_argument("Choose SHORT (weeks to two months) or LONG (over two months to five years)");
}

void remove_temporary(const fs::path& file){std::error_code ignored;fs::remove(file,ignored);}
Dossier fetch_dossier(const std::string& query,const std::string& duration,const Bridge& bridge) {
    if(query.empty()||query.size()>120||query.find_first_of("\r\n")!=std::string::npos)throw std::invalid_argument("Enter one NSE stock symbol or company name");
    const std::string token=id();
    fs::create_directories("data");
    const fs::path request="data/analysis-request-"+token+".txt",response="data/analysis-research-"+token+".txt";
    {std::ofstream out(request);if(!out)throw std::runtime_error("Cannot create stock research request");out<<query<<'\n'<<duration<<'\n';}
    std::cout<<"\nCollecting official NSE research, filings and recent headlines. This may take several seconds.\n"<<std::flush;
    const int code=bridge({"analysis-data",token});
    remove_temporary(request);
    if(code!=0){remove_temporary(response);throw std::runtime_error("Unable to assemble verified stock data. Check the exact ticker or network connection.");}
    Dossier d;std::string magic,price,volatility,eps,fundamentals,volume;
    std::ifstream in(response);
    if(!std::getline(in,magic)||magic!="LFHFT_RESEARCH1"||!std::getline(in,d.symbol)||!std::getline(in,price)||!std::getline(in,volatility)||!std::getline(in,d.asof)||!std::getline(in,d.company)||!std::getline(in,eps)||!std::getline(in,d.annual_end)||!std::getline(in,fundamentals)||!std::getline(in,volume)||!valid_symbol(d.symbol))throw std::runtime_error("Invalid stock research response");
    d.price=optional_number(price);d.volatility=optional_number(volatility);d.annual_eps=optional_number(eps);d.average_volume=optional_number(volume);d.fundamentals=fundamentals=="yes";
    std::ostringstream text;text<<in.rdbuf();d.text=text.str();in.close();remove_temporary(response);
    if(d.text.empty())throw std::runtime_error("Research report is empty");
    return d;
}

void save_filing(const std::string& symbol,const std::string& source,const Bridge& bridge) {
    if(!valid_symbol(symbol)||source.empty()||source.size()>2048||source.find_first_of("\r\n")!=std::string::npos)throw std::invalid_argument("Enter an exact symbol and a local XML/XBRL path or official NSE XBRL URL");
    fs::create_directories("data");
    const std::string token=id();
    const fs::path request="data/filing-request-"+token+".txt";
    {std::ofstream out(request);if(!out)throw std::runtime_error("Cannot create filing import request");out<<source<<'\n';}
    const int code=bridge({"filing-import",symbol,token});remove_temporary(request);
    if(code!=0)throw std::runtime_error("Financial filing could not be verified. Check issuer, format and path.");
}

std::string unquote(std::string value) {
    value=trim(std::move(value));if(value.size()>=2&&value.front()=='"'&&value.back()=='"')return value.substr(1,value.size()-2);return value;
}

void valuation_sensitivity(std::ostream& output,const Dossier& dossier,const scenario::Assumptions& a) {
    output<<"\nLONG-HORIZON EARNINGS / VALUATION SENSITIVITY\n";
    if(!dossier.annual_eps||*dossier.annual_eps<=0){output<<"Unavailable: need a verified positive full-year EPS. Quarterly or half-year EPS is not converted into annual earnings.\n";return;}
    const double multiple=a.price/(*dossier.annual_eps),years=a.sessions/252.0;
    output<<"Annual EPS INR "<<money(*dossier.annual_eps)<<" through "<<dossier.annual_end<<" | reference price / reported EPS "<<money(multiple)<<"x\n";
    output<<"Illustrative terminal share prices in INR if earnings and valuation multiples change.\n";
    output<<"EPS growth / year      0.75x current P/E      1.00x current P/E      1.25x current P/E\n";
    for(double growth:{-0.05,0.05,0.12}){
        output<<std::setw(17)<<percent(growth);
        for(double factor:{0.75,1.0,1.25})output<<std::setw(23)<<money(*dossier.annual_eps*std::pow(1+growth,years)*multiple*factor);
        output<<'\n';
    }
    output<<"The growth rates and multiples are assumptions, not earnings estimates. Dividend payments and fees are excluded from this valuation table.\n";
}

void report_scenarios(std::ostream& output,const Dossier& dossier,const scenario::Assumptions& a,const std::string& duration,const std::string& holding,const std::string& price_source,const std::string& vol_source,const std::vector<scenario::Result>& results) {
    const auto& base=results.front();
    output<<"\n=========================================================================\n"
       <<"INVESTMENT SCENARIOS | "<<dossier.symbol<<" | "<<duration<<" DURATION\n"
       <<"=========================================================================\n"
       <<"Holding: "<<holding<<" = "<<a.sessions<<" trading sessions (5/week, 21/month, 252/year)\n"
       <<"Investment: INR "<<money(a.capital)<<" | Entry price INR "<<money(a.price)<<" | Base whole shares "<<base.shares<<" | Unused cash INR "<<money(base.unused_cash)<<'\n'
       <<"Entry reference: "<<price_source<<" | Annual volatility: "<<percent(a.annual_volatility)<<" ("<<vol_source<<")\n"
       <<"Assumed annual price growth: "<<percent(a.annual_return)<<" | annual cash dividend yield: "<<percent(a.dividend_yield)<<" | costs: "<<money(a.cost_bps)<<" bps per side\n"
       <<"Stop loss: "<<(a.stop_loss?percent(a.stop_loss):"Off")<<" | Profit target: "<<(a.take_profit?percent(a.take_profit):"Off")<<" | "<<a.paths<<" Monte Carlo paths per scenario | seed "<<a.seed<<"\n"
       <<"\nASSUMPTION STRESS TESTS\n"
       <<std::left<<std::setw(25)<<"SCENARIO"<<std::right<<std::setw(12)<<"GROWTH/YR"<<std::setw(12)<<"VOL/YR"<<std::setw(12)<<"COST BPS"<<std::setw(12)<<"DAY 1 GAP"<<std::setw(12)<<"SHOCKS"<<'\n';
    for(const auto& r:results)output<<std::left<<std::setw(25)<<r.stress.name<<std::right<<std::setw(12)<<percent(r.stress.annual_return)<<std::setw(12)<<percent(r.stress.volatility)<<std::setw(12)<<money(r.stress.cost_bps)<<std::setw(12)<<percent(r.stress.first_day_gap)<<std::setw(12)<<(r.stress.heavy_tails?"Mixture":"Normal")<<'\n';
    output<<"\nMODELLED PROFIT / LOSS AT END OF HOLDING (INR, after assumed costs)\n"<<std::left<<std::setw(25)<<"SCENARIO"<<std::right<<std::setw(13)<<"LOSS CHANCE"<<std::setw(15)<<"LOW 5% P/L"<<std::setw(15)<<"MEDIAN P/L"<<std::setw(15)<<"HIGH 95% P/L"<<std::setw(15)<<"WORST 5% AVG"<<'\n';
    for(const auto& r:results)output<<std::left<<std::setw(25)<<r.stress.name<<std::right<<std::setw(13)<<percent(r.loss_probability)<<std::setw(15)<<money(r.p05)<<std::setw(15)<<money(r.median)<<std::setw(15)<<money(r.p95)<<std::setw(15)<<money(r.tail_mean)<<'\n';
    output<<"\nPATH RISK (before any hypothetical exit)\n"<<std::left<<std::setw(25)<<"SCENARIO"<<std::right<<std::setw(15)<<"10% DRAWDOWN"<<std::setw(14)<<"STOP HIT"<<std::setw(14)<<"TARGET HIT"<<'\n';
    for(const auto& r:results)output<<std::left<<std::setw(25)<<r.stress.name<<std::right<<std::setw(15)<<percent(r.drawdown_probability)<<std::setw(14)<<percent(r.stop_probability)<<std::setw(14)<<percent(r.target_probability)<<'\n';
    output<<"\nHOW TO READ THIS\n"
       <<"  Under the base assumptions, "<<percent(base.loss_probability)<<" of simulated paths lose money. The Monte Carlo sampling interval is "<<percent(base.loss_probability_low)<<" to "<<percent(base.loss_probability_high)<<"; model uncertainty is larger.\n"
       <<"  Base median ending investment value: INR "<<money(a.capital+base.median)<<". The 5th-to-95th percentile value range is INR "<<money(a.capital+base.p05)<<" to INR "<<money(a.capital+base.p95)<<".\n"
       <<"  Base underlying terminal share price range (5th to 95th percentile): INR "<<money(base.price_p05)<<" to INR "<<money(base.price_p95)<<".\n"
       <<"  In the worst 5% of base paths, average P/L is INR "<<money(base.tail_mean)<<". Compare this loss with the amount you can afford to lose.\n";
    if(dossier.average_volume&&*dossier.average_volume>0){
        const auto participation=base.shares/(*dossier.average_volume);
        output<<"  The base order represents "<<percent(participation)<<" of the reported 20-session average daily trading volume. This is a rough liquidity comparison and does not establish executable depth.\n";
        if(participation>=0.05)output<<"  Liquidity review: this amount is 5% or more of average daily volume; estimated execution costs may be understated.\n";
    }else output<<"  Liquidity comparison unavailable; executable bid/ask depth has not been verified.\n";
    output<<"  The same random shocks are reused across stress cases to compare changed assumptions. The rare-shock case assigns a 5% chance each day to 3x volatility, with overall daily shock variance unchanged. Exit checks occur at simulated daily closes and gaps can exceed the stop.\n"
       <<"  These are hypothetical buy-and-hold outcomes using geometric Brownian motion, a fat-tailed shock mixture and a specified first-day gap. The model assumes independent daily shocks, nominal INR and cash dividends at the selected constant yield. It omits inflation, taxes, liquidity restrictions, future splits and real execution uncertainty. Historical volatility is a descriptive input, not a trained forecast.\n"
       <<"  SHORT and LONG designate holding periods; all outcomes model buying whole cash-equity shares.\n";
    if(duration=="LONG")valuation_sensitivity(output,dossier,a);
}

struct PaperForecast {std::string symbol,date,decision;int sessions=0;double low=0,median=0,high=0,probability=0,cost=0;};
const fs::path journal="data/ml_paper.csv";
constexpr const char* journal_header="symbol,signal_date,sessions,decision,p05,median,p95,profit_probability,cost_fraction";
std::vector<PaperForecast> read_journal(){
    std::ifstream file(journal);if(!file)return{};
    std::string line;if(!std::getline(file,line)||line!=journal_header)throw std::runtime_error("Invalid ML paper journal header");
    std::vector<PaperForecast> rows;
    while(std::getline(file,line)){
        std::replace(line.begin(),line.end(),',',' ');std::istringstream input(line);PaperForecast row;std::string extra;
        if(!(input>>row.symbol>>row.date>>row.sessions>>row.decision>>row.low>>row.median>>row.high>>row.probability>>row.cost)||input>>extra||!valid_symbol(row.symbol)||row.sessions<5||row.sessions>1260||!std::isfinite(row.median)||row.probability<0||row.probability>1||row.cost<0||row.cost>.05)throw std::runtime_error("Invalid ML paper journal row");
        rows.push_back(row);
    }return rows;
}
bool record_paper(const std::string& symbol,const std::string& date,const factor::Forecast& f){
    if(!f.fitted||f.scenarios.empty())return false;
    const auto rows=read_journal();
    if(std::any_of(rows.begin(),rows.end(),[&](const PaperForecast& r){return r.symbol==symbol&&r.date==date&&r.sessions==f.requested_sessions;}))return false;
    const auto& base=f.scenarios.front();const fs::path temporary=journal.string()+".tmp";
    std::ofstream file(temporary);if(!file)throw std::runtime_error("Cannot write ML paper forecast journal");
    file<<journal_header<<'\n'<<std::setprecision(17);
    for(const auto& row:rows)file<<row.symbol<<','<<row.date<<','<<row.sessions<<','<<row.decision<<','<<row.low<<','<<row.median<<','<<row.high<<','<<row.probability<<','<<row.cost<<'\n';
    file<<std::setprecision(17)<<symbol<<','<<date<<','<<f.requested_sessions<<','<<(f.decision=="CONSIDER ENTRY"?"ENTRY":f.decision)<<','<<base.low<<','<<base.median<<','<<base.high<<','<<1-base.loss_chance<<','<<f.cost_fraction<<'\n';
    file.close();if(!file)throw std::runtime_error("ML paper journal write failed");fs::rename(temporary,journal);return true;
}
}

void paper_results(const factor::History& history,std::ostream& out){
    const auto rows=read_journal();std::size_t matured=0,entries=0,profitable=0,covered=0;double total=0,mae=0;
    out<<"\nPROSPECTIVE ML PAPER FORECASTS | fixed holding period, next completed open\n";
    for(const auto& r:rows){
        out<<r.date<<" | "<<r.symbol<<" | "<<r.sessions<<" sessions | "<<r.decision<<" | predicted median "<<percent(r.median);
        if(!history.contains(r.symbol)){out<<" | awaiting authorized history\n";continue;}
        const auto& bars=history.at(r.symbol);const auto first=std::upper_bound(bars.begin(),bars.end(),r.date,[](const std::string& d,const quant::Bar& b){return d<b.date;});
        if(bars.end()-first<r.sessions){out<<" | pending maturity\n";continue;}
        const auto& last=*(first+r.sessions-1);const double pnl=last.close/first->open*(1-r.cost)/(1+r.cost)-1;
        out<<" | realized "<<percent(pnl)<<" ("<<first->date<<" to "<<last.date<<")\n";
        ++matured;covered+=pnl>=r.low&&pnl<=r.high;mae+=std::abs(pnl-r.median);
        if(r.decision=="ENTRY"){++entries;profitable+=pnl>0;total+=pnl;}
    }
    out<<"Recorded "<<rows.size()<<" | mature "<<matured<<" | simulated entries "<<entries<<'\n';
    if(matured)out<<"Median forecast MAE "<<percent(mae/matured)<<" | P05-P95 realized coverage "<<percent(static_cast<double>(covered)/matured)<<'\n';
    if(entries)out<<"Paper entry win rate "<<percent(static_cast<double>(profitable)/entries)<<" | mean net return per entry "<<percent(total/entries)<<'\n';
    out<<"Each entry is a hypothetical single-security, fixed-horizon trade. Refresh the authorized OHLCV dataset as outcomes mature.\n";
}

void import_filing(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge) {
    if(args.size()>2)throw std::invalid_argument("Usage: filing SYMBOL \"XBRL path or NSE XBRL URL\"");
    const std::string symbol=upper(args.empty()?prompt(input,"Exact NSE symbol"):args[0]);
    const std::string source=unquote(args.size()<2?prompt(input,"Paste the official NSE XBRL URL or full local XML file path"):args[1]);
    save_filing(symbol,source,bridge);
}

void run(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge,double default_cost_bps) {
    const bool guided=args.size()<3;
    std::string query=args.empty()?prompt(input,"Enter NSE symbol or company name"):args[0];
    if(query.empty())throw std::runtime_error("Enter a stock symbol or company name");
    std::string duration;
    if(args.size()>=2)duration=duration_value(args[1]);
    else{for(;;){try{duration=duration_value(prompt(input,"Holding style: 1 = SHORT (weeks-2 months), 2 = LONG (up to 5 years)","1"));break;}catch(const std::invalid_argument& error){std::cout<<error.what()<<'\n';}}}
    std::string holding;scenario::Assumptions a;
    if(args.size()>=3){holding=args[2];a.sessions=scenario::parse_holding_period(holding,duration);}
    else{for(;;){holding=prompt(input,"Holding period, e.g. 3w, 2m, 5y",duration=="SHORT"?"1m":"5y");try{a.sessions=scenario::parse_holding_period(holding,duration);break;}catch(const std::invalid_argument& error){std::cout<<error.what()<<'\n';}}}
    std::size_t option=3;
    if(args.size()>option&&args[option].find('=')==std::string::npos)a.capital=number(args[option++]);
    else if(guided)a.capital=ask_number(input,"Investment amount INR",100000,100,1e12);
    a.cost_bps=default_cost_bps;
    Dossier d;
    for(;;){try{d=fetch_dossier(query,duration,bridge);break;}catch(const std::runtime_error& error){if(!guided)throw;std::cout<<error.what()<<'\n';query=prompt(input,"Try an exact NSE symbol, or type CANCEL","CANCEL");if(upper(query)=="CANCEL")return;}}
    if(guided&&!d.fundamentals){
        std::cout<<"\nNo sufficiently recent verified company financial statement was found in the current public filing feed or local filings.\nOfficial filing page: https://www.nseindia.in/companies-listing/corporate-integrated-filing\n";
        const auto source=unquote(prompt(input,"Paste an official XBRL link or local XML file to add it, or press Enter to continue"));
        if(!source.empty())try{save_filing(d.symbol,source,bridge);d=fetch_dossier(d.symbol,duration,bridge);}catch(const std::exception& error){std::cout<<"[DATA GAP] "<<error.what()<<'\n';}
    }
    a.price=d.price.value_or(0);a.annual_volatility=d.volatility.value_or(25)/100;
    std::string price_source=d.price?"NSE observed price, "+d.asof+" IST":"Unavailable";
    std::string vol_source=d.volatility?"NSE reported realized volatility, used as scenario assumption":"illustrative 25% fallback, no reliable realized-volatility reference";
    bool manual_price=false,manual_vol=false;
    for(;option<args.size();++option){
        const auto separator=args[option].find('=');if(separator==std::string::npos)throw std::invalid_argument("Optional parameters use KEY=VALUE, e.g. vol=30 or drift=5");
        const auto key=args[option].substr(0,separator);const auto value=number(args[option].substr(separator+1));
        if(key=="vol"){a.annual_volatility=value/100;manual_vol=true;}
        else if(key=="drift")a.annual_return=value/100;
        else if(key=="dividend")a.dividend_yield=value/100;
        else if(key=="cost")a.cost_bps=value;
        else if(key=="stop")a.stop_loss=value/100;
        else if(key=="target")a.take_profit=value/100;
        else if(key=="price"){a.price=value;manual_price=true;}
        else if(key=="paths"&&value>=100&&value<=50000&&std::floor(value)==value)a.paths=static_cast<int>(value);
        else if(key=="seed"&&value>=0&&value<=1e12&&std::floor(value)==value)a.seed=static_cast<std::uint64_t>(value);
        else throw std::invalid_argument("Unknown or invalid scenario option: "+key);
    }
    if(!d.price&&!manual_price){if(!guided)throw std::runtime_error("No fresh quoted entry price. Supply a verified reference price using price=VALUE or run the guided analysis.");a.price=ask_required_price(input);manual_price=true;}
    if(guided){
        std::cout<<"\nReference price INR "<<money(a.price)<<" | default volatility "<<percent(a.annual_volatility)<<" ("<<vol_source<<")\n";
        if(!d.volatility){a.annual_volatility=ask_number(input,"No verified historical volatility; choose illustrative annual volatility %",25,0,150)/100;manual_vol=true;}
        if(upper(prompt(input,"Customize assumptions such as growth, costs, dividends, stop and target? Y/N","N"))=="Y"){
            a.price=ask_number(input,"Entry price INR",a.price,0.01,1e9);manual_price=true;
            a.annual_return=ask_number(input,"Assumed annual price growth % (0 = neutral)",a.annual_return*100,-90,200)/100;
            a.annual_volatility=ask_number(input,"Assumed annual volatility %",a.annual_volatility*100,0,150)/100;manual_vol=true;
            a.dividend_yield=ask_number(input,"Assumed annual dividend yield %",0,0,30)/100;
            a.cost_bps=ask_number(input,"Estimated cost and slippage per side, basis points",a.cost_bps,0,500);
            a.stop_loss=ask_number(input,"Stop loss % (0 = disabled)",0,0,95)/100;
            a.take_profit=ask_number(input,"Profit target % (0 = disabled)",0,0,1000)/100;
            a.paths=static_cast<int>(ask_number(input,"Monte Carlo paths",a.paths,100,50000));
        }
        if(a.capital<a.price*(1+a.cost_bps/10000))a.capital=ask_number(input,"Budget cannot buy one share. Increase investment INR",std::ceil(a.price*(1+a.cost_bps/10000)),std::max(100.0,std::ceil(a.price*(1+a.cost_bps/10000))),1e12);
    }
    if(manual_price)price_source="User-supplied reference price; NSE observation shown in research";
    if(manual_vol)vol_source="user-selected scenario assumption";
    scenario::validate(a);
    std::cout<<"Running "<<scenario::stress_cases(a).size()*a.paths<<" hypothetical price paths across seven parameter sets...\n"<<std::flush;
    const auto results=scenario::run(a);
    std::ostringstream output;
    output<<"INVESTMENT RESEARCH | "<<d.symbol<<" | "<<d.company<<"\nFundamental coverage: "<<(d.fundamentals?"recent verified reporting period available":"missing or older than 200 days; see financial evidence below")<<"\n";
    report_scenarios(output,d,a,duration,holding,price_source,vol_source,results);
    output<<"\n========================================================================="<<'\n'<<d.text;
    const auto report=output.str();
    fs::create_directories("data/reports");
    const fs::path file="data/reports/"+d.symbol+"-"+id()+".txt";
    {std::ofstream out(file);if(!out)throw std::runtime_error("Cannot save scenario report");out<<report;out.close();if(!out)throw std::runtime_error("Scenario report write failed");}
    std::cout<<'\n'<<report<<"\nSaved report: "<<fs::absolute(file).string()<<"\n";
}

void wizard(const std::vector<std::string>& args,std::istream& input,const Bridge& bridge,double cost_bps,const factor::History& history,const std::string& source) {
    if(args.size()>2)throw std::invalid_argument("Usage: wizard \"NSE symbol or company\" 1m");
    const auto query=args.empty()?prompt(input,"NSE symbol or company name"):args[0];
    const auto holding=args.size()<2?prompt(input,"Holding period (e.g. 3w, 2m, 5y)"):args[1];
    std::string duration="SHORT";int sessions=0;
    try{sessions=scenario::parse_holding_period(holding,duration);}catch(const std::invalid_argument&){duration="LONG";sessions=scenario::parse_holding_period(holding,duration);}
    using namespace std::chrono;
    const year_month_day date{floor<days>(system_clock::now()+minutes(330))};
    std::ostringstream date_text;date_text<<int(date.year())<<'-'<<std::setfill('0')<<std::setw(2)<<unsigned(date.month())<<'-'<<std::setw(2)<<unsigned(date.day());
    const auto asof=date_text.str();
    Dossier d;
    try{d=fetch_dossier(query,duration,bridge);}catch(const std::exception& error){
        d.symbol=upper(trim(query));
        if(!valid_symbol(d.symbol)||!history.contains(d.symbol))throw std::runtime_error(std::string(error.what())+" No matching local symbol; cannot estimate a price.");
        d.company=d.symbol;d.text=std::string("Official research unavailable: ")+error.what();
    }
    const bool official_price=d.price.has_value();
    if(!d.price&&history.contains(d.symbol)){
        const auto& bars=history.at(d.symbol);const auto last=std::upper_bound(bars.begin(),bars.end(),asof,[](const std::string& value,const quant::Bar& bar){return value<bar.date;});
        if(last!=bars.begin()){d.price=std::prev(last)->close;d.asof=std::prev(last)->date;}
    }
    std::cout<<"Refreshing RBI/Fed, commodities and USD/INR factor history...\n"<<std::flush;
    const int macro_status=bridge({"macro-refresh"});
    std::vector<factor::Point> points;
    for(const auto* path:{"data/ml_factors.csv","data/ml_macro_bis.csv","data/ml_macro_commodities.csv","data/ml_macro_fx.csv","data/ml_macro_events.csv"}){
        auto next=factor::read_points(path);points.insert(points.end(),next.begin(),next.end());
    }
    for(const auto& rbi:factor::read_points("data/ml_macro_rbi.csv")){
        const auto same=[&](const factor::Point& p){return p.symbol==rbi.symbol&&p.date==rbi.date&&p.name==rbi.name;};
        if(std::none_of(points.begin(),points.end(),same))points.push_back(rbi);
    }
    std::ostringstream out;
    out<<"\nML INVESTMENT WIZARD | "<<d.symbol<<" | "<<d.company<<"\nHolding: "<<holding<<" ("<<sessions<<" trading sessions) | Aggressive risk | Cash equity | "<<asof<<" IST\n";
    factor::Forecast f;
    if(d.price&&*d.price>0){
        std::cout<<"Fitting horizon-specific regression and boosted trees, validating chronologically, and simulating conditional outcomes...\n"<<std::flush;
        f=factor::forecast(history,points,d.symbol,asof,sessions,*d.price,cost_bps,!source.empty(),source);
        if(f.validated&&(!official_price||!d.fundamentals)){f.decision="WAIT";f.validated=false;f.reason=!official_price?"A fresh official reference price could not be verified":"Current official company financial coverage could not be verified";}
    }else f.reason="No dated reference price is available";
    out<<"\nASSESSMENT: "<<f.decision<<"\n"<<f.reason<<'\n';
    if(d.price)out<<"Reference price INR "<<money(*d.price)<<" | "<<d.asof<<" | "<<(official_price?"NSE observation":"local historical close")<<"\n";
    if(!source.empty())out<<"Training prices: "<<source<<"\n";
    if(f.fitted){
        const auto& base=f.scenarios.front();const auto price=[&](double r){return *d.price*(1+r)*(1+f.cost_fraction)/(1-f.cost_fraction);};
        out<<"\nBASE OUTCOMES | net return after estimated trading costs\n"
           <<"Worst 5% threshold: "<<percent(base.low)<<" | INR "<<money(price(base.low))<<"\n"
           <<"Median outcome: "<<percent(base.median)<<" | INR "<<money(price(base.median))<<"\n"
           <<"Mean outcome: "<<percent(base.average)<<" | INR "<<money(price(base.average))<<"\n"
           <<"Best 5% threshold: "<<percent(base.high)<<" | INR "<<money(price(base.high))<<"\n"
           <<"Probability of profit: "<<percent(1-base.loss_chance)<<" | average worst-tail return: "<<percent(base.tail_loss)<<"\n"
           <<"Sampled extremes: "<<percent(base.worst)<<" to "<<percent(base.best)<<" (finite simulation sample)\n"
           <<"10,000 paths per scenario | costs "<<money(cost_bps)<<" bps per side\n\n"
           <<(f.decision=="CONSIDER ENTRY"?"PAPER TRADE LEVELS":"CONDITIONAL SCENARIO LEVELS")<<" (INR/share)\n"
           <<"Median "<<money(price(base.median))<<" | upside P75 "<<money(price(base.target75))<<" | upside P90 "<<money(price(base.target90))<<"\n"
           <<"Adverse excursion P10 review level "<<money(*d.price*(1+base.adverse10))<<" | simulated 10% drawdown chance "<<percent(base.drawdown_chance)<<"\n";
        if(f.decision=="CONSIDER ENTRY")out<<"Maximum illustrative entry for positive net median with 2% return buffer: INR "<<money(price(base.median)*(1-f.cost_fraction)/(1+f.cost_fraction)/1.02)<<". Review actual quote and fees before a paper entry.\n";
        out<<"\nFACTOR STRESS TESTS | net returns\n"<<std::left<<std::setw(28)<<"Scenario"<<std::right<<std::setw(12)<<"P05"<<std::setw(12)<<"Median"<<std::setw(12)<<"Mean"<<std::setw(12)<<"P95"<<std::setw(12)<<"Loss odds"<<std::setw(10)<<"Changed"<<'\n';
        for(const auto& s:f.scenarios)out<<std::left<<std::setw(28)<<s.name<<std::right<<std::setw(12)<<percent(s.low)<<std::setw(12)<<percent(s.median)<<std::setw(12)<<percent(s.average)<<std::setw(12)<<percent(s.high)<<std::setw(12)<<percent(s.loss_chance)<<std::setw(10)<<s.changed<<'\n';
        out<<"\nLEARNING EVIDENCE\nTraining rows "<<f.training_rows<<" across "<<f.training_symbols<<" symbols | forecast model horizon "<<f.modeled_sessions<<" sessions | latest local bar "<<f.last_date<<"\n"
           <<"Held-out observations "<<f.validation_rows<<" | non-overlapping test windows "<<f.independent_windows<<" | direction accuracy "<<percent(f.direction_accuracy)<<"\n"
           <<"Held-out log-return MAE "<<percent(f.model_mae)<<" vs mean baseline "<<percent(f.baseline_mae)<<" | relative skill "<<percent(f.skill)<<"\n"
           <<"Selected training lookback "<<percent(f.training_fraction)<<" of eligible dated observations | independent held-out cost-clearing signals "<<f.independent_entry_signals<<"\n"
           <<"Held-out signal mean net return "<<(f.independent_entry_signals?percent(f.heldout_trade_mean):"Unavailable")<<" | positive net return frequency "<<(f.independent_entry_signals?percent(f.heldout_trade_win_rate):"Unavailable")<<"\n"
           <<"Conservative held-out win-frequency lower bound (one-sided 90%): "<<(f.independent_entry_signals?percent(f.heldout_win_lower):"Unavailable")<<"\n"
           <<"Current regime: "<<(f.risk_off?"Risk-off":"No confirmed risk-off trend")<<" | "<<(f.broad_market_available?"Broad-market median":"Stock trend fallback")<<" 20/60-session returns "<<percent(std::expm1(f.market_trend_20))<<" / "<<percent(std::expm1(f.market_trend_60))<<"\n"
           <<"Maximum regime factor deviation "<<money(f.max_regime_z)<<" standard deviations | volatility floor, annualized "<<percent(f.volatility_floor*std::sqrt(252.0))<<"\n"
           <<"Current learned features "<<f.current_features<<'/'<<f.features<<" | fundamentals "<<f.fundamental_features<<" | macro "<<f.macro_features<<" | ridge ensemble share "<<percent(f.ridge_weight)<<"\n"
           <<"Leading standardized ridge contributions to predicted log-return (boosted component excluded):\n";
        for(std::size_t i=0;i<std::min<std::size_t>(12,f.effects.size());++i){const auto& e=f.effects[i];out<<"  "<<e.name<<" | "<<(e.present?money(e.value):"missing")<<" | "<<percent(e.contribution)<<'\n';}
        if(!f.gaps.empty()){out<<"Unavailable/unlearned factors: ";for(const auto& gap:f.gaps)out<<gap<<" ";out<<'\n';}
        const auto& local=history.at(d.symbol);
        const auto last=std::upper_bound(local.begin(),local.end(),asof,[](const std::string& date,const quant::Bar& bar){return date<bar.date;});
        quant::Settings baseline_settings;baseline_settings.fee_bps=cost_bps;baseline_settings.slip_bps=0;
        const auto baseline=quant::holding_signal(std::vector<quant::Bar>(local.begin(),last),baseline_settings,sessions);
        if(baseline.ready)out<<"Fixed-horizon technical baseline: estimated net-profit classification score "<<percent(baseline.probability)<<" | "<<baseline.samples<<" mature observations. The factor model's validation controls the assessment.\n";
        if(sessions>42)out<<"Recent 21-session cost-clearing confirmation: "<<(f.short_confirmation_ready?percent(f.short_confirmation):"Unavailable")<<".\n";
        if(f.risk_off)out<<"Risk-off continuation cap on modeled-horizon price drift: "<<percent(std::expm1(f.regime_drift_cap))<<" (observed 20/60-session trend with 63-session decay).\n";
        out<<"Stress shifts are hypothetical; Changed counts directly perturbed learned features. Residual resampling preserves historical error scale using the higher of recent and held-out volatility. The risk-off scenario adds a 10% adverse price gap after entry. A confirmed declining regime caps predicted drift at the decayed current trend except in the explicit business-upside scenario. Longer projections decay the learned drift and resample blocks. Historical dependence, future regime changes, dividends and execution uncertainty are incompletely represented.\n";
    }else if(d.price&&d.volatility){
        scenario::Assumptions a;a.price=*d.price;a.capital=std::max(100000.0,*d.price*2);a.sessions=sessions;a.cost_bps=cost_bps;a.annual_volatility=*d.volatility/100;
        const auto results=scenario::run(a);const auto& b=results.front();
        out<<"\nILLUSTRATIVE NEUTRAL SCENARIOS | zero assumed price drift, NSE historical volatility "<<percent(a.annual_volatility)<<"\n"
           <<"Base INR/share P05 "<<money(b.price_p05)<<" | median "<<money(b.price_median)<<" | mean after cost equivalent "<<money(*d.price+b.mean/b.shares)<<" | P95 "<<money(b.price_p95)<<"\n"
           <<"Base loss chance "<<percent(b.loss_probability)<<". Learned trade targets require the validation gates.\n";
        for(const auto& r:results)out<<"  "<<r.stress.name<<" | P05 "<<money(r.price_p05)<<" | median "<<money(r.price_median)<<" | P95 "<<money(r.price_p95)<<" | loss odds "<<percent(r.loss_probability)<<'\n';
        if(duration=="LONG")valuation_sensitivity(out,d,a);
    }else out<<"\nScenario probabilities unavailable without a usable model or verified volatility.\n";
    out<<"\nDATA REQUIREMENTS\nLocal licensed/authorized adjusted OHLCV: ml-data FILE. Point-in-time company factors: ml-factors FILE. A single year supports limited short-horizon learning; five-year forecasts need much longer independent history.\n";
    out<<"\nEXTERNAL MARKET CONDITIONS | latest available macro observations\n";
    const auto date_at=[&](int lag){const year_month_day value{sys_days{date}-days(lag)};std::ostringstream s;s<<int(value.year())<<'-'<<std::setfill('0')<<std::setw(2)<<unsigned(value.month())<<'-'<<std::setw(2)<<unsigned(value.day());return s.str();};
    const auto latest=[&](const std::string& name,const std::string& cutoff,const std::string& oldest){const factor::Point* result=nullptr;for(const auto& point:points)if(point.symbol=="GLOBAL"&&point.name==name&&point.date<=cutoff&&point.date>=oldest&&(!result||point.date>result->date))result=&point;return result;};
    for(const auto* name:{"repo_rate","fed_rate","gold_usd","oil_usd","copper_usd","aluminum_usd","coal_usd","usd_inr","rbi_meeting_30d","fed_meeting_30d"}){
        const std::string key=name;const bool rate=key=="repo_rate"||key=="fed_rate",meeting=key.ends_with("meeting_30d");const int age=meeting?3:rate?21:key=="usd_inr"?14:80;
        const auto* current=latest(key,asof,date_at(age));
        out<<"  "<<key<<" | ";
        if(!current){out<<"unavailable or stale\n";continue;}
        if(meeting)out<<(current->value>0?"scheduled decision within 30 days":"no scheduled decision within 30 days");
        else{out<<money(current->value)<<(rate?"%":"");const int lookback=key=="usd_inr"?30:90;const auto* prior=latest(key,date_at(lookback),date_at(lookback+age));if(prior&&(rate||prior->value>0))out<<" | "<<lookback<<"d change "<<(rate?money(current->value-prior->value)+" pp":percent(current->value/prior->value-1));}
        out<<" | available "<<current->date<<'\n';
    }
    if(macro_status!=0)out<<"Macro refresh failed; available cached observations were used.\n";
    std::ifstream meta("data/ml_macro_meta.txt");if(meta)out<<meta.rdbuf();
    out<<"Macro sources: https://data.bis.org/topics/CBPOL | https://www.worldbank.org/en/research/commodity-markets | https://fred.stlouisfed.org/series/DEXINUS | https://www.rbi.org.in/scripts/FS_PressRelease.aspx?prid=62422 | https://www.federalreserve.gov/newsevents/pressreleases/monetary20240809a.htm\n";
    out<<"\nOFFICIAL COMPANY / MARKET RESEARCH\n"<<d.text;
    if(f.fitted&&official_price&&!source.empty())out<<"\nProspective paper forecast: "<<(record_paper(d.symbol,asof,f)?"recorded":"already recorded for this symbol/date/horizon")<<". Review outcomes using ml-paper.\n";
    fs::create_directories("data/reports");const fs::path file="data/reports/"+d.symbol+"-wizard-"+id()+".txt";
    std::ofstream report(file);report<<out.str();report.close();if(!report)throw std::runtime_error("Could not save ML wizard report");
    std::cout<<out.str()<<"\nSaved report: "<<fs::absolute(file).string()<<'\n';
}
}
