cmake_minimum_required(VERSION 3.20)
project(base_prop_amm_market_maker LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

find_package(Boost 1.81 REQUIRED CONFIG)
find_package(OpenSSL 3.3 REQUIRED)
find_package(Threads REQUIRED)
find_package(spdlog 1.10 REQUIRED CONFIG)
find_path(SECP256K1_INCLUDE_DIR secp256k1_recovery.h REQUIRED)
find_library(SECP256K1_LIBRARY NAMES secp256k1 REQUIRED)

add_library(market-maker-logging src/logging/logging.cpp)
target_include_directories(market-maker-logging PUBLIC src)
target_link_libraries(market-maker-logging PUBLIC spdlog::spdlog)

add_library(market-maker-json src/json.cpp)
target_link_libraries(market-maker-json PUBLIC Boost::headers)

add_library(market-maker-evm src/evm/encoding.cpp src/evm/transaction.cpp src/evm/uint256.cpp)
target_include_directories(market-maker-evm PUBLIC src)
target_include_directories(market-maker-evm SYSTEM PRIVATE ${SECP256K1_INCLUDE_DIR})
target_link_libraries(market-maker-evm PUBLIC Boost::headers PRIVATE OpenSSL::Crypto ${SECP256K1_LIBRARY})

add_library(market-maker-network
    src/network/endpoint.cpp
    src/network/detail/connection.cpp
    src/network/ws_client.cpp
    src/network/http_client.cpp)
target_include_directories(market-maker-network PUBLIC src)
target_link_libraries(market-maker-network PUBLIC
    Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

add_library(market-maker-gateways
    src/gateways/reconnect.cpp
    src/gateways/detail/ws_failure.cpp
    src/gateways/detail/ws_feed.cpp)
target_link_libraries(market-maker-gateways PUBLIC market-maker-network)

add_library(market-maker-binance
    src/exchanges/binance/binance_gateway.cpp
    src/exchanges/binance/detail/messages.cpp)
target_link_libraries(market-maker-binance PUBLIC market-maker-gateways PRIVATE market-maker-json)

add_library(market-maker-base
    src/chains/base/base_gateway.cpp
    src/chains/base/detail/messages.cpp)
target_link_libraries(market-maker-base PUBLIC market-maker-evm market-maker-gateways
                                      PRIVATE market-maker-json)

add_library(market-maker-publication src/publication/price_feed.cpp src/publication/publisher.cpp)
target_link_libraries(market-maker-publication PUBLIC market-maker-evm spdlog::spdlog
                                         PRIVATE market-maker-base)

add_library(market-maker-application src/application.cpp src/config.cpp)
target_link_libraries(market-maker-application PUBLIC market-maker-binance market-maker-base
                                                    market-maker-logging market-maker-publication
                                                PRIVATE market-maker-json)

add_executable(market-maker src/main.cpp)
target_link_libraries(market-maker PRIVATE market-maker-application)

include(CTest)
if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    include(GoogleTest)
    add_library(market-maker-test-support
        tests/support/io.cpp
        tests/support/loopback.cpp
        tests/support/network.cpp)
    target_include_directories(market-maker-test-support PUBLIC tests)
    target_link_libraries(market-maker-test-support PUBLIC market-maker-network GTest::gtest)

    function(mm_test name)
        string(REPLACE "-" "_" source "${name}")
        add_executable(${name}-test tests/${source}_test.cpp)
        target_link_libraries(${name}-test PRIVATE GTest::gtest_main ${ARGN})
        gtest_discover_tests(${name}-test NO_PRETTY_VALUES DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 10)
    endfunction()

    mm_test(evm-encoding market-maker-evm)
    mm_test(evm-transaction market-maker-evm)
    mm_test(price-feed market-maker-publication)
    mm_test(gateway-helpers market-maker-gateways)
    mm_test(connection-helpers market-maker-network)
    mm_test(ws-client market-maker-test-support)
    mm_test(http-client market-maker-test-support)
    mm_test(tls-client market-maker-test-support)
    mm_test(binance-messages market-maker-binance)
    mm_test(binance-gateway market-maker-binance market-maker-test-support)
    mm_test(base-messages market-maker-base)
    mm_test(base-gateway market-maker-base market-maker-test-support)
    mm_test(application market-maker-application market-maker-test-support)
    mm_test(config market-maker-application)
    mm_test(logging market-maker-logging)

    target_compile_definitions(tls-client-test PRIVATE
        MARKET_MAKER_TEST_TLS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/tls")
    target_compile_definitions(config-test PRIVATE
        MARKET_MAKER_TEST_CONFIG_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config.json")
endif()
