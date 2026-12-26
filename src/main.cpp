#include "quant.hpp"
#include "analysis.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <windows.h>

namespace fs = std::filesystem;
using quant::Bar;
using History = std::map<std::string, std::vector<Bar>>;
constexpr double initial_cash = 1000000;
const std::vector<std::string> defaults{"RELIANCE", "TCS", "INFY", "HDFCBANK", "ICICIBANK", "SBIN"};
struct Position { int shares = 0; double cost = 0, mark = 0; };
struct Fill { std::string date, symbol, side; int shares; double price, fee; };
struct Decision { std::string date, symbol, action, reason; double probability; };
struct EquityPoint { std::string date; double value, cash, drawdown; };
struct Account {
    std::string date;
    double capital = initial_cash, cash = initial_cash, peak = initial_cash, max_drawdown = 0;
    bool halted = false;
    long long last_quote_epoch = 0;
    std::vector<std::string> watch = defaults;
    std::map<std::string, Position> positions;
    std::vector<Fill> fills;
    std::vector<Decision> decisions;
    std::vector<EquityPoint> equity_history;
    quant::Settings settings;
};

std::string upper(std::string value) {
    for (char& ch : value) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return value;
}
bool symbol_ok(const std::string& value) { return std::regex_match(value, std::regex("[A-Z0-9][A-Z0-9&._-]{0,24}")); }
bool date_ok(const std::string& value) {
    if (!std::regex_match(value, std::regex("[0-9]{4}-[0-9]{2}-[0-9]{2}"))) return false;
    using namespace std::chrono;
    return year_month_day{year{std::stoi(value.substr(0,4))}, month{static_cast<unsigned>(std::stoi(value.substr(5,2)))}, day{static_cast<unsigned>(std::stoi(value.substr(8,2)))}}.ok();
}
std::chrono::sys_days parse_day(const std::string& value) {
    using namespace std::chrono;
    return sys_days{year{std::stoi(value.substr(0,4))}/static_cast<unsigned>(std::stoi(value.substr(5,2)))/static_cast<unsigned>(std::stoi(value.substr(8,2)))};
}
std::string date_string(std::chrono::sys_days value) {
    const std::chrono::year_month_day d{value};
    std::ostringstream out;
    out << static_cast<int>(d.year()) << '-' << std::setfill('0') << std::setw(2) << static_cast<unsigned>(d.month()) << '-' << std::setw(2) << static_cast<unsigned>(d.day());
    return out.str();
}
std::string money(double value) { std::ostringstream out; out << std::fixed << std::setprecision(2) << value; return out.str(); }
std::string pct(double value) { return money(value * 100) + "%"; }
double equity(const Account& account) {
    double value = account.cash;
    for (const auto& [symbol, pos] : account.positions) value += pos.shares * pos.mark;
    return value;
}
void record_mark(Account& account) {
    const auto value = equity(account);
    account.peak = std::max(account.peak, value);
    account.max_drawdown = std::max(account.max_drawdown, 1 - value / account.peak);
    if (account.max_drawdown >= account.settings.drawdown_cap) account.halted = true;
}
void record_session(Account& account) {
    if (account.date.empty()) return;
    const EquityPoint point{account.date,equity(account),account.cash,1-equity(account)/account.peak};
    if (!account.equity_history.empty() && account.equity_history.back().date == account.date) account.equity_history.back() = point;
    else account.equity_history.push_back(point);
}

// Atomic replace on Windows, with one process holding the state directory lock.
void save(const Account& account, const std::string& mode) {
    const auto path = "data/" + mode + ".state";
    const auto temp = path + ".tmp";
    std::ofstream out(temp, std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot save state");
    out << std::setprecision(17) << "LFHFT5 " << (account.date.empty() ? "-" : account.date) << ' ' << account.cash << ' ' << account.peak << ' ' << account.max_drawdown << ' ' << account.halted << ' ' << account.last_quote_epoch << ' ' << account.capital << '\n';
    const auto& s = account.settings;
    out << s.buy << ' ' << s.sell << ' ' << s.fee_bps << ' ' << s.slip_bps << ' ' << s.position_cap << ' ' << s.exposure_cap << ' ' << s.drawdown_cap << '\n';
    out << account.watch.size() << '\n';
    for (const auto& symbol : account.watch) out << symbol << '\n';
    out << account.positions.size() << '\n';
    for (const auto& [symbol, pos] : account.positions) out << symbol << ' ' << pos.shares << ' ' << pos.cost << ' ' << pos.mark << '\n';
    out << account.fills.size() << '\n';
    for (const auto& fill : account.fills) out << fill.date << ' ' << fill.symbol << ' ' << fill.side << ' ' << fill.shares << ' ' << fill.price << ' ' << fill.fee << '\n';
    out << account.decisions.size() << '\n';
    for (const auto& d : account.decisions) out << d.date << ' ' << d.symbol << ' ' << d.action << ' ' << d.probability << ' ' << std::quoted(d.reason) << '\n';
    out << account.equity_history.size() << '\n';
    for (const auto& point : account.equity_history) out << point.date << ' ' << point.value << ' ' << point.cash << ' ' << point.drawdown << '\n';
    out.close();
    if (!out || !MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) throw std::runtime_error("State write failed; previous state preserved");
}
Account load(const std::string& mode) {
    Account account;
    std::ifstream in("data/" + mode + ".state");
    if (!in) return account;
    std::string magic;
    in >> magic >> account.date >> account.cash >> account.peak >> account.max_drawdown >> account.halted;
    if (magic == "LFHFT3" || magic == "LFHFT4" || magic == "LFHFT5") in >> account.last_quote_epoch;
    else if (magic != "LFHFT2") throw std::runtime_error("State format is invalid");
    if (magic == "LFHFT5") in >> account.capital;
    if (account.date == "-") account.date.clear();
    auto& s = account.settings;
    in >> s.buy >> s.sell >> s.fee_bps >> s.slip_bps >> s.position_cap >> s.exposure_cap >> s.drawdown_cap;
    std::size_t count;
    in >> count;
    if (!in || count > 100) throw std::runtime_error("Invalid watchlist in state");
    account.watch.resize(count);
    for (auto& symbol : account.watch) in >> symbol;
    in >> count;
    if (!in || count > 100) throw std::runtime_error("Invalid positions in state");
    for (std::size_t i = 0; i < count; ++i) { std::string symbol; Position pos; in >> symbol >> pos.shares >> pos.cost >> pos.mark; account.positions[symbol] = pos; }
    in >> count;
    if (!in || count > 1000000) throw std::runtime_error("Invalid fill log in state");
    for (std::size_t i = 0; i < count; ++i) { Fill fill; in >> fill.date >> fill.symbol >> fill.side >> fill.shares >> fill.price >> fill.fee; account.fills.push_back(fill); }
    if (magic == "LFHFT4" || magic == "LFHFT5") {
        in >> count;
        if (!in || count > 1000000) throw std::runtime_error("Invalid decision log in state");
        for (std::size_t i=0;i<count;++i) { Decision d; in >> d.date >> d.symbol >> d.action >> d.probability >> std::quoted(d.reason); account.decisions.push_back(std::move(d)); }
    }
    if (magic == "LFHFT5") {
        in >> count;
        if (!in || count > 1000000) throw std::runtime_error("Invalid equity history in state");
        for (std::size_t i=0;i<count;++i) { EquityPoint point; in >> point.date >> point.value >> point.cash >> point.drawdown; account.equity_history.push_back(std::move(point)); }
    }
    if (!std::isfinite(account.capital) || account.capital <= 0) throw std::runtime_error("Invalid initial capital");
    if (!in) throw std::runtime_error("State is incomplete");
    return account;
}

std::vector<Bar> generated(const std::string& symbol) {
    unsigned seed = 2166136261u;
    for (unsigned char c : symbol) seed = (seed ^ c) * 16777619u;
    std::mt19937 rng(seed);
    std::normal_distribution<double> noise(0, 0.009);
    std::vector<Bar> bars;
    double price = 200 + seed % 2600;
    auto day = std::chrono::sys_days{std::chrono::year{2022}/1/3};
    for (std::size_t i = 0; bars.size() < 750; ++day) {
        auto weekday = std::chrono::weekday{day};
        if (weekday == std::chrono::Saturday || weekday == std::chrono::Sunday) continue;
        const double trend = (static_cast<int>((i / 55 + seed % 4) % 4) - 1.5) * 0.003;
        const double open = price * std::exp(noise(rng) * 0.5);
        const double close = open * std::exp(trend + noise(rng));
        bars.push_back({date_string(day), open, std::max(open,close)*1.004, std::min(open,close)*0.996, close, 1000000 + std::abs(noise(rng))*1e8});
        price = close;
        ++i;
    }
    return bars;
}

History read_history(const fs::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Missing price history: " + path.string());
    History history;
    std::string line;
    if (!std::getline(in,line)) throw std::runtime_error("Empty price history");
    if (line.starts_with("\xef\xbb\xbf")) line.erase(0,3);
    if (line != "symbol,date,open,high,low,close,volume") throw std::runtime_error("Expected CSV header symbol,date,open,high,low,close,volume");
    while (std::getline(in,line)) {
        if (line.empty()) continue;
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        std::string symbol, extra;
        Bar bar{};
        if (!(row >> symbol >> bar.date >> bar.open >> bar.high >> bar.low >> bar.close >> bar.volume) || row >> extra || !symbol_ok(symbol) || !date_ok(bar.date)
            || !std::isfinite(bar.open) || !std::isfinite(bar.high) || !std::isfinite(bar.low) || !std::isfinite(bar.close) || !std::isfinite(bar.volume)
            || bar.low <= 0 || bar.low > std::min(bar.open,bar.close) || bar.high < std::max(bar.open,bar.close) || bar.volume < 0) throw std::runtime_error("Invalid OHLCV row: " + line);
        history[symbol].push_back(bar);
    }
    for (auto& [symbol, bars] : history) {
        std::sort(bars.begin(), bars.end(), [](const Bar& a, const Bar& b) { return a.date < b.date; });
        if (std::adjacent_find(bars.begin(), bars.end(), [](const Bar& a, const Bar& b) { return a.date == b.date; }) != bars.end()) throw std::runtime_error("Duplicate date for " + symbol);
    }
    if (history.empty()) throw std::runtime_error("Empty market history");
    return history;
}

std::string trim(std::string text) {
    const auto first=text.find_first_not_of(" \t\r\n");
    if (first==std::string::npos) return {};
    return text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
}

std::vector<std::string> csv_fields(const std::string& line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted=false;
    for (std::size_t i=0;i<line.size();++i) {
        const char c=line[i];
        if (c=='"') {
            if (quoted && i+1<line.size() && line[i+1]=='"') { field+='"'; ++i; }
            else quoted=!quoted;
        } else if (c==',' && !quoted) { fields.push_back(trim(field)); field.clear(); }
        else field+=c;
    }
    if (quoted) throw std::runtime_error("Unclosed quoted CSV field");
    fields.push_back(trim(field));
    return fields;
}

std::string header_key(std::string text) {
    text=upper(text);
    std::erase_if(text,[](unsigned char c){return !std::isalnum(c);});
    return text;
}

std::string nse_date(std::string value) {
    if (date_ok(value)) return value;
    value=upper(value);
    std::smatch match;
    if (std::regex_match(value,match,std::regex("([0-9]{1,2})[- ]([A-Z]{3})[- ]([0-9]{4})"))) {
        const std::string months="JANFEBMARAPRMAYJUNJULAUGSEPOCTNOVDEC";
        const auto month=months.find(match[2]);
        if (month!=std::string::npos && month%3==0) {
            std::ostringstream out; out<<match[3]<<'-'<<std::setfill('0')<<std::setw(2)<<month/3+1<<'-'<<std::setw(2)<<std::stoi(match[1]);
            if (date_ok(out.str())) return out.str();
        }
    }
    throw std::runtime_error("Unrecognized NSE trading date: "+value);
}

double csv_number(std::string value) {
    std::erase(value,',');
    std::size_t used=0;
    const double result=std::stod(value,&used);
    if (used!=value.size() || !std::isfinite(result)) throw std::runtime_error("Invalid numeric value: "+value);
    return result;
}

History read_bhavcopy_folder(const fs::path& directory, const std::vector<std::string>& watch) {
    if (!fs::is_directory(directory)) throw std::runtime_error("Specify a folder containing extracted NSE cash Bhavcopy CSVs");
    History history;
    const std::set<std::string> tickers(watch.begin(),watch.end());
    for (const auto& entry:fs::directory_iterator(directory)) {
        if (!entry.is_regular_file() || upper(entry.path().extension().string())!=".CSV") continue;
        std::ifstream in(entry.path());
        std::string line;
        if (!std::getline(in,line)) throw std::runtime_error("Empty CSV: "+entry.path().string());
        const auto raw=csv_fields(line);
        std::map<std::string,std::size_t> columns;
        for (std::size_t i=0;i<raw.size();++i) columns[header_key(raw[i])]=i;
        const auto col=[&](std::initializer_list<const char*> aliases) {
            for (const auto* alias:aliases) if (columns.contains(alias)) return columns.at(alias);
            throw std::runtime_error("Missing required NSE column in "+entry.path().string()+": "+*aliases.begin());
        };
        const auto ticker=col({"TCKRSYMB","SYMBOL"}), series=col({"SCTYSRS","SERIES"}), date=col({"TRADDT","TIMESTAMP","DATE"});
        const auto open=col({"OPNPRIC","OPEN","OPENPRICE"}), high=col({"HGHPRIC","HIGH","HIGHPRICE"}), low=col({"LWPRIC","LOW","LOWPRICE"});
        const auto close=col({"CLSPRIC","CLOSE","CLOSEPRICE"}), volume=col({"TTLTRADGVOL","TOTTRDQTY","TOTALTRADEDQUANTITY","VOLUME"});
        const auto maxcol=std::max({ticker,series,date,open,high,low,close,volume});
        while (std::getline(in,line)) {
            if (trim(line).empty()) continue;
            const auto row=csv_fields(line);
            if (row.size()<=maxcol) throw std::runtime_error("Short row in "+entry.path().string());
            const auto name=upper(row[ticker]);
            if (upper(row[series])!="EQ" || !tickers.contains(name)) continue;
            Bar bar{nse_date(row[date]),csv_number(row[open]),csv_number(row[high]),csv_number(row[low]),csv_number(row[close]),csv_number(row[volume])};
            if (bar.low<=0 || bar.low>std::min(bar.open,bar.close) || bar.high<std::max(bar.open,bar.close) || bar.volume<0) throw std::runtime_error("Invalid equity OHLCV for "+name+" "+bar.date);
            history[name].push_back(bar);
        }
    }
    for (const auto& name:watch) {
        if (!history.contains(name)) throw std::runtime_error("No EQ series records found for "+name);
        auto& bars=history.at(name);
        std::sort(bars.begin(),bars.end(),[](const Bar& a,const Bar& b){return a.date<b.date;});
        if (std::adjacent_find(bars.begin(),bars.end(),[](const Bar& a,const Bar& b){return a.date==b.date;})!=bars.end()) throw std::runtime_error("Duplicate trading date in Bhavcopy files for "+name);
    }
    return history;
}

void adjust_history(History& history, const fs::path& path) {
    if (path.empty()) return;
    std::ifstream in(path);
    std::string line;
    if (!std::getline(in,line) || trim(line)!="symbol,date,price_factor,volume_factor") throw std::runtime_error("Adjustment CSV header must be symbol,date,price_factor,volume_factor");
    std::set<std::pair<std::string,std::string>> events;
    while (std::getline(in,line)) {
        if (trim(line).empty()) continue;
        const auto fields=csv_fields(line);
        if (fields.size()!=4 || !symbol_ok(fields[0]) || !date_ok(fields[1]) || !events.emplace(fields[0],fields[1]).second) throw std::runtime_error("Invalid or duplicate adjustment row");
        const double price=csv_number(fields[2]), volume=csv_number(fields[3]);
        if (!(price>0 && volume>0)) throw std::runtime_error("Adjustment factors must be positive");
        if (!history.contains(fields[0])) continue;
        for (auto& bar:history.at(fields[0])) {
            if (bar.date>=fields[1]) break;
            bar.open*=price; bar.high*=price; bar.low*=price; bar.close*=price; bar.volume*=volume;
            if (!std::isfinite(bar.high) || !std::isfinite(bar.volume) || bar.low<=0) throw std::runtime_error("Adjustment factors overflowed price or volume");
        }
    }
}

void write_history(const History& history,const fs::path& path) {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("Cannot write normalized history");
    out<<"symbol,date,open,high,low,close,volume\n"<<std::setprecision(17);
    for (const auto& [name,bars]:history) for (const auto& bar:bars) out<<name<<','<<bar.date<<','<<bar.open<<','<<bar.high<<','<<bar.low<<','<<bar.close<<','<<bar.volume<<'\n';
    out.close();
    if (!out) throw std::runtime_error("Normalized history write failed");
}

void merge_context(History& history, const std::string& mode) {
    std::ifstream in("data/" + mode + "_context.csv");
    if (!in) return;
    std::string line;
    if (!std::getline(in,line) || line != "symbol,date,sentiment") throw std::runtime_error("Expected context CSV header symbol,date,sentiment");
    std::set<std::pair<std::string,std::string>> seen;
    while (std::getline(in,line)) {
        if (line.empty()) continue;
        std::replace(line.begin(),line.end(),',',' ');
        std::istringstream row(line);
        std::string symbol,date,extra; double sentiment;
        if (!(row>>symbol>>date>>sentiment) || row>>extra || !symbol_ok(symbol) || !date_ok(date) || !std::isfinite(sentiment) || sentiment < -1 || sentiment > 1 || !seen.emplace(symbol,date).second) throw std::runtime_error("Invalid or duplicate context row: " + line);
        if (!history.contains(symbol)) continue;
        auto& bars = history.at(symbol);
        auto it = std::lower_bound(bars.begin(),bars.end(),date,[](const Bar& bar,const std::string& day) { return bar.date < day; });
        if (it != bars.end() && it->date == date) it->sentiment = sentiment;
    }
}
History get_history(const Account& account, const std::string& mode) {
    if (mode != "demo") {
        auto history = read_history(mode == "csv" ? "data/history.csv" : "data/feed_bars.csv");
        merge_context(history,mode);
        return history;
    }
    History history;
    for (const auto& symbol : account.watch) history.emplace(symbol, generated(symbol));
    for (const auto& decision : account.decisions) if (!history.contains(decision.symbol)) history.emplace(decision.symbol,generated(decision.symbol));
    return history;
}
std::vector<Bar> known(const std::vector<Bar>& bars, const std::string& date) {
    return {bars.begin(), std::upper_bound(bars.begin(), bars.end(), date, [](const std::string& d, const Bar& b) { return d < b.date; })};
}
const Bar* find_bar(const std::vector<Bar>& bars, const std::string& date) {
    const auto it = std::lower_bound(bars.begin(), bars.end(), date, [](const Bar& b, const std::string& d) { return b.date < d; });
    return it != bars.end() && it->date == date ? &*it : nullptr;
}
std::set<std::string> sessions(const History& history, const Account& account) {
    std::set<std::string> common;
    bool first = true;
    for (const auto& symbol : account.watch) {
        if (!history.contains(symbol)) throw std::runtime_error("No data for " + symbol + "; update watchlist");
        std::set<std::string> dates;
        for (const auto& bar : history.at(symbol)) dates.insert(bar.date);
        if (first) { common = std::move(dates); first = false; }
        else { std::set<std::string> next; std::set_intersection(common.begin(),common.end(),dates.begin(),dates.end(),std::inserter(next,next.begin())); common = std::move(next); }
    }
    return common;
}
void initialize(Account& account, const History& history) {
    if (!account.date.empty()) return;
    const auto dates = sessions(history, account);
    if (dates.size() < 170) throw std::runtime_error("Need at least 170 shared trading dates to start replay");
    auto it = dates.begin();
    std::advance(it, std::min<std::size_t>(300, dates.size() * 7 / 10) - 1);
    account.date = *it;
}

struct Quote {
    double bid, ask, mark;
    int bid_size = std::numeric_limits<int>::max(), ask_size = std::numeric_limits<int>::max();
};
void fill(Account& account, const std::string& symbol, const std::string& side, int shares, double price, const std::string& date) {
    if (shares <= 0) return;
    const double value = shares * price;
    const double fee = value * account.settings.fee_bps / 10000;
    auto& pos = account.positions[symbol];
    if (side == "BUY") {
        account.cash -= value + fee;
        pos.cost = (pos.cost * pos.shares + value + fee) / (pos.shares + shares);
        pos.shares += shares;
    } else {
        account.cash += value - fee;
        pos.shares -= shares;
    }
    account.fills.push_back({date,symbol,side,shares,price,fee});
    std::cout << "  [PAPER FILL] " << side << ' ' << std::setw(5) << shares << ' ' << std::setw(12) << symbol << " @ INR " << money(price) << '\n';
    if (pos.shares == 0) account.positions.erase(symbol);
}

void rebalance(Account& account, const History& history, const std::string& asof, const std::string& execution_date, const std::map<std::string,Quote>& quotes) {
    for (auto& [symbol, pos] : account.positions) {
        if (!quotes.contains(symbol)) throw std::runtime_error("Missing fresh quote for held position " + symbol);
        if (!history.contains(symbol)) throw std::runtime_error("Missing history for held position " + symbol);
        const auto* prior = find_bar(history.at(symbol),asof);
        if (!prior || std::abs(quotes.at(symbol).mark/prior->close-1)>0.25) throw std::runtime_error("Unresolved price discontinuity for held position " + symbol + "; verify corporate actions");
        pos.mark = quotes.at(symbol).mark;
    }
    record_mark(account);
    const auto& settings = account.settings;
    const double slip = settings.slip_bps / 10000;
    const auto starting_equity = equity(account);
    std::vector<std::pair<std::string,quant::Signal>> decisions;
    for (const auto& symbol : account.watch) {
        if (!history.contains(symbol) || !quotes.contains(symbol)) continue;
        auto bars = known(history.at(symbol),asof);
        auto signal = quant::signal(bars,settings);
        if (!bars.empty() && bars.back().date != asof) signal = {};
        // A large overnight discontinuity may be an unresolved corporate action.
        if (!bars.empty() && std::abs(quotes.at(symbol).mark / bars.back().close - 1) > 0.25) {
            std::cout << "  [SKIP] " << symbol << " overnight move >25%; check corporate actions\n";
            if (account.positions.contains(symbol)) account.halted = true;
            continue;
        }
        decisions.emplace_back(symbol,signal);
        if (signal.ready) {
            account.decisions.push_back({asof,symbol,signal.action,signal.reason,signal.probability});
            std::cout << "  [MODEL] " << std::setw(12) << symbol << ' ' << std::setw(5) << signal.action << " P(up) " << pct(signal.probability) << " | " << signal.reason << '\n';
        }
    }
    for (const auto& [symbol, signal] : decisions) {
        if (!account.positions.contains(symbol)) continue;
        auto pos = account.positions.at(symbol);
        const double price = quotes.at(symbol).bid * (1 - slip);
        const int allowed = static_cast<int>(std::min<double>(pos.shares,starting_equity * settings.position_cap / pos.mark));
        const double current_equity = equity(account);
        const double excess = std::max(0.0,current_equity-account.cash-current_equity*settings.exposure_cap);
        const int exposure_trim = static_cast<int>(std::min<double>(pos.shares,std::ceil(excess/pos.mark)));
        const int quantity = signal.action == "SELL" || account.halted ? pos.shares : std::max(pos.shares-allowed,exposure_trim);
        fill(account,symbol,"SELL",std::min(quantity,quotes.at(symbol).bid_size),price,execution_date);
    }
    std::sort(decisions.begin(),decisions.end(),[](const auto& a,const auto& b) { return a.second.probability > b.second.probability; });
    for (const auto& [symbol, signal] : decisions) {
        if (account.halted || signal.action != "BUY" || account.positions.contains(symbol)) continue;
        const auto quote = quotes.at(symbol);
        const auto current_equity = equity(account);
        const double gross = current_equity - account.cash;
        const double budget = std::min({account.cash, current_equity*settings.position_cap, std::max(0.0,current_equity*settings.exposure_cap-gross)});
        const double price = quote.ask * (1 + slip);
        const int quantity = static_cast<int>(std::min<double>(quote.ask_size,budget / (price * (1 + settings.fee_bps / 10000))));
        fill(account,symbol,"BUY",quantity,price,execution_date);
        if (account.positions.contains(symbol)) account.positions.at(symbol).mark = quote.mark;
    }
}

bool replay(Account& account, const History& history) {
    initialize(account,history);
    const auto dates = sessions(history,account);
    const auto next = dates.upper_bound(account.date);
    if (next == dates.end()) { std::cout << "Replay complete. No unseen market sessions remain.\n"; return false; }
    std::map<std::string,Quote> quotes;
    for (const auto& symbol : account.watch) {
        const auto* bar = find_bar(history.at(symbol),*next);
        if (bar) quotes[symbol] = {bar->open,bar->open,bar->open};
    }
    std::cout << "Session " << *next << " | signal close " << account.date << '\n';
    rebalance(account,history,account.date,*next,quotes);
    for (auto& [symbol,pos] : account.positions) pos.mark = find_bar(history.at(symbol),*next)->close;
    account.date = *next;
    record_mark(account);
    record_session(account);
    std::cout << "  Equity INR " << money(equity(account)) << " | cash INR " << money(account.cash) << (account.halted ? " | RISK HALT" : "") << '\n';
    return true;
}

void status(const Account& account, const std::string& mode) {
    std::cout << "\n" << (mode == "demo" ? "SYNTHETIC NSE-STYLE REPLAY" : mode == "csv" ? "USER DATA REPLAY" : "EXTERNAL DATA / LOCAL PAPER") << "   |   " << (account.date.empty()?"Not started":account.date) << "   |   " << (account.halted?"RISK HALTED":"PAPER ENABLED") << '\n';
    std::cout << "Equity INR " << money(equity(account)) << "  |  Cash INR " << money(account.cash) << "  |  Return " << pct(equity(account)/account.capital-1) << "  |  Max DD " << pct(account.max_drawdown) << '\n';
    std::cout << "Watchlist: "; for (const auto& symbol:account.watch) std::cout << symbol << ' '; std::cout << '\n';
    std::cout << std::left << std::setw(16) << "POSITION" << std::right << std::setw(10) << "SHARES" << std::setw(16) << "AVG COST" << std::setw(16) << "MARK" << std::setw(16) << "P&L INR" << '\n';
    for (const auto& [symbol,pos]:account.positions) std::cout << std::left << std::setw(16) << symbol << std::right << std::setw(10) << pos.shares << std::setw(16) << money(pos.cost) << std::setw(16) << money(pos.mark) << std::setw(16) << money(pos.shares*(pos.mark-pos.cost)) << '\n';
    std::cout << "Paper fills: " << account.fills.size() << "\n\n";
}
void analyze(const Account& account, const History& history, bool backtest) {
    if (account.date.empty()) throw std::runtime_error("Start replay or refresh live data first");
    std::cout << "Through " << account.date << (backtest?" | walk-forward, per-symbol all-in/cash vs buy-and-hold\n":" | next-session model\n");
    for (const auto& symbol:account.watch) {
        if (!history.contains(symbol)) { std::cout << symbol << " | missing data\n"; continue; }
        const auto bars = known(history.at(symbol),account.date);
        std::cout << std::left << std::setw(15) << symbol << std::right;
        if (backtest) {
            const auto v = quant::evaluate(bars,account.settings);
            if (!v.ready) { std::cout << " Insufficient observations\n"; continue; }
            std::cout << " Strategy " << std::setw(9) << pct(v.strategy) << "  B&H " << std::setw(9) << pct(v.benchmark) << "  Accuracy " << pct(v.accuracy) << "  DD " << pct(v.drawdown) << "  Brier " << money(v.brier) << "  n=" << v.samples << "  trades=" << v.trades << '\n';
        } else {
            const auto s = quant::signal(bars,account.settings);
            if (!s.ready) { std::cout << " Insufficient observations\n"; continue; }
            std::cout << " INR " << std::setw(10) << money(bars.back().close) << "  " << std::setw(5) << s.action << "  P(up) " << std::setw(7) << pct(s.probability) << "  n=" << s.samples << "  " << s.reason << '\n';
        }
    }
}

void scorecard(const Account& account, const History& history, const std::string& mode) {
    std::size_t count=0, correct=0;
    double brier=0;
    for (const auto& decision:account.decisions) {
        if (!history.contains(decision.symbol)) continue;
        const auto bars=known(history.at(decision.symbol),account.date);
        const auto it=std::lower_bound(bars.begin(),bars.end(),decision.date,[](const Bar& b,const std::string& d){return b.date<d;});
        if (it==bars.end() || it->date!=decision.date || std::distance(it,bars.end())<3) continue;
        const bool up=(it+2)->open>(it+1)->open;
        count++; correct+=((decision.probability>=0.5)==up)?1:0;
        brier+=std::pow(decision.probability-(up?1:0),2);
    }
    std::cout << "Recorded forecasts: " << account.decisions.size() << " | matured in available history: " << count << '\n';
    if (count) std::cout << "Forward paper prediction accuracy: " << pct(static_cast<double>(correct)/count) << " | Brier: " << money(brier/count) << '\n';
    else std::cout << "More completed sessions are required to score paper forecasts.\n";
    status(account,mode);
}

void performance(const Account& account) {
    std::cout << "\nPAPER PORTFOLIO | Daily marked equity\n";
    std::cout << "Initial INR " << money(account.capital) << " | current INR " << money(equity(account)) << " | total return " << pct(equity(account)/account.capital-1) << " | max drawdown " << pct(account.max_drawdown) << '\n';
    const auto& marks=account.equity_history;
    if (marks.empty()) { std::cout << "No recorded daily marks; run paper sessions first.\n"; return; }
    double session_sum=0, squared_sum=0;
    unsigned num_returns=0;
    for (std::size_t i=1;i<marks.size();++i) {
        if (marks[i-1].value<=0) continue;
        const double r=marks[i].value/marks[i-1].value-1;
        session_sum+=r; squared_sum+=r*r; ++num_returns;
    }
    std::cout << "Recorded sessions " << marks.size() << " | " << marks.front().date << " through " << marks.back().date << '\n';
    if (num_returns>=2) {
        const double mean=session_sum/num_returns;
        const double sd=std::sqrt(std::max(0.0,(squared_sum-num_returns*mean*mean)/(num_returns-1)));
        std::cout << "Mean marked-session return " << pct(mean) << " | session volatility " << pct(sd);
        if (sd>0) std::cout << " | unannualized return/volatility " << money(mean/sd);
        std::cout << '\n';
    }
    const auto range=std::minmax_element(marks.begin(),marks.end(),[](const EquityPoint& a,const EquityPoint& b){return a.value<b.value;});
    const double low=range.first->value, high=range.second->value;
    const std::string levels=" .:-=+*#%@";
    std::string chart;
    const auto width=std::min<std::size_t>(72,marks.size());
    for (std::size_t i=0;i<width;++i) {
        const auto index=width>1?i*(marks.size()-1)/(width-1):0;
        const auto normalized=high>low?(marks[index].value-low)/(high-low):0.5;
        chart+=levels[static_cast<std::size_t>(std::clamp(normalized,0.0,1.0)*(levels.size()-1))];
    }
    std::cout << "Equity curve   [" << chart << "]\n" << "Low " << money(low) << " | high " << money(high) << '\n';
    std::cout << "DATE           EQUITY INR         CASH INR      DRAWDOWN\n";
    for (std::size_t i=marks.size()-std::min<std::size_t>(10,marks.size());i<marks.size();++i) {
        const auto& point=marks[i];
        std::cout << point.date << std::setw(17) << money(point.value) << std::setw(17) << money(point.cash) << std::setw(15) << pct(point.drawdown) << '\n';
    }
}

// All shell arguments are validated before reaching the fixed network adapter command.
int bridge(const std::vector<std::string>& args) {
    std::string command = "node src\\bridge.mjs";
    for (const auto& arg : args) {
        if (!std::regex_match(arg,std::regex("[A-Za-z0-9&_.: -]{1,100}"))) throw std::runtime_error("Unsupported network argument");
        command += " \"" + arg + "\"";
    }
    return std::system(command.c_str());
}

void help() {
    std::cout << "\n  LF / HFT   |   INDIA EQUITY RESEARCH TERMINAL\n"
              << "  Daily statistical signals, native C++ paper engine, INR accounting\n\n"
              << "  analyze                   Guided stock research and Monte Carlo scenarios\n"
              << "  wizard                    ML investment wizard (symbol + holding period)\n"
              << "  wizard TCS 1m             Fit, validate and simulate a one-month cash-equity trade\n"
              << "  ml-data \"FILE.csv\"        Copy authorized adjusted OHLCV training history locally\n"
              << "  ml-factors \"FILE.csv\"     Copy dated company and macro training factors locally\n"
              << "  macro-refresh             Refresh official macroeconomic training series\n"
              << "  ml-paper                  Review prospective wizard paper forecasts and matured outcomes\n"
              << "  analyze TCS SHORT 1m 100000  Quick one-month investment analysis\n"
              << "  filing SYMBOL              Import an official XBRL financial statement\n"
              << "  status                    Account and watchlist\n"
              << "  capital INR               Set initial paper capital before first session\n"
              << "  add SYMBOL / remove SYMBOL  Manage watchlist (close holdings before removal)\n"
              << "  watchlist SYMBOL ...      Replace watchlist\n"
              << "  mode demo|csv|feed         Switch independent paper accounts\n"
              << "  import \"FILE.csv\"         Import licensed/user OHLCV replay data\n"
              << "  import-nse \"FOLDER\" [\"ADJUSTMENTS.csv\"]  Import local NSE cash Bhavcopy CSVs for current watchlist\n"
              << "  signals / backtest        Model estimates and chronological evaluation\n"
              << "  step [N]                  Replay N unseen sessions\n"
              << "  run [N]                   Autonomous replay; feed mode polls N times\n"
              << "  auto                      Continuous feed polling (Ctrl+C to stop)\n"
              << "  refresh                   Read authorized feed and daily rebalance\n"
              << "  config [KEY VALUE]        View or update model / risk settings\n"
              << "  trades                    Paper execution ledger\n"
              << "  decisions [N]             Latest recorded model forecasts\n"
              << "  scorecard                 Matured forward paper predictions\n"
              << "  performance               Paper equity curve and daily return statistics\n"
              << "  market                    Index, market breadth, VIX, watchlist screen\n"
              << "  nse tools                 Discover both official MCP tool catalogs\n"
              << "  nse call live|eod TOOL    Invoke discovered tool with data/nse_request.json\n"
              << "  nse quote SYMBOL          Delayed NSE cash-market research quote\n"
              << "  nse watch                 Quotes for current watchlist\n"
              << "  nse history SYMBOL [MONTHS] [END]  Daily research (max 3 months)\n"
              << "  nse breadth               Latest NSE market breadth\n"
              << "  nse index NIFTY 50        Delayed index quote\n"
              << "  nse movers / status       Delayed movers and source freshness\n"
              << "  nse actions SYMBOL        Corporate action research\n"
              << "  nse search TEXT           Look up NSE symbols\n"
              << "  research SYMBOL           NSE quote, breadth, trend, volume, actions, news\n"
              << "  news SYMBOL               Public-source headline research\n"
              << "  help / quit               Commands / exit\n\n";
}

void feed_refresh(Account& account, std::chrono::system_clock::time_point now = std::chrono::system_clock::now()) {
    const auto initial_india = now + std::chrono::minutes(330);
    const auto initial_day = std::chrono::floor<std::chrono::days>(initial_india);
    const auto initial_weekday = std::chrono::weekday{initial_day};
    const auto initial_minutes = std::chrono::duration_cast<std::chrono::minutes>(initial_india-initial_day).count();
    if (initial_weekday == std::chrono::Saturday || initial_weekday == std::chrono::Sunday || initial_minutes < 555 || initial_minutes >= 930) throw std::runtime_error("Outside ordinary NSE cash-market session; waiting for fresh data");
    if (std::getenv("LFHFT_FEED_URL")) {
        std::vector<std::string> args{"feed"};
        args.insert(args.end(),account.watch.begin(),account.watch.end());
        if (bridge(args) != 0) throw std::runtime_error("External market-data request failed; no fills");
        now = std::chrono::system_clock::now();
    }
    auto history = get_history(account,"feed");
    std::ifstream in("data/feed_quotes.csv");
    std::string session, previous;
    long long generated_at;
    if (!(in >> session >> previous >> generated_at) || !date_ok(session) || !date_ok(previous) || previous >= session || parse_day(session)-parse_day(previous)>std::chrono::days(7)) throw std::runtime_error("Missing or invalid authorized quote snapshot");
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    if (seconds < generated_at || seconds - generated_at > 60) throw std::runtime_error("Quote snapshot stale; no fills");
    if (generated_at <= account.last_quote_epoch) throw std::runtime_error("Snapshot already processed; waiting for newer feed data");
    const auto india = now + std::chrono::minutes(330);
    const auto day = std::chrono::floor<std::chrono::days>(india);
    const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(india-day).count();
    const auto weekday = std::chrono::weekday{day};
    if (date_string(day) != session || weekday == std::chrono::Saturday || weekday == std::chrono::Sunday || minutes < 555 || minutes >= 930) throw std::runtime_error("Snapshot outside normal NSE cash session; no fills");
    std::map<std::string,Quote> quotes;
    std::string symbol; Quote quote{}; long long quote_time;
    while (in >> symbol >> quote.bid >> quote.ask >> quote.mark >> quote_time >> quote.bid_size >> quote.ask_size) {
        if (symbol_ok(symbol) && quote.bid > 0 && quote.ask >= quote.bid && quote.mark > 0 && std::isfinite(quote.ask) && std::isfinite(quote.mark) && quote_time <= seconds && seconds-quote_time <= 60 && quote.bid_size > 0 && quote.ask_size > 0) quotes[symbol] = quote;
    }
    for (const auto& ticker : account.watch) {
        if (!quotes.contains(ticker) || !history.contains(ticker) || history.at(ticker).back().date != previous) throw std::runtime_error("Missing fresh quote or previous completed bar for " + ticker);
        const auto bars = known(history.at(ticker),previous);
        if (std::abs(quotes.at(ticker).mark / bars.back().close - 1) > 0.25) throw std::runtime_error("Large price discontinuity for " + ticker + "; verify corporate action and feed");
    }
    if (account.date > session) throw std::runtime_error("Snapshot older than paper state");
    if (account.date < session) {
        rebalance(account,history,previous,session,quotes);
        account.date = session;
    } else {
        for (auto& [ticker,pos] : account.positions) pos.mark = quotes.at(ticker).mark;
        record_mark(account);
        if (account.halted) {
            const auto holdings = account.positions;
            for (const auto& [ticker,pos] : holdings) fill(account,ticker,"SELL",std::min(pos.shares,quotes.at(ticker).bid_size),quotes.at(ticker).bid*(1-account.settings.slip_bps/10000),session);
        }
    }
    record_mark(account);
    record_session(account);
    account.last_quote_epoch = generated_at;
    status(account,"feed");
}

void config(Account& account, std::istringstream& input) {
    auto& s = account.settings;
    std::map<std::string,double*> options{{"buy",&s.buy},{"sell",&s.sell},{"fee_bps",&s.fee_bps},{"slip_bps",&s.slip_bps},{"position_cap",&s.position_cap},{"exposure_cap",&s.exposure_cap},{"drawdown_cap",&s.drawdown_cap}};
    std::string key;
    if (input >> key) {
        double value;
        if (!options.contains(key) || !(input >> value) || !std::isfinite(value)) throw std::runtime_error("Invalid configuration; enter config to list keys");
        *options.at(key) = value;
        if (s.buy <= 0.5 || s.buy >= 1 || s.sell <= 0 || s.sell >= 0.5 || s.fee_bps < 0 || s.fee_bps > 500 || s.slip_bps < 0 || s.slip_bps > 500 || s.position_cap <= 0 || s.position_cap > 1 || s.exposure_cap < s.position_cap || s.exposure_cap > 1 || s.drawdown_cap <= 0 || s.drawdown_cap >= 1) throw std::runtime_error("Configuration outside valid bounds");
    }
    for (const auto& [name,value] : options) std::cout << std::setw(16) << name << " = " << *value << '\n';
}

int main(int argc,char** argv) {
    try {
        fs::create_directories("data");
        // Windows named mutex is automatically released if the CLI exits unexpectedly.
        HANDLE mutex = CreateMutexA(nullptr,FALSE,"Local\\LFHFT_D_LF_HFT_PAPER_STATE");
        if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) throw std::runtime_error("Another terminal is running; close it before opening a second writer");
        std::string mode = "demo";
        auto account = load(mode);
        auto execute = [&](const std::string& line) {
            std::istringstream input(line);
            std::string command, arg;
            input >> command;
            if (command == "quit" || command == "exit") return false;
            if (command.empty()) return true;
            if (command == "help") help();
            else if (command == "status") status(account,mode);
            else if (command == "wizard") {
                std::vector<std::string> args;while(input>>std::quoted(arg,'"','\0'))args.push_back(arg);
                History history;std::string source;
                if(fs::exists("data/ml_history.csv")){source="data/ml_history.csv";history=read_history(source);}
                analysis::wizard(args,std::cin,bridge,account.settings.fee_bps+account.settings.slip_bps,history,source);
            }
            else if(command=="ml-data"||command=="ml-factors"){
                std::string extra;input>>std::quoted(arg,'"','\0');
                if(arg.empty()||input>>extra)throw std::runtime_error("Supply one authorized local CSV file");
                const fs::path target=command=="ml-data"?"data/ml_history.csv":"data/ml_factors.csv";
                if(command=="ml-data"){
                    const auto data=read_history(arg);std::size_t rows=0;for(const auto& [symbol,bars]:data)rows+=bars.size();
                    std::cout<<"Validated "<<rows<<" unique symbol/date observations across "<<data.size()<<" symbols.\n";
                }else{
                    const auto points=factor::read_points(arg);if(points.empty())throw std::runtime_error("No dated company factors in the file");
                    std::set<std::tuple<std::string,std::string,std::string>> keys;
                    for(const auto& p:points)if(!keys.emplace(p.symbol,p.date,p.name).second)throw std::runtime_error("Duplicate factor observation");
                    std::cout<<"Validated "<<points.size()<<" dated factor observations.\n";
                }
                if(!fs::exists(target)||!fs::equivalent(arg,target)){
                    const fs::path temporary=target.string()+".tmp";fs::copy_file(arg,temporary,fs::copy_options::overwrite_existing);fs::rename(temporary,target);
                }
                std::cout<<"Training data available at "<<fs::absolute(target).string()<<'\n';
            }
            else if(command=="macro-refresh"){
                if(bridge({"macro-refresh"})!=0)throw std::runtime_error("Macro refresh failed");
            }
            else if(command=="ml-paper"){
                History history;if(fs::exists("data/ml_history.csv"))history=read_history("data/ml_history.csv");
                analysis::paper_results(history,std::cout);
            }
            else if (command == "analyze" || command == "analyse" || command == "filing") {
                std::vector<std::string> args; while(input>>std::quoted(arg,'"','\0'))args.push_back(arg);
                if(command=="filing")analysis::import_filing(args,std::cin,bridge);
                else analysis::run(args,std::cin,bridge,account.settings.fee_bps+account.settings.slip_bps);
            }
            else if (command == "capital") {
                double amount; std::string extra;
                if (!(input>>amount) || input>>extra || !std::isfinite(amount) || amount<100 || amount>1e12) throw std::runtime_error("Enter paper capital between INR 100 and INR 1 trillion");
                if (!account.fills.empty() || !account.decisions.empty() || !account.equity_history.empty() || account.last_quote_epoch) throw std::runtime_error("Paper capital is locked after the first recorded session");
                Account next=account; next.capital=next.cash=next.peak=amount; next.max_drawdown=0; next.halted=false;
                save(next,mode); account=std::move(next); status(account,mode);
            }
            else if (command == "mode") {
                input >> arg; if (arg != "demo" && arg != "csv" && arg != "feed") throw std::runtime_error("Choose demo, csv or feed");
                auto next = load(arg); mode = arg; account = std::move(next); status(account,mode);
            } else if (command == "import") {
                input >> std::quoted(arg,'"','\0');
                if (arg.empty() || fs::exists("data/history.csv") || fs::exists("data/csv.state")) throw std::runtime_error("Import requires a new CSV account and unused data/history.csv");
                const auto history = read_history(arg);
                Account next; next.watch.clear();
                for (const auto& [symbol,bars] : history) { if (bars.size() >= 170 && next.watch.size() < 20) next.watch.push_back(symbol); }
                initialize(next,history);
                fs::copy_file(arg,"data/history.csv");
                save(next,"csv"); mode = "csv"; account = std::move(next); status(account,mode);
            } else if (command == "import-nse") {
                std::string adjustments;
                input>>std::quoted(arg,'"','\0'); input>>std::quoted(adjustments,'"','\0');
                if (arg.empty() || fs::exists("data/history.csv") || fs::exists("data/csv.state")) throw std::runtime_error("Import requires a new CSV account and unused data/history.csv");
                auto history=read_bhavcopy_folder(arg,account.watch);
                adjust_history(history,adjustments);
                Account next; next.watch=account.watch; next.settings=account.settings; next.capital=next.cash=next.peak=account.capital;
                initialize(next,history);
                if (adjustments.empty()) std::cout<<"Imported unadjusted exchange OHLCV. Verify splits, bonuses and other corporate actions before evaluating.\n";
                write_history(history,"data/history.tmp");
                fs::rename("data/history.tmp","data/history.csv");
                save(next,"csv"); mode="csv"; account=std::move(next); status(account,mode);
            } else if (command == "watchlist") {
                Account next = account; next.watch.clear();
                while (input >> arg) { arg = upper(arg); if (!symbol_ok(arg)) throw std::runtime_error("Invalid NSE symbol"); if (std::find(next.watch.begin(),next.watch.end(),arg)==next.watch.end()) next.watch.push_back(arg); }
                if (next.watch.empty() || next.watch.size() > 20) throw std::runtime_error("Supply 1-20 unique NSE symbols");
                for (const auto& [ticker,pos] : next.positions) if (std::find(next.watch.begin(),next.watch.end(),ticker)==next.watch.end()) throw std::runtime_error("Watchlist must include held position " + ticker);
                if (mode == "csv") { const auto history = get_history(next,mode); for (const auto& ticker : next.watch) if (!history.contains(ticker)) throw std::runtime_error("Symbol missing from imported data: " + ticker); }
                save(next,mode); account = std::move(next); status(account,mode);
            } else if (command == "config") {
                Account next = account; config(next,input); save(next,mode); account = std::move(next);
            } else if (command == "add" || command == "remove") {
                input >> arg; arg = upper(arg); if (!symbol_ok(arg)) throw std::runtime_error("Invalid NSE symbol");
                Account next = account;
                if (command == "add") {
                    if (next.watch.size() >= 20) throw std::runtime_error("Maximum 20 watchlist symbols");
                    if (std::find(next.watch.begin(),next.watch.end(),arg) == next.watch.end()) next.watch.push_back(arg);
                    if (mode == "csv" && !get_history(next,mode).contains(arg)) throw std::runtime_error("Symbol missing from imported data");
                } else {
                    if (next.positions.contains(arg)) throw std::runtime_error("Symbol has an open paper position");
                    std::erase(next.watch,arg);
                    if (next.watch.empty()) throw std::runtime_error("Keep at least one symbol");
                }
                save(next,mode); account = std::move(next); status(account,mode);
            } else if (command == "signals" || command == "backtest") {
                auto history = get_history(account,mode);
                if (mode != "feed") initialize(account,history);
                analyze(account,history,command=="backtest");
            } else if (command == "step" || command == "run" || command == "refresh" || command == "auto") {
                int count = command == "run" ? (mode == "feed" ? 10 : 30) : 1;
                if (input >> arg) { std::size_t parsed = 0; count = std::stoi(arg,&parsed); if (parsed != arg.size()) throw std::runtime_error("Invalid cycle count"); }
                if (count < 1 || count > 500) throw std::runtime_error("Cycle count must be 1-500");
                if (mode == "feed") {
                    for (int i=0;command == "auto" || i<count;++i) {
                        try { Account next = account; feed_refresh(next); save(next,mode); account = std::move(next); }
                        catch (const std::exception& error) { if (command != "auto" && command != "run") throw; std::cerr << "[FEED WAIT] " << error.what() << '\n'; }
                        if (command == "auto" || i+1<count) std::this_thread::sleep_for(std::chrono::seconds(60));
                    }
                } else {
                    if (command == "refresh" || command == "auto") throw std::runtime_error("Use step/run for replay; refresh/auto for feed mode");
                    const auto history = get_history(account,mode);
                    for (int i=0;i<count;++i) { Account next = account; if (!replay(next,history)) break; save(next,mode); account = std::move(next); }
                }
            } else if (command == "decisions") {
                std::size_t count=20; if (input>>arg) count=std::stoul(arg);
                const auto start=account.decisions.size()-std::min(count,account.decisions.size());
                for (std::size_t i=start;i<account.decisions.size();++i) { const auto& d=account.decisions[i]; std::cout << d.date << ' ' << std::setw(12) << d.symbol << ' ' << d.action << " P(up) " << pct(d.probability) << " | " << d.reason << '\n'; }
                if (account.decisions.empty()) std::cout << "No forecasts recorded; run a paper session.\n";
            } else if (command == "scorecard") {
                auto history=get_history(account,mode);
                scorecard(account,history,mode);
            } else if (command == "performance") {
                performance(account);
            } else if (command == "trades") {
                for (const auto& f:account.fills) std::cout << f.date << ' ' << std::setw(13) << f.symbol << ' ' << f.side << ' ' << f.shares << " @ " << money(f.price) << " fee " << money(f.fee) << '\n';
                if (account.fills.empty()) std::cout << "No paper fills yet.\n";
            } else if (command == "nse" || command == "news" || command == "research" || command == "market") {
                std::vector<std::string> args{command}; while (input >> std::quoted(arg,'"','\0')) args.push_back(arg);
                if (args.size()==2 && args[0]=="nse" && args[1]=="watch") args.insert(args.end(),account.watch.begin(),account.watch.end());
                if (args.size()==1 && command=="market") args.insert(args.end(),account.watch.begin(),account.watch.end());
                if (bridge(args) != 0) throw std::runtime_error("Research request failed");
            } else throw std::runtime_error("Unknown command; enter help");
            return true;
        };
        if (argc > 1) {
            std::ostringstream line; for(int i=1;i<argc;++i) { if(i>1) line << ' '; if(std::string(argv[i]).find(' ')!=std::string::npos) line << std::quoted(std::string(argv[i]),'"','\0'); else line << argv[i]; }
            execute(line.str());
        } else {
            help(); status(account,mode);
            std::string line;
            while (std::cout << "lfhft[" << mode << "]> " && std::getline(std::cin,line)) {
                try { if (!execute(line)) break; } catch(const std::exception& error) { std::cerr << "ERROR: " << error.what() << '\n'; }
            }
        }
        CloseHandle(mutex);
        return 0;
    } catch (const std::exception& error) { std::cerr << "ERROR: " << error.what() << '\n'; return 1; }
}
