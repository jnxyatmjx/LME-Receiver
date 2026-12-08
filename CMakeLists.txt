cmake_minimum_required(VERSION 3.16)
project(lme_receiver VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)

set(EXANIC_STATIC_LIB "" CACHE FILEPATH
    "Path to static libexanic.a for compile-time ExaNIC linking (leave empty for runtime dlopen)")
set(EXANIC_INCLUDE_DIR "" CACHE PATH
    "Include directory containing exanic/exanic.h for static ExaNIC linking")

if(EXANIC_STATIC_LIB AND NOT EXANIC_INCLUDE_DIR)
    message(FATAL_ERROR
        "EXANIC_STATIC_LIB is set ('${EXANIC_STATIC_LIB}'), but EXANIC_INCLUDE_DIR is missing. "
        "Both -DEXANIC_STATIC_LIB=<path/to/libexanic.a> and -DEXANIC_INCLUDE_DIR=<path/to/include> are required.")
elseif(EXANIC_INCLUDE_DIR AND NOT EXANIC_STATIC_LIB)
    message(FATAL_ERROR
        "EXANIC_INCLUDE_DIR is set ('${EXANIC_INCLUDE_DIR}'), but EXANIC_STATIC_LIB is missing. "
        "Both -DEXANIC_STATIC_LIB=<path/to/libexanic.a> and -DEXANIC_INCLUDE_DIR=<path/to/include> are required.")
endif()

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
    src/persistence/file_market_data_sink.cpp
    src/receiver.cpp
)

target_include_directories(lme_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(EXANIC_STATIC_LIB AND EXANIC_INCLUDE_DIR)
    if(NOT EXISTS "${EXANIC_STATIC_LIB}")
        message(FATAL_ERROR "EXANIC_STATIC_LIB file not found: ${EXANIC_STATIC_LIB}")
    endif()
    if(NOT EXISTS "${EXANIC_INCLUDE_DIR}/exanic/exanic.h")
        message(FATAL_ERROR "exanic/exanic.h not found under EXANIC_INCLUDE_DIR: ${EXANIC_INCLUDE_DIR}")
    endif()
    message(STATUS "ExaNIC linkage: static (${EXANIC_STATIC_LIB}, include=${EXANIC_INCLUDE_DIR})")
    target_include_directories(lme_core SYSTEM PUBLIC "${EXANIC_INCLUDE_DIR}")
    target_compile_definitions(lme_core PUBLIC LME_EXANIC_STATIC_LINK)
    target_link_libraries(lme_core PUBLIC
        Threads::Threads
        "${EXANIC_STATIC_LIB}"
    )
else()
    message(STATUS "ExaNIC linkage: runtime dlopen (default)")
    target_link_libraries(lme_core PUBLIC
        Threads::Threads
        ${CMAKE_DL_LIBS}
    )
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9")
    target_link_libraries(lme_core PUBLIC stdc++fs)
endif()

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
add_lme_test(test_persistence tests/test_persistence.cpp)
add_lme_test(test_new_channels tests/test_new_channels.cpp)

add_test(
    NAME check_no_hardcoded_multicast
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_no_hardcoded_multicast.sh ${CMAKE_CURRENT_SOURCE_DIR}
)
