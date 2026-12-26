# 50 model-approved trade diagnostics

The active workflow is [.github/workflows/stress-sim.yml](../../.github/workflows/stress-sim.yml). It builds the current `main` model and searches synthetic bullish and bearish opportunities until exactly 50 approved long-only trades have completed. It never executes WAIT or PASS opportunities. The previous eight-regime stress executable remains available for local research via the commands below; it is no longer the automated stress workflow.

The pseudo-random plan uses seed `2026122601` by default, with a unique generated market seed for each pair of candidate opportunities. A pair uses the same symbol, signal date and holding period in the two environments. The generator alternates bullish and bearish opportunities and shuffles balanced blocks of 5, 21, 42 and 126 trading sessions. Because the model controls entry, the 50 completed trades can be distributed unevenly between environments or holding periods. Entries execute hypothetically at the next open, exits at the horizon close and the estimated fee/slippage is 20 basis points per side. Each trade represents one share and independent synthetic market data. Random selection never considers future returns. Rejected opportunities have no simulated entry, exit or realized return.

The test fails if 8 or more of the 50 approved trades lose money after costs, if the approved trade target is incomplete, or if a model integrity error occurs. The 15% ceiling permits seven losses of 50 trades (14%); eight is 16%. The job searches up to 4,000 opportunities or 30 minutes, leaving time for reporting before the 40-minute runner timeout. It stops immediately when the 50th approved trade completes. If the model cannot approve 50 trades in the allotted search budget, the test fails for insufficient evidence. The executable also accepts an explicit alternative trade target, such as 100. Per-environment and holding-period loss rates are reported separately and do not replace the overall gate.

Run locally from the repository root:

```bat
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -I src ci/stress/trade_diagnostics.cpp src/quant.cpp src/factor_model.cpp -o build/trade_diagnostics.exe
build\trade_diagnostics.exe build\trade-diagnostics-50 local 2026122601 10000 50 4000 30
```

The command returns 0 when the gate passes and 1 when the benchmark or a completeness/integrity check fails. The workflow publishes all generated artifacts on failure as well as success:

- `trade_diagnostics.csv`: exactly 50 completed, model-approved trades on a complete default run, including seed, symbol, holding period, prices, fees, net return, excursions, wizard decision, estimated percentiles, profit probability, validation and regime diagnostics.
- `opportunity_diagnostics.csv`: every considered opportunity, including WAIT, PASS and approved entries, with decision reasons and a linked trade ID for approved entries. Rejected opportunities contain no realized return.
- `scenario_summary.csv`: environment and horizon-level KPIs, including considered and rejected counts, approval rate, loss counts and rates, mean/median returns, profit factor, forecast calibration, approved trades and decision latency.
- `performance_diagnostics.md`: readable benchmark results and diagnostic tables.

CSV fields suffixed `_pct` use percentage values (15 represents 15%). Blank fields mean unavailable. The workflow runs on a push to the pipeline branch; GitHub requires workflow files on the default branch for manual dispatch from the UI.

## Previous rigorous stress simulation (local research)

The previous feature-branch workflow pinned the latest `main` commit before testing. The isolated `stress.cpp` harness remains available locally and compiles against the development factor model and technical classifier. No stress-test files are needed on `main`.

Eight parallel market regimes cover normal trends, bullish and bearish markets, sideways markets, repeated sudden gaps, high volatility, rate and commodity shocks, and illiquidity with higher costs. Every regime runs eight previous deterministic seeds and two newly unseen seeds, four fixed holding periods (5, 21, 42 and 126 trading sessions), and 60 chronological decision windows per seed and horizon. The 126-session fixture has 2,300 distinct generated sessions and starts its evaluation after 1,500 sessions to provide more mature long-horizon labels. The original fixture histories and seed sequences are preserved. The wizard evaluates seven Monte Carlo scenarios with 10,000 paths each. All price and fundamental observations in this suite are generated fixtures. The wizard's actual-data argument is enabled only in the isolated test to exercise the decision gate. A separate test verifies that synthetic input with the production safety flag cannot produce an entry, changing future prices and future factors leaves decisions unchanged, the insufficient-data five-year projection cannot qualify for entry, and a confirmed declining market blocks entries.

Only actual BUY or CONSIDER ENTRY decisions in the fixture generate hypothetical trades. WAIT, PASS, HOLD and SELL do not create a trade. The technical baseline now trains on the same fixed-horizon after-cost outcome as the benchmark; the original daily signal's forced multiweek hold was a mismatched prediction target. Each trade enters at the next open and closes at the selected horizon close. The net return includes costs on both sides (20 basis points normally, 40 in the volatile scenario and 100 in the illiquidity scenario). The same symbol cannot have overlapping trades within a model, seed and holding-period group. The completed trades are grouped by model, horizon and regime in chronological evaluation order within each seed. Reports show the original and fresh seed cohorts separately as well as the unchanged ten-trade benchmark.

Each consecutive complete block of ten trades must have an arithmetic average net return of at least 8%. Every loss flags the trade and the suite as failed. A group with no complete batch fails for insufficient evidence, and loss trades in partial batches still fail the group. No test adds trades to reach the minimum or tunes the model against the held-out outcomes. These demanding thresholds may fail frequently; those failures measure the requested benchmark on the fixture and are retained for diagnosis.

The previous matrix had a 40-minute timeout per case, and the local simulation still checks a 30-minute cooperative execution budget between decisions. Runtime depends on the workload. It reports progress and checkpoints `stress-results.md` and `failed-trades.md` after each decision window. A missing report, interrupted simulation, failed risk check, losing trade, or benchmark failure makes the local harness exit nonzero. Tests do not establish live-market efficiency and cannot replace out-of-sample validation on authorized actual NSE data.

Local smoke test from the repository root (run on the pipeline branch):

```bat
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -I src ci/stress/stress.cpp src/quant.cpp src/factor_model.cpp -o build/stress.exe
build\stress.exe normal build\stress-smoke local 2 1 100 5
```

The small smoke test intentionally has fewer than ten trades and should return exit code 1 with readable Markdown reports. For a complete local run, use `60 10 10000 30` as the final four arguments. Reports include mean decision latency, held-out accuracy, skill over baseline, independent cost-clearing signal outcomes, market regime controls, and the original, extension and newly unseen seed cohorts. Every direct wizard forecast is evaluated after its horizon matures to measure P05 breaches, interval coverage, profit-probability calibration and Brier score, including WAIT and PASS decisions. These diagnostics do not count as trades. Actual completed trades retain the previous local harness's 8% benchmark and losing-trade failure criteria. Each failed wizard trade includes its predicted probability, median, P05, independent win-frequency lower bound, regime deviation and risk-off tail.

## Initial run findings

[Run 51953932229](https://github.com/chidellapranav/LF_HFT/actions/runs/51953932229) completed all eight regimes and uploaded all reports. Every integrity check passed. The wizard recorded 227 losses in 532 hypothetical trades and the original daily signal recorded 763 losses in 1,427 fixed-horizon trades. These misses triggered the development model's adaptive lookback and independent cost-adjusted evidence gate. This revision retains the 8% and no-loss benchmark, adds two unseen seeds, corrects the technical baseline horizon, and extends the long-horizon fixture. Short-horizon wizard outcomes on the original seeds remain comparable; the technical and long-horizon baselines use revised methods.

[Run 51956206531](https://github.com/chidellapranav/LF_HFT/actions/runs/51956206531) again passed integrity checks but missed the return benchmark. For the matched original short-horizon cohort, mean net return rose from 1.22% to 2.23% and the loss frequency declined from 42.67% to 35.69%. The 126-session bear and crash groups still averaged -16.85% and -22.65%, despite mean predicted medians of +10.80% and +10.06%. This revision targets that overconfidence with recent market/breadth signals, a historical volatility floor, risk-off gap and tail checks, a confidence bound on independent winning outcomes, and recent short-horizon confirmation for long entries. Two new seeds are evaluated separately to check generalization.
