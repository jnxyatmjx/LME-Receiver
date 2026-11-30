cmake_minimum_required(VERSION 3.16)
project(lme_receiver VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)

add_library(lme_core STATIC
    src/config_loader.cpp
    src/reception/endpoint_router.cpp
    src/reception/igmp_manager.cpp
    src/reception/socket_rx_adapter.cpp
    src/reception/exanic_rx_adapter.cpp
    src/reception/rx_engine.cpp
    src/recovery/null_retransmission_client.cpp
    src/recovery/rfs_synchronizer.cpp
    src/recovery/channel_arbitrator.cpp
    src/recovery/recovery_coordinator.cpp
    src/business/decode.cpp
    src/business/ref_data_store.cpp
    src/business/market_state_tracker.cpp
    src/business/l1_book.cpp
    src/business/l2_book.cpp
    src/business/trade_dedup.cpp
    src/business/business_engine.cpp
    src/receiver.cpp
)

target_include_directories(lme_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(lme_core PUBLIC
    Threads::Threads
    ${CMAKE_DL_LIBS}
)

add_executable(lme_receiver src/main.cpp)
target_link_libraries(lme_receiver PRIVATE lme_core)

enable_testing()

add_library(lme_test_helpers STATIC
    tests/helpers/packet_builder.cpp
)
target_include_directories(lme_test_helpers PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(lme_test_helpers PUBLIC lme_core)

function(add_lme_test test_name test_src)
    add_executable(${test_name} ${test_src})
    target_compile_definitions(${test_name} PRIVATE
        LME_PROJECT_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    target_link_libraries(${test_name} PRIVATE lme_test_helpers lme_core)
    add_test(NAME ${test_name} COMMAND ${test_name})
endfunction()

add_lme_test(test_decode tests/test_decode.cpp)
add_lme_test(test_l2_book tests/test_l2_book.cpp)
add_lme_test(test_l1_book tests/test_l1_book.cpp)
add_lme_test(test_market_state tests/test_market_state.cpp)
add_lme_test(test_arbitration tests/test_arbitration.cpp)
add_lme_test(test_heartbeat_tail_loss tests/test_heartbeat_tail_loss.cpp)
add_lme_test(test_gap_wait_heal tests/test_gap_wait_heal.cpp)
add_lme_test(test_rfs tests/test_rfs.cpp)
add_lme_test(test_seq_reset tests/test_seq_reset.cpp)
add_lme_test(test_dr_failover tests/test_dr_failover.cpp)
add_lme_test(test_refdata_gate tests/test_refdata_gate.cpp)
add_lme_test(test_config tests/test_config.cpp)
add_lme_test(test_reception tests/test_reception.cpp)
add_lme_test(test_blackout_restart tests/test_blackout_restart.cpp)

add_test(
    NAME check_no_hardcoded_multicast
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_no_hardcoded_multicast.sh ${CMAKE_CURRENT_SOURCE_DIR}
)
