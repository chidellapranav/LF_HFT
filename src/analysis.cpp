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
}
