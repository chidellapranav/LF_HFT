# LF/HFT India

Local CMD equity research and quantitative paper-trading terminal for Indian cash equities. C++20 implements the market simulator, statistical model, position sizing, risk checks, accounting and order journal. A Node.js 20 adapter handles HTTPS, official NSE MCP negotiation and news research.

## ML investment wizard (start here)

```bat
build.cmd
lfhft.cmd wizard
```

Enter the NSE symbol or company name and the holding period. Examples:

```bat
lfhft.cmd wizard TCS 1m
lfhft.cmd wizard "Tata Consultancy Services" 5y
```

The wizard uses cash-equity ownership, estimated round-trip execution costs and an aggressive risk policy. It refreshes official company/market research and macroeconomic series, fits a horizon-specific model against local permitted training data, validates it chronologically and runs 10,000 Monte Carlo paths for each of seven conditional factor scenarios. A single timestamped report includes a WAIT, PASS or CONSIDER ENTRY assessment for paper trading, expected value, median, 5th/95th percentile outcomes, sampled extremes, loss odds, downside review level and upside target levels. A price percentile is a conditional model output; the absolute worst potential equity outcome is loss of the entire investment.

The CMD dashboard puts the assessment, reference price, data quality, forecast range, downside/target levels, stress-test table and market context together. The complete technical, fundamental, macroeconomic and validation evidence is still written to the report path displayed at the bottom. Likewise, the paper portfolio and `ml-paper` scorecard display their key metrics before detailed records. The terminal uses ANSI color when Windows console support is enabled; redirected output and consoles without that support use plain text.

`build.cmd` configures the CMake project, shows Ninja's compilation progress and reuses unchanged compiled objects on subsequent builds. Close a running LF/HFT terminal before replacing its executable; if Windows prevents replacement, the newly linked executable is retained for the next build invocation.

### Mathematical model

At each completed trading close, the feature vector combines momentum, trend, volatility, volume, drawdown, cross-sectional market momentum, cyclical calendar terms, dated fundamental measures and macro factors. Examples include QoQ/YoY growth, margin, debt/equity, cash-flow margin, order-book growth and coverage, input costs, exporter exposure, capacity utilization and sector cycle. RBI/Fed rate levels and changes, metal/energy/gold prices, USD/INR and scheduled policy meetings provide the external factors. Interactions include debt × rate changes, raw-material share × oil changes, and export share × FX changes.

The supervised target is `log(close at horizon / next-session open)`. Ridge regression learns standardized factor weights; boosted regression stumps capture non-linear effects. Inner chronological validation chooses regularization, ensemble blend and either the full eligible training history or its most recent half to adapt to regime changes. Outer walk-forward folds purge training labels overlapping the test period, benchmark predictions against the historical mean and produce residuals and observed adverse excursions for simulation. Non-overlapping held-out predictions that clear estimated round-trip costs are evaluated for realized net profitability. Only sufficiently covered, varying features are learned. Missing observations use the training feature center internally and are reported as data gaps. A fixed-horizon technical classifier trained on net returns supplies an additional reference score.

The Monte Carlo engine resamples held-out volatility-scaled residuals and adverse excursions under baseline, business upside, business deterioration, rate tightening, raw-material squeeze, risk-off/weak rupee and high-uncertainty scenarios. It uses a volatility floor from the current 20/60-session volatility and median held-out volatility, and preserves the original volatility scale of sampled residuals when it is larger. The risk-off scenario adds a 10% adverse price gap after entry and cannot increase the underlying predicted drift. A confirmed declining regime caps the expected log return at the mean of observed 20/60-session daily market trends, integrated with a 63-session exponential decay. The cap is a conservative continuation assumption, reported separately, and applies to all cases other than the explicit business-upside hypothesis. Long horizons without enough mature outcomes use a 21-session projection with decaying expected return. A projection cannot qualify for a paper-entry signal. Longer holding periods also expose valuation and regime uncertainty, and one year of history cannot validate a five-year prediction.

The default aggressive gates require a fresh price history, current official financial coverage, learned fundamental and macro factors, at least 70% current learned-feature coverage, at least 20 held-out ticker observations and three non-overlapping test windows, at least 2% error improvement over baseline and at least 50% directional accuracy. At least three independent held-out cost-clearing signals must also have positive average realized net return, at least 52% positive outcomes, and a one-sided 90% Wilson lower win-frequency bound of at least 50%. A market or macro feature deviation greater than 3.5 fitted standard deviations triggers WAIT. Confirmed declining or abruptly deteriorating market trends block new long-only entries. Holdings beyond two months also require a recent 21-session cost-aware technical classifier score of at least 50%, using up to 260 completed sessions. A qualifying paper-entry assessment requires positive mean and median modeled returns, at least 52% profitable paths, and the baseline 5th-percentile return, baseline worst-tail mean and risk-off worst-tail mean no worse than -30% for up to two months or -50% for longer periods. These are explicit research rules. Walk-forward evidence and simulated probabilities can still be wrong. No real broker orders are placed.

### Prepare the training data once

The official NSE MCP is used for informational research; its published usage statement excludes model training. The wizard learns actual equity weights from a locally authorized, corporate-action-adjusted daily dataset. Obtain historical OHLCV for a diverse universe including the desired scrip, then import a normalized CSV:

```bat
lfhft.cmd ml-data "D:\Downloads\authorized-equity-history.csv"
```

Header: `symbol,date,open,high,low,close,volume`. Dates use `YYYY-MM-DD`, prices INR and volume shares. Use consistent adjusted OHLC and treatment of corporate actions, and include delisted securities when available to reduce survivorship bias. Imports copy unique observations to `data/ml_history.csv`; repeating one year does not add information and duplicate symbol/date rows are rejected. Update the file periodically with new genuine observations. A year is an initial short-horizon dataset; multiple market regimes and considerably more data are needed for longer-horizon validation.

To supply fundamentals with actual information-availability dates, either use `lfhft.cmd ml-factors "D:\Downloads\company-factors.csv"` or derive quarterly features from local authorized XBRL filings:

```bat
node src/bridge.mjs ml-filings "D:\Downloads\filings-manifest.json"
```

The JSON manifest is an array of entries such as `{"symbol":"TCS","available_date":"2026-10-15","file":"tcs-quarter.xml"}` (example only; use the actual date when information was first usable by the model, including publication timing). The file paths are relative to the manifest. Use one consistent reporting scope per issuer. Optional `factors` objects may supply independently verified `orderbook_qoq`, `orderbook_to_revenue`, `raw_material_cost_qoq`, `raw_material_share`, `export_share`, `capacity_utilization`, or `sector_cycle`. The adapter derives comparable revenue/profit growth, margins, leverage and materials metrics from fields actually reported in the filings. Both imports write `data/ml_factors.csv`.

The factor CSV header is `symbol,available_date,factor,value`. Use decimal ratios (0.12 for 12%) for growth, margins, shares and utilization. Debt/equity and order-book/revenue are multiples. Supported company fields are `revenue_qoq`, `profit_qoq`, `revenue_yoy`, `profit_yoy`, `net_margin`, `debt_equity`, `cashflow_margin`, and the optional fields above. Supply true release dates, including revisions as later observations. Company-specific variables that are unavailable are omitted. A complete history of disclosures is needed to learn their impact across periods and stocks.

The external factor cache refreshes automatically once daily, or run `lfhft.cmd macro-refresh`. Public sources are [BIS policy rates](https://data.bis.org/topics/CBPOL), [World Bank Pink Sheet commodity prices](https://www.worldbank.org/en/research/commodity-markets), and the Federal Reserve H.10 [USD/INR series via FRED](https://fred.stlouisfed.org/series/DEXINUS). Daily values receive a seven-day release lag, commodity months a 45-day lag from month start. These are conservative approximations using revised historical datasets. The bundled scheduled-meeting features use published RBI and Fed calendars through January/February 2027, with missing values outside their coverage. Failed refreshes retain dated cache files; old values age out of feature construction.

Without a permitted equity dataset and enough dated internal and external evidence, the wizard shows WAIT and, where NSE provides verified volatility and price, a neutral illustrative distribution. The tests use synthetic stocks to exercise model fitting, leakage prevention and the simulation; those weights cannot qualify for paper-entry assessment.

Once a model is fitted on authorized data and an official price is available, the wizard records the first prospective forecast for each scrip/date/horizon. Refresh `ml-data` as new trading sessions complete and run `lfhft.cmd ml-paper` to compare the recorded median and range with realized net returns from the next session's open through the chosen holding period. It reports forecast error, interval coverage, hypothetical entry win rate and mean return. These paper outcomes are evaluated per security; the existing paper portfolio engine continues to track positions and capital separately.

## Guided stock analysis (manual assumptions)

Open CMD in `D:\LF_HFT` and run:

```bat
lfhft.cmd analyze
```

The wizard asks for the NSE ticker or company name, investment duration, holding period and investment amount. It uses an official NSE securities list to resolve company names and presents matching tickers if the input is ambiguous. SHORT means a buy-and-hold horizon of one week to two months. LONG means a horizon over two months and up to five years, with five years as the default. Both refer to investment duration.

The wizard retrieves official NSE delayed price observations, completed daily history, market-relative performance, corporate actions and recent disclosures. It then runs seven reproducible Monte Carlo cases with 10,000 price paths each by default:

- Base assumptions, lower annual growth and higher annual growth.
- 50% higher volatility, rare large daily shocks and a day-one 10% gap down.
- Higher estimated trading costs.

The interactive customization step lets you change reference price, annual expected price growth, volatility, cash dividend yield, per-side costs, a stop-loss threshold, a profit target and path count. The report shows whole-share sizing, the probability of a loss within each model, P/L percentiles, the average of the worst 5% of cases, path drawdowns and stop/target frequencies. It explains source dates, assumptions and missing information. Results are saved to `data/reports/` as timestamped text reports.

Run the same workflow in one command if preferred:

```bat
lfhft.cmd analyze TCS SHORT 1m 100000
lfhft.cmd analyze "Tata Consultancy Services" LONG 5y 250000
lfhft.cmd analyze INFY SHORT 2m 50000 vol=35 drift=5 stop=8 target=15 paths=20000
```

Periods accept `d`, `w`, `m` and `y` and use 5 trading sessions per week, 21 per month and 252 per year. Optional parameters are `price` (INR), `vol`, `drift`, `dividend`, `stop` and `target` (percentage values), `cost` (basis points per side), `paths` (100–50,000) and `seed`. Zero stop/target means disabled. The default annual expected price growth is neutral (0%) and dividends are zero until specified. When the NSE historical-volatility reference is available and corporate actions have been checked, it is used as a clearly stated scenario input. A missing reference is shown as an illustrative assumption, and missing or stale prices require a user-entered price. Daily simulated exit checks do not guarantee fills at stop or target levels.

### Technical evidence and corporate actions

The report includes reported price returns, 52-week range, volume compared with the 20-day average, 200-session moving average, historical volatility, benchmark return and beta; it computes descriptive SMA-20/50, RSI-14 and ATR-14 from completed daily candles after validating the date and OHLC fields. A relevant split, bonus or demerger suppresses affected raw-candle calculations or volatility defaults. Source timestamps are shown separately for the delayed last-traded price and the official daily close; the completed close is used if both are available for the same day.

### Company fundamentals and public filings

The default uses the freely accessible [NSE corporate disclosure RSS feeds](https://www.nseindia.in/static/rss-feed) and [official company filing pages](https://www.nseindia.in/companies-listing/corporate-integrated-filing). When a recent matching financial XBRL is available, the application reads the original filing, verifies the NSE issuer and reporting period, rejects dimensional or ambiguous contexts and checks the reported INR units before computing financial metrics. It reports sales, profit, basic EPS, operating cash flow, balance-sheet items, leverage, current ratio and comparable prior-year growth where those facts exist. Verified public filings are retained locally with source links, so future analyses can reuse them after the RSS window changes. Stale periods, attribution discrepancies, missing metrics and scope are marked explicitly. Up to five verified annual filings with the same reporting scope are compared in the annual trend table. Full-year positive EPS may support an illustrative earnings-growth / valuation-multiple sensitivity table for LONG holdings, provided the filing is recent and internally consistent. Quarterly or half-year earnings are never automatically annualized.

RSS feeds contain only recent disclosures and may not contain the latest financial statement for every ticker. If the wizard cannot find a sufficiently recent statement, it offers an optional import prompt. To add one:

1. Open the [official NSE Integrated Filing – Financials page](https://www.nseindia.in/companies-listing/corporate-integrated-filing) and search your company.
2. Copy the latest relevant official XBRL link or download the XML file. Prefer consolidated financial statements where available.
3. Paste the link or XML path into the wizard, or use the separate filing command:

```bat
lfhft.cmd filing TCS "D:\Downloads\company-financials.xml"
lfhft.cmd analyze TCS LONG 5y 250000
```

The `filing` command also accepts a direct official NSE XBRL URL. It verifies the document before storing a local copy in `data/filings/`. The financial reader uses Windows PowerShell's XML parser with external entity resolution disabled. It never fabricates a missing financial fact from an unrelated issuer or news headline.

### Reading the model

These are conditional, hypothetical scenarios, based on user-specified parameters and mathematical return distributions. Heavy-tailed shock and gap cases explore risk outside the Gaussian baseline. A probability in the report measures simulated paths under the stated assumptions; the range does not establish a reliable probability of future market performance. Public NSE MCP data is used for descriptive research and scenario reference inputs, with no model training or actual order placement from that service. See the [official NSE MCP usage statement](https://www.nseindia.in/nse-mcp). The separate paper engine continues to use synthetic or user-authorized historical data for training and execution.

## Start in Windows CMD

```bat
cd /d D:\LF_HFT
build.cmd
lfhft.cmd
```

### Build prerequisites

- GCC (`g++` with C++20 support, such as MSYS2 UCRT64) on `PATH`.
- [CMake](https://cmake.org/download/) 3.21 or newer and [Ninja](https://github.com/ninja-build/ninja/releases) on `PATH`. Portable Windows releases can also be extracted under `build/tools/`, with CMake in its release-named `cmake-*-windows-*` directory and `ninja.exe` in `build/tools/ninja/`. The build wrapper discovers these automatically.
- Node.js 20 or newer for online research and the full test suite. There are no npm dependencies.

`lfhft.cmd` builds automatically if the executable is missing. CMake generates the incremental build in `build/cmake/`, and `build.cmd` publishes the compiled executable to `build/lfhft.exe` for the launcher and CI packaging.

With the build tools on `PATH`, developers can also use the shared `windows-gcc` CMake preset directly from CMD or a CMake-aware IDE.

```bat
cmake --preset windows-gcc
cmake --build --preset windows-gcc --parallel 2
ctest --preset windows-gcc
build\cmake\bin\lfhft.exe wizard
```

Run these commands from the repository root. Use `build.cmd` to update the executable used by `lfhft.cmd` after a direct CMake build. Set `CMAKE_BUILD_PARALLEL_LEVEL` before running the wrapper to adjust the number of concurrent compiler jobs.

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

CTest runs the native test and the Node research suites. The native test checks paper fills, chronology, persisted accounting and the feed's freshness and repeated-session controls using synthetic data. Assertions remain enabled in Release builds, and native test files are written under `build/cmake/test-run/`. The Node tests check MCP initialization, session headers, discovery, streaming JSON-RPC responses, analysis and failure detection. Both official NSE endpoints were independently queried during implementation. The external market-data execution path needs a user's entitled live feed for end-to-end market validation.

Development takes place on `main`. The workflow files live on `feat/ci-cd-pipeline`, which can be updated from `main` to test the latest application code. Its CI workflow builds and tests on Windows, stages and smoke-tests the release bundle, and its quant validation uses `MC_PATHS=10000`. GitHub requires the workflow on the default branch for scheduled and manually dispatched runs, so the nightly schedule is inactive with this branch-only layout. Tagged builds from the workflow branch can publish the tested release bundle.
