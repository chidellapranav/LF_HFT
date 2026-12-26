# Rigorous stress simulation

The feature-branch workflow pins the latest `main` commit before testing. It compiles the development branch's factor model and legacy quant model with this isolated harness. No stress-test files are needed on `main`.

Eight parallel market regimes cover normal trends, bullish and bearish markets, sideways markets, repeated sudden gaps, high volatility, rate and commodity shocks, and illiquidity with higher costs. Every regime runs six deterministic seeds, four fixed holding periods (5, 21, 42 and 126 trading sessions), and 60 chronological decision windows per seed and horizon. The wizard evaluates seven Monte Carlo scenarios with 10,000 paths each. All price and fundamental observations in this suite are generated fixtures. The wizard's actual-data argument is enabled only in the isolated test to exercise the decision gate. A separate test verifies that synthetic input with the production safety flag cannot produce an entry, changing future prices and future factors leaves decisions unchanged, and the insufficient-data five-year projection cannot qualify for entry.

Only actual BUY or CONSIDER ENTRY decisions in the fixture generate hypothetical trades. WAIT, PASS, HOLD and SELL do not create a trade. Each trade enters at the next open and closes at the selected horizon close. The net return includes costs on both sides (20 basis points normally, 40 in the volatile scenario and 100 in the illiquidity scenario). The same symbol cannot have overlapping trades within a model, seed and holding-period group. The completed trades are grouped by model, horizon and regime in chronological evaluation order within each seed.

Each consecutive complete block of ten trades must have an arithmetic average net return of at least 8%. Every loss flags the trade and the suite as failed. A group with no complete batch fails for insufficient evidence, and loss trades in partial batches still fail the group. No test adds trades to reach the minimum or tunes the model against the held-out outcomes. These demanding thresholds may fail frequently; those failures measure the requested benchmark on the fixture and are retained for diagnosis.

The runner has a 40-minute timeout for each scenario matrix job, and the simulation checks a 30-minute cooperative execution budget between decisions. Runtime depends on the runner and workload. It reports progress and checkpoints Markdown after each decision window. The workflow uploads `stress-results.md` and `failed-trades.md` for every scenario even when a benchmark fails, then consolidates them in the `StressSim-<run_id>` artifact. A missing report, interrupted simulation, failed risk check, losing trade, or benchmark failure makes the workflow fail. Tests do not claim live-market efficiency and cannot replace out-of-sample validation on authorized actual NSE data.

Local smoke test from the repository root (run on the pipeline branch):

```bat
g++ -std=c++20 -O2 -Wall -Wextra -Wpedantic -I src ci/stress/stress.cpp src/quant.cpp src/factor_model.cpp -o build/stress.exe
build\stress.exe normal build\stress-smoke local 2 1 100 5
```

The small smoke test intentionally has fewer than ten trades and should return exit code 1 with readable Markdown reports. For a complete local run, use `60 6 10000 30` as the final four arguments. Reports include mean decision latency, held-out accuracy and skill over baseline. The workflow runs on pushes to this branch because nightly scheduling and manual dispatch require a workflow on the default branch.
