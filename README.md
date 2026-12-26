# LF/HFT India

Local CMD equity research and quantitative paper-trading terminal for Indian cash equities. C++20 implements the market simulator, statistical model, position sizing, risk checks, accounting and order journal. A Node.js 20 adapter handles HTTPS, official NSE MCP negotiation and news research.

## Start in Windows CMD

```bat
cd /d D:\LF_HFT
build.cmd
lfhft.cmd
```

The build uses GCC (`g++` with C++20 support). Node.js 20 is required only for online research. There are no npm dependencies. `lfhft.cmd` also builds automatically if the executable is missing.

```text
lfhft[demo]> watchlist RELIANCE INFY TCS HDFCBANK SBIN
lfhft[demo]> capital 250000
lfhft[demo]> signals
lfhft[demo]> backtest
lfhft[demo]> run 30
lfhft[demo]> status
lfhft[demo]> performance
lfhft[demo]> trades
lfhft[demo]> nse watch
lfhft[demo]> market
lfhft[demo]> nse history RELIANCE 3
lfhft[demo]> news RELIANCE
```

The default opening paper balance in each account is INR 1,000,000. `capital` sets the starting balance before its first paper session. Watchlists, settings, positions, fills, daily marked equity and simulation cursors are persisted locally under `data/`. The default mode uses deterministic synthetic OHLCV with familiar NSE ticker labels. All synthetic prices and dates are demonstration values. The program can run one-off commands such as `lfhft.cmd nse quote RELIANCE` from CMD.

## Official NSE research

| Command | Source and output |
|---|---|
| `market` | Combined NSE market wrap, key indices, VIX, breadth and watchlist's daily close and three-month historical stats |
| `nse tools` | Discover current tool schemas from both official servers |
| `nse call eod TOOL` | Invoke any discovered informational tool, passing arguments in `data/nse_request.json` |
| `nse watch` | Delayed quote table for the account watchlist |
| `nse quote INFY` | Cash-market snapshot with its reported timestamps |
| `nse history INFY 3 2026-12-24` | Up to three months of daily data |
| `nse breadth` | Advance/decline data from Bhavcopy |
| `nse index NIFTY 50` | Delayed NSE index snapshot and historical comparisons |
| `nse movers NIFTY` | Near-real-time gainers and losers |
| `nse actions INFY` | Corporate actions |
| `nse search INFOSYS` | NSE symbol search |
| `nse status` | Cash-market data freshness |
| `research INFY` | Quote, breadth, moving average, 52-week range, volume, actions and news for one stock |
| `news INFY` | Recent headline links from Google News RSS, with simple keyword tone |

NSE documents its [official MCP service](https://www.nseindia.in/nse-mcp) as informational and educational. It offers delayed snapshots and daily history without an API key. Its data access does not grant model-training rights, and its site describes a 1–3 minute intraday delay. The terminal makes read-only research requests to `https://mcp.nseindia.in/cmmkt/mcp` and `https://mcp.nseindia.in/bhavcopy/cm/mcp`. It discovers tool schemas at runtime, reports API errors directly and displays original source timestamps. Headline retrieval is a bounded search, and keyword tone is a rough research aid. These research outputs are kept out of the model-training and execution inputs.

## Quantitative model and paper engine

The native model fits regularized logistic regression separately for each watched stock. Features include 5/20/60-session momentum, moving-average deviation, volatility, relative volume, RSI and optional as-of-close event sentiment. Labels represent direction from the next session's open to the following session's open. At each replay step the model refits using only completed, available labels. Historical evaluation uses an expanding chronological training window, refitted every 20 samples, with the unavailable preceding label purged.

`signals` displays estimated probability, action, sample count and strongest feature contribution. `backtest` reports out-of-sample strategy return, passive benchmark return, direction accuracy, Brier score, maximum drawdown and trade count. The benchmark and strategy are per-stock all-in/cash diagnostics. The paper portfolio uses independent sizing and constraints.

`decisions 20` shows the most recent forecasts recorded during actual paper sessions. `scorecard` measures direction accuracy and Brier score only after each recorded forecast's outcome is available, using the paper account's current data cursor. This lets you evaluate forward performance as the simulation runs.

On replay, signals are formed at one session's close and orders are simulated at the next session's open. The portfolio holds whole shares, is long-only, and uses configurable estimated transaction costs and slippage. The defaults are 20% maximum target allocation per stock, 80% maximum entry exposure and a 15% peak-to-trough drawdown halt. `config` displays settings; for example `config buy 0.60` changes the buy probability threshold. Fee and slippage values are basis points per side. They are assumptions, so change them to reflect your instrument and actual cost schedule.

The model is experimental. Out-of-sample metrics and synthetic returns are diagnostic, and live outcomes may differ materially. [Investor.gov guidance on performance claims](https://www.investor.gov/introduction-investing/general-resources/news-alerts/alerts-bulletins/investor-bulletins-47).

## Historical paper replay using your data

Export data you have permission to use for quantitative training and simulation in the following CSV structure. Use split/bonus-adjusted, internally consistent OHLCV and one row per symbol and exchange trading date. The example is formatting only.

```csv
symbol,date,open,high,low,close,volume
TCS,2024-01-01,100,102,99,101,100000
TCS,2024-01-02,101,104,100,103,110000
```

At least 170 shared sessions and preferably several years are required. Import an initial file from the CLI with a quoted path:

```text
import "D:\MarketData\equity-history.csv"
signals
backtest
run 60
status
```

The CSV account is independent of the demo account. The replay advances only through dates shared by the current watchlist. Subsequent runs resume the saved cursor. If you have time-aligned news or other event sentiment that you are entitled to use for model training, place `data/csv_context.csv` alongside the history:

```csv
symbol,date,sentiment
TCS,2024-01-01,0.4
TCS,2024-01-02,-0.2
```

Sentiment values range from -1 to 1 and must have been available before that date's market close, with any later events assigned to the next eligible close. Missing sentiment is neutral. The optional `data/feed_context.csv` uses the same schema. Corporate actions and unavailable historical sessions need to be reconciled with the source before use.

### NSE Bhavcopy files

You can also import extracted local cash-market UDiFF or legacy Bhavcopy CSV files directly. NSE identifies daily OHLC and Bhavcopy archives in its [research data catalogue](https://nsearchives.nseindia.com/web/sites/default/files/inline-files/Data%20list%20under%20NSE%20Data%20Sharing%20Policy%20for%20Research%20and%20Analysis_20250728.pdf). Obtain files with the applicable permission, extract the CSVs into one folder, and select the tickers before importing. The importer accepts EQ series entries, maps the official exchange column names and validates OHLCV, dates and duplicates.

```text
watchlist TCS INFY RELIANCE
capital 250000
import-nse "D:\MarketData\Bhavcopy" "D:\MarketData\adjustments.csv"
backtest
run 30
performance
```

The optional adjustments file specifies backward price and volume adjustment factors as of a corporate-action ex-date. The following example represents a hypothetical two-for-one split. Confirm real factors with the dataset provider. Do not combine pre-adjusted data with additional factors for the same event.

```csv
symbol,date,price_factor,volume_factor
TCS,2024-06-21,0.5,2
```

When no adjustment file is supplied, the import retains raw exchange prices. Reconcile corporate actions before interpreting model results; the simulation's price-discontinuity check alone cannot detect every action. The normalized history is stored in `data/history.csv` and used by the same native replay engine.

## External market-data paper mode

An authorized feed adapter can supply daily candles and fresh executable-price snapshots using the file interface below. Only use data with permission for this purpose. NSE's public MCP is restricted to informational use, and [Kite Connect's terms](https://kite.trade/terms/) specifically restrict using its live data for mock trading. A live-paper data subscription or source with the necessary entitlements must be arranged separately.

For Indian equity data, the official [NSE Data & Analytics subscription page](https://betanseapi.nseindia.com/static/market-data/eod-historical-data-subscription) identifies its historical data products and data-sales contact. Its [research data initiative](https://www.nseindia.com/static/research/research-initiatives) also describes academic, non-commercial access and approved projects. The applicable data agreement should cover the model training, local retention and simulated execution you intend to perform. Live research through MCP is already available from the `market`, `research` and `nse` commands while this feed is being arranged.

If your entitled source exposes a normalized HTTPS endpoint, the built-in adapter can ingest it automatically. Set these environment variables in CMD before launching `lfhft.cmd`:

```bat
set LFHFT_FEED_URL=https://example.invalid/market-snapshot
set LFHFT_FEED_TOKEN=YOUR_ACCESS_TOKEN
lfhft.cmd
```

The optional token is sent only as an Authorization bearer header. The adapter adds a `symbols` query parameter with the comma-separated watchlist. Expected response structure (example values only; the real response must include the full history and fresh timestamps):

```json
{
  "session": "2026-12-24",
  "previousSession": "2026-12-23",
  "snapshotEpoch": 1798084800,
  "bars": [
    { "symbol": "TCS", "date": "2026-12-23", "open": 99, "high": 102, "low": 98, "close": 100, "volume": 100000 }
  ],
  "quotes": [
    { "symbol": "TCS", "bid": 100, "ask": 100.05, "mark": 100.02, "epoch": 1798084800, "bidSize": 1000, "askSize": 1200 }
  ]
}
```

Leave `LFHFT_FEED_URL` unset to use a separate local feed writer and the file interface directly.

The terminal reads `data/feed_bars.csv`, in the same OHLCV format as replay, and `data/feed_quotes.csv`, which uses whitespace-separated fields. The first row is `session_date last_completed_session snapshot_epoch_seconds`. Subsequent rows are `symbol best_bid best_ask last_price quote_epoch_seconds bid_size ask_size`. Both timestamps are Unix seconds. The feed writer must publish completed snapshots atomically (write to a temporary file and rename). The feed must update both the date and the historical bars before the first quote of a new trading session. Example layout (illustrative values):

```text
2026-12-24 2026-12-23 1798084800
TCS 100.00 100.05 100.02 1798084800 1000 1200
```

```text
mode feed
watchlist TCS
refresh
auto
```

`refresh` performs one read and potential daily rebalance. `auto` polls every 60 seconds and keeps waiting through missing or stale data; stop it with Ctrl+C. The program checks source timestamps, session times (09:15–15:30 IST on ordinary weekdays), price depth and snapshot monotonicity. It performs at most one model rebalance per session, with additional risk exits on fresh snapshots when the drawdown halt triggers. A 25% overnight mark discontinuity forces a feed/corporate-action check. Holidays and exceptional trading windows must be handled by the external feed provider. The simulated matching models best bid/ask quantities and slippage; it does not model order queues or all Indian exchange levies. The application has no broker order-placement paths.

## Verification

```bat
test.cmd
```

The native test checks paper fills, chronology, persisted accounting and the feed's freshness and repeated-session controls using synthetic data. The Node test checks MCP initialization, session headers, discovery, streaming JSON-RPC responses and failure detection. Both official NSE endpoints were independently queried during implementation. The external market-data execution path needs a user's entitled live feed for end-to-end market validation.
