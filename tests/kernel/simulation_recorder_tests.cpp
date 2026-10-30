#include "lobex/agents/exchange/exchange.hpp"
#include "lobex/kernel/simulation_recorder.hpp"
#include "lobex/kernel/market_orchestrator.hpp"
#include "lobex/kernel/online_metrics_collector.hpp"
#include "lobex/kernel/session_replayer.hpp"
#include "lobex/oracle/constant_oracle.hpp"
#include "lobex/oracle/stochastic_fundamental_oracle.hpp"
#include "lobex/agents/trading/trading_agent.hpp"
#include "lobex/kernel/event_fields.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <chrono>
#include <sstream>
#include <algorithm>

namespace {

using namespace lobex;

class RecordingTrader final : public TradingAgent {
public:
    RecordingTrader() : TradingAgent(1, "recording-trader", "probe") {}
    using BaseAgent::rng;
    void onSimulationStarting(Timestamp time) override
    {
        TradingAgent::onSimulationStarting(time);
        scheduleWake(time + 1);
    }
    void wake(Timestamp time) override
    {
        const auto value = observeFundamentalValue("XYZ", time);
        placeLimitOrder("A", "XYZ", Side::Buy, 1, value + 20, TimeInForce::ImmediateOrCancel);
        if (time + 7 < orchestrator().stopTime()) scheduleWake(time + 7);
    }
};

class RecordingProbe final : public SimulationDataSink {
public:
    void record(const SimulationRecord& record) override
    {
        if (const auto* fundamental = std::get_if<FundamentalRecord>(&record.payload)) fundamentals.push_back(*fundamental);
        if (const auto* value = std::get_if<ValuationRecord>(&record.payload)) valuations.push_back(*value);
        if (const auto* state = std::get_if<TraderStateRecord>(&record.payload); state && state->reason == "final") {
            finalState = *state;
        }
        if (const auto* event = std::get_if<OrderEvent>(&record.payload)) {
            std::ostringstream out;
            out << eventName(*event) << ',' << eventTimestamp(*event) << ',' << eventOrderId(*event) << ','
                << eventAgentId(*event) << ',' << eventQuantity(*event) << ',' << eventPrice(*event);
            events.push_back(out.str());
        }
        if (const auto* trade = std::get_if<TradeRecord>(&record.payload)) {
            const auto& t = trade->trade;
            std::ostringstream out;
            out << t.timestamp << ',' << t.tradeId << ',' << t.symbol << ',' << t.buyOrderId << ','
                << t.sellOrderId << ',' << t.quantity << ',' << t.price;
            trades.push_back(out.str());
        }
    }
    std::vector<FundamentalRecord> fundamentals;
    std::vector<ValuationRecord> valuations;
    std::vector<std::string> events;
    std::vector<std::string> trades;
    std::optional<TraderStateRecord> finalState;
};

class PnlTrader final : public TradingAgent {
public:
    explicit PnlTrader(Side side) : TradingAgent(1, "pnl-trader", "probe"), side_(side) {}
    void onSimulationStarting(Timestamp time) override
    {
        TradingAgent::onSimulationStarting(time);
        scheduleWake(time + 1);
    }
    void wake(Timestamp) override
    {
        placeLimitOrder("A", "XYZ", side_, 2, side_ == Side::Buy ? 200 : 50, TimeInForce::ImmediateOrCancel);
    }
private:
    Side side_;
};

void require(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(1);
    }
}

void oracle_reporting_is_passive_and_scoped()
{
    StochasticFundamentalOracle oracle("XYZ", {.initialPrice = 100, .meanPrice = 100,
        .reversionRate = 0.1, .shockVariance = 0.0});
    std::vector<FundamentalRecord> records;
    int owner{};
    oracle.attachRecording(&owner, [&](const auto& record) { records.push_back(record); });
    require(records.size() == 1 && records.front() == FundamentalRecord{"XYZ", 0, 100},
        "attaching recording must export initial state without advancing");
    (void)oracle.fundamentalValue("XYZ", 4);
    require(records.size() == 5 && records.back().timestamp == 4, "dense oracle must report each generated step");
    (void)oracle.fundamentalValue("XYZ", 4);
    (void)oracle.fundamentalValue("XYZ", 2);
    require(records.size() == 5 && oracle.latestFundamental("XYZ")->timestamp == 4,
        "repeated and historical reads must not duplicate or rewind generated-value reporting");
    int secondOwner{};
    bool rejected{};
    try { oracle.attachRecording(&secondOwner, [](const auto&) {}); }
    catch (const std::logic_error&) { rejected = true; }
    require(rejected, "a second live simulation must not overwrite the first oracle recording hook");
    oracle.detachRecording(&secondOwner);
    (void)oracle.fundamentalValue("XYZ", 5);
    require(records.size() == 6, "a different owner must not detach an active hook");
    oracle.detachRecording(&owner);
    (void)oracle.fundamentalValue("XYZ", 6);
    require(records.size() == 6, "detached callbacks must not be invoked");
}

void recording_does_not_change_simulation()
{
    const auto root = std::filesystem::current_path() / ("passive_recording_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(std::filesystem::create_directory(root), "test must own a fresh output directory");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{root};
    for (const bool dense : {false, true}) {
        for (const auto intensity : {0.0, 0.1}) {
            if (dense && intensity != 0.0) continue;
            RecordingProbe baseline;
            std::vector<Cash> baselinePrivate;
            Price baselineFuture{};
            std::mt19937_64 baselineRng;
            for (unsigned mode = 0; mode != 3; ++mode) {
                std::shared_ptr<Oracle> oracle;
                if (dense) oracle = std::make_shared<StochasticFundamentalOracle>("XYZ", StochasticFundamentalOracleConfig{
                    .initialPrice = 100, .meanPrice = 100, .reversionRate = 0.1, .shockVariance = 4,
                    .observationVariance = 9, .seed = 91});
                else oracle = std::make_shared<OrnsteinUhlenbeckOracle>("XYZ", OrnsteinUhlenbeckProcessConfig{
                    .initialPrice = 100, .meanPrice = 100, .meanReversionRate = 0.1, .diffusionVolatility = 2,
                    .megashockArrivalRate = intensity, .megashockMean = 5, .megashockVariance = 4,
                    .observationVariance = 9, .seed = 91});
                const auto directory = root / ((dense ? "dense" : intensity == 0 ? "ou" : "shocks") + std::to_string(mode));
                RecordingProbe result;
                std::vector<Cash> privateValues;
                std::mt19937_64 rng;
                {
                    MarketSimulationConfig config;
                    config.kernel.stopTime = 40;
                    config.randomSeed = 123;
                    config.kernel.defaultNetworkLatency.fixedDelay = 1;
                    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
                    config.oracle = oracle;
                    config.recording = {.enabled = mode != 0, .outputDirectory = directory};
                    config.recording.fundamentalFrequency = mode == 2 ? 100 : 1;
                    config.recording.writeAgentLogs = mode != 2;
                    config.recording.writeValuations = mode != 2;
                    config.journal = {.enabled = mode == 1, .path = directory / "session.journal", .flushEveryRecords = 1};
                    MarketOrchestrator simulation(config);
                    auto sink = std::make_unique<RecordingProbe>();
                    auto* view = sink.get();
                    simulation.addDataSink(std::move(sink));
                    auto trader = std::make_unique<RecordingTrader>();
                    auto* agent = trader.get();
                    trader->setTradingMarkets({"A"});
                    auto valuation = std::make_unique<AgentValuation>();
                    valuation->setPrivateValueConfig({.enabled = true, .maxPosition = 10, .variance = 4});
                    valuation->setFundamentalEstimator("XYZ", std::make_unique<MeanRevertingFundamentalEstimator>(
                        *oracle->meanRevertingModel("XYZ")), FundamentalForecastPolicy::terminal());
                    trader->setValuation(std::move(valuation));
                    simulation.addAgent(std::move(trader));
                    simulation.schedule(0, [&] {
                        simulation.exchange("A").submit({.agentId = 2, .symbol = "XYZ", .side = Side::Sell,
                            .quantity = 100, .price = 80});
                        simulation.exchange("A").dispatchPendingEvents();
                    });
                    simulation.run();
                    result = *view;
                    privateValues = agent->valuation()->privateValues();
                    rng = agent->rng();
                    require(result.finalState && !result.finalState->fundamentalMark && !result.finalState->fundamentalPnl &&
                        result.finalState->marketMark && result.finalState->pnl.markPrice == 80 && result.finalState->pnl.markedPnl == 0,
                        "terminal output must not fabricate a closing fundamental when the last query was earlier");
                    require(oracle->latestFundamental("XYZ")->timestamp == 36,
                        "recording must not add query endpoints at event, snapshot, or closing times");
                    if (mode == 1) {
                        SessionReplayer replay;
                        replay.replay(config.journal.path);
                        require(replay.trades("A", "XYZ").size() == result.trades.size(),
                            "new instrumentation records must preserve journal execution replay");
                    }
                }

                const auto future = *oracle->fundamentalValue("XYZ", 50);
                if (mode == 0) {
                    baseline = result; baselinePrivate = privateValues; baselineFuture = future; baselineRng = rng;
                } else {
                    require(result.events == baseline.events && result.trades == baseline.trades && !result.trades.empty(),
                        "recording must preserve order outcomes and executions");
                    require(result.fundamentals == baseline.fundamentals && result.valuations == baseline.valuations,
                        "recording must preserve fundamentals, observations, posterior estimates, and forecasts");
                    require(result.finalState->pnl.cash == baseline.finalState->pnl.cash &&
                        result.finalState->pnl.inventory == baseline.finalState->pnl.inventory &&
                        result.finalState->pnl.executionSurplus == baseline.finalState->pnl.executionSurplus &&
                        privateValues == baselinePrivate && future == baselineFuture && rng == baselineRng,
                        "recording must preserve balances, accounting, preferences, agent RNG, and subsequent fundamentals");
                }
            }
        }
    }
}

std::size_t lineCount(const std::filesystem::path& path)
{
    std::ifstream input(path);
    require(static_cast<bool>(input), "expected recorder output is missing: " + path.string());
    std::size_t result{};
    std::string line;
    while (std::getline(input, line)) {
        ++result;
    }
    return result;
}

std::string readAll(const std::filesystem::path& path)
{
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::vector<std::string> csvFields(const std::string& line)
{
    std::vector<std::string> fields;
    std::string field;
    bool quoted{};
    for (const auto character : line) {
        if (character == '"') quoted = !quoted;
        else if (character == ',' && !quoted) { fields.push_back(field); field.clear(); }
        else field += character;
    }
    fields.push_back(field);
    return fields;
}

void market_and_fundamental_marks_are_independent()
{
    const auto root = std::filesystem::current_path() / ("separate_pnl_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(std::filesystem::create_directory(root), "P&L test must own a fresh directory");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{root};
    for (const auto side : {Side::Buy, Side::Sell}) {
        for (const Timestamp latestQuery : {Timestamp{0}, Timestamp{10}, Timestamp{15}}) {
            const bool closingFundamental = latestQuery != 0;
            const auto directory = root / (std::string{side == Side::Buy ? "buy" : "sell"} +
                std::to_string(latestQuery));
            auto oracle = std::make_shared<ConstantOracle>("XYZ", 150, 0);
            MarketSimulationConfig config;
            config.kernel.stopTime = 10;
            config.kernel.defaultNetworkLatency.fixedDelay = 1;
            config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
            config.oracle = oracle;
            config.recording = {.enabled = true, .outputDirectory = directory};
            config.journal = {.enabled = true, .path = directory / "session.journal"};
            MarketOrchestrator simulation(config);
            auto probe = std::make_unique<RecordingProbe>();
            auto* records = probe.get();
            simulation.addDataSink(std::move(probe));
            auto trader = std::make_unique<PnlTrader>(side);
            auto* agent = trader.get();
            trader->setTradingMarkets({"A"});
            simulation.addAgent(std::move(trader));
            simulation.schedule(0, [&] {
                simulation.exchange("A").submit({.agentId = 2, .symbol = "XYZ",
                    .side = side == Side::Buy ? Side::Sell : Side::Buy, .quantity = 2, .price = 100});
                simulation.exchange("A").dispatchPendingEvents();
            });
            simulation.schedule(4, [&] {
                require(agent->marketMark("XYZ") && agent->marketMark("XYZ")->price == 100 &&
                    agent->marketMark("XYZ")->marketId == "A", "a received fill must supply the agent's market mark");
            });
            simulation.schedule(9, [&] {
                agent->onMarketData(MarketData{.marketId = "NBBO", .symbol = "XYZ", .timestamp = 9,
                    .hasLastTrade = true, .lastTradePrice = 110});
            });
            if (closingFundamental) simulation.schedule(10, [&] {
                (void)oracle->fundamentalValue("XYZ", 10);
                if (latestQuery > 10) (void)oracle->fundamentalValue("XYZ", latestQuery);
            });
            simulation.run();
            const Cash sign = side == Side::Buy ? 1 : -1;
            const auto& state = *records->finalState;
            require(state.marketMark && state.marketMark->price == 110 && state.marketMark->marketId == "NBBO" &&
                state.marketMark->observedTimestamp == 9 && state.pnl.inventory == sign * 2 &&
                state.pnl.markedPnl == sign * 20, "market P&L must use observed market prices, not the fundamental");
            require(static_cast<bool>(state.fundamentalMark) == closingFundamental &&
                static_cast<bool>(state.fundamentalPnl) == closingFundamental,
                "terminal fundamental metrics must require an explicitly generated closing value");
            if (closingFundamental) require(state.fundamentalMark->value == 150 &&
                state.fundamentalMark->timestamp == 10 && state.fundamentalPnl->markedPnl == sign * 100 &&
                state.fundamentalPnl->economicSurplus == sign * 100,
                "traders must independently calculate fundamental-marked P&L and welfare");
            require(oracle->latestFundamental("XYZ")->timestamp == latestQuery,
                "market marking, fills, snapshots, and terminal reporting must not advance the oracle");

            for (const auto& file : {directory / "agent_states.csv", directory / "agent_metrics.csv",
                directory / "agent_logs" / "agent_1.csv"}) {
                std::ifstream input(file);
                std::string line;
                require(static_cast<bool>(std::getline(input, line)), "P&L output must have a header");
                const auto header = csvFields(line);
                while (std::getline(input, line)) require(csvFields(line).size() == header.size(),
                    "separate-mark CSV rows must match header widths even when marks are missing");
            }
            std::ifstream metrics(directory / "agent_metrics.csv");
            std::string line;
            std::getline(metrics, line);
            const auto header = csvFields(line);
            require(static_cast<bool>(std::getline(metrics, line)), "terminal metrics must contain the trader");
            const auto row = csvFields(line);
            const auto field = [&](const std::string& name) {
                const auto found = std::find(header.begin(), header.end(), name);
                require(found != header.end(), "explicit P&L column must exist: " + name);
                return row[static_cast<std::size_t>(found - header.begin())];
            };
            require(field("market_marked_pnl") == std::to_string(sign * 20) && field("market_mark_price") == "110" &&
                field("market_mark_venue") == "NBBO" && field("has_market_mark") == "1",
                "recorder must serialize trader-supplied market P&L with its provenance");
            require(field("fundamental_marked_pnl") == (closingFundamental ? std::to_string(sign * 100) : "") &&
                field("fundamental_economic_surplus") == (closingFundamental ? std::to_string(sign * 100) : ""),
                "fundamental metrics must remain separate and nullable in recorded output");
            SessionReplayer replay;
            replay.replay(config.journal.path);
            require(replay.trades("A", "XYZ").size() == 1 && readAll(config.journal.path).find("\tSTA2\t") != std::string::npos,
                "journal must retain separate marks without breaking execution replay");
        }
    }
}

void terminal_profit_groups_are_independent_and_home_attributed()
{
    const auto root = std::filesystem::current_path() / ("profit_groups_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    require(std::filesystem::create_directory(root), "grouped-profit test must own a fresh directory");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{root};
    RecordingConfig config{
        .enabled = true, .outputDirectory = root / "on",
        .writeBookSnapshots = false, .writeAgentStates = false, .writeEvents = false,
        .writeTrades = false, .writeBatchAuctions = false, .writeBookMutations = false,
        .writeAgentLogs = false, .writeMessageTrace = false, .writeDiagnostics = false,
        .writeFundamentals = false, .writeTerminalAgentMetrics = false,
        .writeTerminalProfitGroups = true, .writePrivateValues = false, .writeValuations = false};
    SimulationRecorder recorder;
    recorder.initialize(config);
    const auto record = [&](TraderStateRecord state) {
        recorder.record({.recordedTimestamp = 10, .payload = std::move(state)});
    };
    TraderStateRecord state{
        .agentId = 1, .type = "ZI", .reason = "final", .tradingMarkets = {"A"},
        .marketMark = MarketMark{"B", 9, 110},
        .pnl = {.realizedCashPnl = -210, .symbol = "XYZ", .inventory = 2, .markedPnl = 10},
        .fundamentalPnl = TraderPnlSnapshot{.markedPnl = 31}};
    record(state);
    record(state); // A repeated final report is the same trader, not another group member.
    state.agentId = 2; state.pnl.realizedCashPnl = -110; state.pnl.inventory = 1;
    state.pnl.markedPnl = -10; state.fundamentalPnl->markedPnl = 10;
    record(state);
    state.agentId = 3; state.tradingMarkets = {"B"}; state.marketMark.reset();
    state.pnl.realizedCashPnl = 25; state.pnl.inventory = 0;
    state.pnl.markedPnl = 25; state.fundamentalPnl->markedPnl = 25;
    record(state);
    state.agentId = 4; state.type = "HBL"; state.tradingMarkets = {"A"};
    state.pnl.realizedCashPnl = -40; state.pnl.inventory = 1;
    state.pnl.markedPnl = -40; state.fundamentalPnl.reset();
    record(state);
    state.agentId = 5; state.type = "SP"; state.tradingMarkets = {"A", "B"};
    state.marketMark = MarketMark{"A", 9, 100}; state.pnl.realizedCashPnl = -100;
    state.pnl.markedPnl = 0; state.fundamentalPnl = TraderPnlSnapshot{.markedPnl = 30};
    record(state);
    state.agentId = 6; state.type = "ZI"; state.tradingMarkets = {"A"}; state.pnl.symbol = "ABC";
    state.pnl.realizedCashPnl = 7; state.pnl.inventory = 0; state.pnl.markedPnl = 7;
    state.fundamentalPnl->markedPnl = 7;
    record(state);
    state.agentId = 7; state.type = "SP"; state.tradingMarkets = {"B", "A"}; state.pnl.symbol = "XYZ";
    state.pnl.realizedCashPnl = 50; state.pnl.markedPnl = 50; state.fundamentalPnl.reset();
    record(state);
    state.agentId = 8; state.type = "unfinished"; state.reason = "snapshot";
    record(state);
    recorder.recordTerminal();
    recorder.recordTerminal();
    std::ifstream file(config.outputDirectory / "profit_groups.csv");
    std::string line;
    std::getline(file, line);
    const auto header = csvFields(line);
    require(header.size() == 10, "grouped profits must have a compact, stable schema");
    std::map<std::vector<std::string>, std::vector<std::string>> groups;
    while (std::getline(file, line)) {
        const auto fields = csvFields(line);
        require(fields.size() == header.size(), "grouped-profit row width must match its header");
        require(groups.emplace(std::vector<std::string>{fields[0], fields[1], fields[2]}, fields).second,
            "terminal groups must be written only once");
    }
    require(groups.size() == 5, "group by type, home market and symbol, excluding non-final states");
    require(groups.at({"ZI", "A", "XYZ"}) == std::vector<std::string>{
        "ZI", "A", "XYZ", "2", "-320", "3", "0", "0", "41", "20.5"},
        "routed market marks must not change home attribution; emit totals and per-agent means");
    require(groups.at({"ZI", "B", "XYZ"})[6] == "25", "flat agents have a cash-only market P&L");
    require(groups.at({"ZI", "A", "ABC"})[8] == "7", "symbols must remain separate");
    const auto& missing = groups.at({"HBL", "A", "XYZ"});
    require(missing[6].empty() && missing[7].empty() && missing[8].empty() && missing[9].empty(),
        "unavailable valuations must stay missing rather than count as zero profits");
    const auto& shared = groups.at({"SP", "", "XYZ"});
    require(shared[3] == "2" && shared[6] == "50" && shared[7] == "25" && shared[8].empty(),
        "multi-market agents have no inferred home; incomplete marks must not produce partial group P&L");
    require(std::distance(std::filesystem::directory_iterator(config.outputDirectory),
        std::filesystem::directory_iterator{}) == 1, "grouped profits must work with every other output disabled");
    config.outputDirectory = root / "off"; config.writeTerminalProfitGroups = false;
    SimulationRecorder off;
    off.initialize(config); off.recordTerminal();
    require(std::filesystem::is_empty(config.outputDirectory), "the grouped output must have its own off switch");
}

void recording_flushes_buffered_categories()
{
    const auto root = std::filesystem::current_path() / "simulation_recorder_test_output";
    std::filesystem::remove_all(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{root};

    MarketSimulationConfig config;
    config.kernel.stopTime = 2;
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {.symbols = {"XYZ"}}}};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    config.recording.enabled = true;
    config.recording.outputDirectory = root / "buffered";
    MarketOrchestrator simulation(config);
    simulation.schedule(1, [&] {
        simulation.exchange("A").submit({.agentId = 1, .symbol = "XYZ",
            .side = Side::Buy, .quantity = 1, .price = 100});
        simulation.deliverExchangeEvents();
    });
    simulation.runUntil(1);
    require(lineCount(config.recording.outputDirectory / "events.csv") == 2 &&
            lineCount(config.recording.outputDirectory / "book_mutations.csv") > 1 &&
            lineCount(config.recording.outputDirectory / "lob_snapshots.csv") > 1 &&
            lineCount(config.recording.outputDirectory / "diagnostics.csv") > 1,
        "runUntil must flush buffered categories before returning, while the simulator is alive");
    simulation.run();
    require(lineCount(config.recording.outputDirectory / "events.csv") == 3,
        "run must flush final close outcomes without duplicating previously recorded events");
}

void streamed_history_is_recorded_and_replayable_without_exchange_growth()
{
    const auto root = std::filesystem::current_path() / "streamed_history_test_output";
    std::filesystem::remove_all(root);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{root};

    MarketSimulationConfig config;
    config.kernel.stopTime = 10;
    config.markets = {{
        .id = "A",
        .exchangeId = 100,
        .exchange = {
            .symbols = {"XYZ"},
            .history = {.mode = HistoryRetentionMode::Streamed},
        },
    }};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    config.recording = RecordingConfig{
        .enabled = true,
        .outputDirectory = root / "csv",
        .writeBookSnapshots = false,
        .writeAgentStates = false,
        .writeAgentLogs = false,
        .writeMessageTrace = false,
        .writeDiagnostics = false,
        .writeFundamentals = false,
        .writeTerminalAgentMetrics = false,
        .writePrivateValues = false,
    };
    config.journal = SessionJournalConfig{
        .enabled = true,
        .path = root / "session.journal",
        .flushEveryRecords = 1,
    };

    MarketOrchestrator simulation(std::move(config));
    auto metrics = std::make_unique<OnlineMetricsCollector>();
    auto* metricsView = metrics.get();
    simulation.addDataSink(std::move(metrics));
    simulation.schedule(0, [&] {
        auto& exchange = simulation.exchange("A");
        exchange.submit({.agentId = 1, .symbol = "XYZ", .side = Side::Sell,
            .quantity = 2, .price = 100});
        exchange.submit({.agentId = 2, .symbol = "XYZ", .side = Side::Buy,
            .quantity = 1, .tif = TimeInForce::ImmediateOrCancel, .type = OrderType::Market});
        exchange.dispatchPendingEvents();
    });
    simulation.runUntil(1);

    const auto& exchange = simulation.exchange("A");
    require(exchange.events().empty() && exchange.trades().empty(),
        "streamed mode must not retain completed exchange history");
    require(exchange.totalEventCount() > 0 && exchange.totalTradeCount() == 1 &&
            exchange.lastTradePrice("XYZ") == 100,
        "streamed mode must preserve counters and current last-trade state");
    require(metricsView->metrics("A").events == exchange.totalEventCount() &&
            metricsView->metrics("A").trades == 1 &&
            metricsView->metrics("A").tradedVolume == 1 &&
            metricsView->metrics("A").bookMutations == 2,
        "all registered sinks must observe each native record exactly once");
    require(lineCount(root / "csv" / "events.csv") == exchange.totalEventCount() + 1 &&
            lineCount(root / "csv" / "trades.csv") == 2 &&
            lineCount(root / "csv" / "book_mutations.csv") == 3,
        "streamed exchange records must reach CSV output before being discarded");

    require(readAll(root / "csv" / "events.csv").find(",XYZ,buy,1,,market,ioc\n") != std::string::npos,
        "streamed CSV must preserve market type, TIF and absent limit price");
    const auto journal = readAll(root / "session.journal");
    require(journal.starts_with("LOBEX_SESSION_JOURNAL\t4\n") &&
        journal.find("\t1\t1\t0\n") != std::string::npos,
        "journal must preserve native market type and price presence in version 4");

    SessionReplayer replay;
    replay.replay(root / "session.journal");
    const auto reconstructed = replay.snapshot("A", "XYZ", 5);
    require(replay.trades("A", "XYZ").size() == 1 && reconstructed.hasBestAsk &&
            reconstructed.bestAskPrice == 100 && reconstructed.bestAskQuantity == 1 &&
            reconstructed.askDepth.size() == 1 && reconstructed.askDepth.front().quantity == 1,
        "journal replay must reconstruct the live public book and trade tape");
}

void streamed_history_remains_empty_under_repeated_flow()
{
    MarketSimulationConfig config;
    config.kernel.stopTime = 10;
    config.markets = {{.id = "A", .exchangeId = 100, .exchange = {
        .symbols = {"XYZ"},
        .history = {.mode = HistoryRetentionMode::Streamed},
    }}};
    config.oracle = std::make_shared<ConstantOracle>("XYZ", 100, 0);
    MarketOrchestrator simulation(std::move(config));
    constexpr std::uint64_t trades = 5'000;
    simulation.schedule(0, [&] {
        auto& exchange = simulation.exchange("A");
        for (std::uint64_t index = 0; index < trades; ++index) {
            exchange.submit({.agentId = 1, .userRef = index * 2 + 1, .symbol = "XYZ",
                .side = Side::Sell, .quantity = 1, .price = 100});
            exchange.submit({.agentId = 2, .userRef = index * 2 + 2, .symbol = "XYZ",
                .side = Side::Buy, .quantity = 1, .price = 100});
            exchange.dispatchPendingEvents();
        }
    });
    simulation.runUntil(1);
    const auto& exchange = simulation.exchange("A");
    require(exchange.events().empty() && exchange.trades().empty() &&
            exchange.totalTradeCount() == trades && exchange.totalEventCount() == trades * 4,
        "streamed retention must remain empty as cumulative exchange volume grows");
}

}

void journal_versions_preserve_public_book_layout()
{
    const auto path = std::filesystem::temp_directory_path() /
        ("lobex-journal-layout-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (unsigned version = 1; version <= 4; ++version) {
        {
            std::ofstream output(path);
            output << "LOBEX_SESSION_JOURNAL\t" << version << '\n';
            output << "1\t0\t41\tMUT\t0\t0\t1\t1\t58595a\tadd\t7\t2\t";
            if (version < 3) output << "99\t";
            output << "B\t5\t100\t0\t1\n";
            output << "2\t1\t41\tMUT\t1\t0\t2\t2\t58595a\tcancel\t7\t2\t";
            if (version < 3) output << "99\t";
            output << "B\t2\t3\t100\n";
        }
        lobex::SessionReplayer replayer;
        replayer.replay(path);
        const auto book = replayer.snapshot("A", "XYZ", 1);
        require(book.hasBestBid && book.bestBidPrice == 100 && book.bestBidQuantity == 3,
            "journal versions 1-4 must replay add and partial cancel to the same public book");
    }
    std::filesystem::remove(path);
}

int main()
{
    terminal_profit_groups_are_independent_and_home_attributed();
    journal_versions_preserve_public_book_layout();
    market_and_fundamental_marks_are_independent();
    oracle_reporting_is_passive_and_scoped();
    recording_does_not_change_simulation();
    recording_flushes_buffered_categories();
    streamed_history_is_recorded_and_replayable_without_exchange_growth();
    streamed_history_remains_empty_under_repeated_flow();
    std::cout << "simulation recorder tests passed\n";
}
