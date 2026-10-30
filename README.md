# LOBEX

LOBEX is a C++20 discrete-event, agent-based limit-order-book simulator for controlled market-microstructure experiments. This repository contains the reusable simulator core and its tests; study-specific configurations, experiment runners, results, and deployment files are intentionally excluded.

## Capabilities

- Deterministic event scheduling with configurable computation and network latency
- Continuous double-auction and frequent batch-auction matching
- Typed messages for orders, executions, market data, routing, and subscriptions
- Direct venue feeds and consolidated SIP/NBBO market data
- Independent or correlated multi-asset fundamental-value oracles
- Trading agents including zero intelligence, HBL, ZIP, value, noise, market maker, momentum, order-book imbalance, spoofing, and latency arbitrage
- Simulation recording, session journals, diagnostics, and replay

## Build and test

Requirements: CMake 3.24 or newer and a C++20 compiler.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The build creates the static library target `lobex_core`. To use it from another CMake project:

```cmake
add_subdirectory(path/to/lobex)
target_link_libraries(my_application PRIVATE lobex_core)
```

Public headers are under `include/lobex`. The convenience headers `lobex/agents.hpp` and `lobex/oracles.hpp` expose the trading-agent and oracle interfaces.

## Repository layout

- `CMakeLists.txt` — defines the `lobex_core` static library, the CTest targets, and the optional HBL microbenchmark.
- `include/lobex/` — public C++ API:
  - `core/` — shared identifiers and value types for orders, trades, symbols, prices, and fundamental models.
  - `messages/` — typed order, execution, and market-data payloads exchanged by agents.
  - `kernel/` — the event orchestrator, latency models, metrics, recording, journaling, and replay interfaces.
  - `agents/exchange/` — exchange composition, CDA and FBA matching engines, books, venue access, routing, history, and market-data publication.
  - `agents/sip/` — consolidated quote and NBBO processing.
  - `agents/trading/` — the common trading-agent state, local market-data book, wake models, and order lifecycle.
  - `agents/trading/strategies/` — the implemented trader behaviours.
  - `agents/trading/valuation/` — fundamental estimation, private values, and marginal agent valuation.
  - `oracle/` — constant, stochastic, symbol-dispatching, and correlated Ornstein--Uhlenbeck fundamental sources.
  - `agents.hpp` and `oracles.hpp` — convenience entry headers for common agent and oracle APIs.
- `src/` — implementations corresponding to the public `agents`, `kernel`, and `oracle` headers. Internal helpers that are not part of the public API remain here.
- `tests/` — C++ mechanism tests registered with CTest and organized into exchange, kernel, oracle, trading-strategy, and valuation groups. `tests/python/` separately tests the batch helper.
- `python/lobex_batch.py` — optional standard-library helper for running independent simulation jobs in separate processes.
