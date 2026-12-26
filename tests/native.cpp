#define main lfhft_cli_main
#include "../src/main.cpp"
#undef main
#include <cassert>

int main() {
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
