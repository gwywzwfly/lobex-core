cmake_minimum_required(VERSION 3.24)
project(lobex LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(LOBEX_CORE_SOURCES
        src/agents/base_agent.cpp
        src/agents/message_gateway.cpp
        src/agents/trading/strategies/giveaway_agent.cpp
        src/agents/trading/strategies/hbl_order_history.cpp
        src/agents/trading/strategies/hbl_evidence_aggregation.cpp
        src/agents/trading/strategies/heuristic_belief_learning_agent.cpp
        src/agents/trading/strategies/latency_arbitrage_agent.cpp
        src/agents/trading/strategies/market_maker_agent.cpp
        src/agents/trading/strategies/momentum_agent.cpp
        src/agents/sip/sip_agent.cpp
        src/agents/trading/strategies/noise_agent.cpp
        src/agents/trading/strategies/order_book_imbalance_agent.cpp
        src/agents/trading/strategies/spoofing_agent.cpp
        src/agents/trading/trading_agent.cpp
        src/agents/trading/strategies/value_agent.cpp
        src/agents/trading/wake_model.cpp
        src/agents/trading/strategies/zero_intelligence_agent.cpp
        src/agents/trading/strategies/zip_agent.cpp
        src/agents/trading/valuation/fundamental_estimator.cpp
        src/agents/trading/valuation/private_value_schedule.cpp
        src/agents/trading/valuation/agent_valuation.cpp
        src/agents/exchange/cda_matching_engine.cpp
        src/agents/exchange/exchange_message_handler.cpp
        src/agents/exchange/exchange_history_store.cpp
        src/agents/exchange/exchange.cpp
        src/agents/exchange/fba_matching_engine.cpp
        src/agents/exchange/limit_order_book.cpp
        src/agents/exchange/market_data_publisher.cpp
        src/agents/exchange/matching_engine.cpp
        src/agents/exchange/order_router.cpp
        src/agents/exchange/venue_access_registry.cpp
        src/kernel/event_fields.cpp
        src/kernel/latency_model.cpp
        src/kernel/market_orchestrator.cpp
        src/kernel/online_metrics_collector.cpp
        src/kernel/session_journal.cpp
        src/kernel/session_replayer.cpp
        src/kernel/simulation_recorder.cpp
        src/oracle/oracle.cpp
        src/oracle/market_oracle.cpp
        src/oracle/ornstein_uhlenbeck_oracle.cpp
        src/oracle/stochastic_fundamental_oracle.cpp)

add_library(lobex_core STATIC ${LOBEX_CORE_SOURCES})
target_include_directories(lobex_core
        PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include)

enable_testing()

function(add_lobex_test target source)
    add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE lobex_core)
    if (MINGW)
        target_link_options(${target} PRIVATE -static-libgcc -static-libstdc++ -static)
    endif()
    add_test(NAME ${target} COMMAND ${target})
endfunction()

add_lobex_test(lobex_cda_matching_engine_tests tests/agents/exchange/cda_matching_engine_tests.cpp)
add_lobex_test(lobex_fba_matching_engine_tests tests/agents/exchange/fba_matching_engine_tests.cpp)
add_lobex_test(lobex_limit_order_book_tests tests/agents/exchange/limit_order_book_tests.cpp)
add_lobex_test(lobex_market_data_publisher_tests tests/agents/exchange/market_data_publisher_tests.cpp)
add_lobex_test(lobex_latency_model_tests tests/kernel/latency_model_tests.cpp)
add_lobex_test(lobex_market_infrastructure_tests tests/kernel/market_infrastructure_tests.cpp)
add_lobex_test(lobex_simulation_recorder_tests tests/kernel/simulation_recorder_tests.cpp)
add_lobex_test(lobex_oracle_tests tests/oracle/oracle_tests.cpp)
add_lobex_test(lobex_market_oracle_tests tests/oracle/market_oracle_tests.cpp)
add_lobex_test(lobex_ornstein_uhlenbeck_oracle_tests tests/oracle/ornstein_uhlenbeck_oracle_tests.cpp)
target_sources(lobex_ornstein_uhlenbeck_oracle_tests PRIVATE tests/oracle/tick_ou_reference.cpp)
add_lobex_test(lobex_spoofing_agent_tests tests/agents/trading/strategies/spoofing_agent_tests.cpp)
add_lobex_test(lobex_noise_agent_tests tests/agents/trading/strategies/noise_agent_tests.cpp)
add_lobex_test(lobex_zero_intelligence_agent_tests tests/agents/trading/strategies/zero_intelligence_agent_tests.cpp)
add_lobex_test(lobex_market_maker_agent_tests tests/agents/trading/strategies/market_maker_agent_tests.cpp)
add_lobex_test(lobex_hbl_order_history_tests tests/agents/trading/strategies/hbl_order_history_tests.cpp)
add_lobex_test(lobex_agent_valuation_tests tests/agents/trading/valuation/agent_valuation_tests.cpp)
add_lobex_test(lobex_wake_model_tests tests/agents/trading/wake_model_tests.cpp)


option(LOBEX_BUILD_BENCHMARKS "Build opt-in LOBEX microbenchmarks" OFF)
if (LOBEX_BUILD_BENCHMARKS)
    add_executable(lobex_hbl_history_benchmark tests/agents/trading/strategies/hbl_history_benchmark.cpp)
    target_link_libraries(lobex_hbl_history_benchmark PRIVATE lobex_core)
    if (WIN32)
        target_link_libraries(lobex_hbl_history_benchmark PRIVATE psapi)
    endif()
    if (MINGW)
        target_link_options(lobex_hbl_history_benchmark PRIVATE -static-libgcc -static-libstdc++ -static)
    endif()
endif()

add_custom_target(lobex_tests
        DEPENDS
        lobex_cda_matching_engine_tests
        lobex_fba_matching_engine_tests
        lobex_limit_order_book_tests
        lobex_market_data_publisher_tests
        lobex_latency_model_tests
        lobex_market_infrastructure_tests
        lobex_simulation_recorder_tests
        lobex_oracle_tests
        lobex_market_oracle_tests
        lobex_ornstein_uhlenbeck_oracle_tests
        lobex_spoofing_agent_tests
        lobex_noise_agent_tests
        lobex_zero_intelligence_agent_tests
        lobex_market_maker_agent_tests
        lobex_hbl_order_history_tests
        lobex_agent_valuation_tests)
add_dependencies(lobex_tests lobex_wake_model_tests)

