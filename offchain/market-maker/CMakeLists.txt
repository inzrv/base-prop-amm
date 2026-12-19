cmake_minimum_required(VERSION 3.20)
project(base_prop_amm_market_maker LANGUAGES CXX)

find_package(Boost 1.81 REQUIRED CONFIG)
find_package(OpenSSL 3.3 REQUIRED)
find_package(Threads REQUIRED)
find_package(spdlog 1.10 REQUIRED CONFIG)
find_path(SECP256K1_INCLUDE_DIR secp256k1_recovery.h REQUIRED)
find_library(SECP256K1_LIBRARY NAMES secp256k1 REQUIRED)

add_library(market-maker-logging src/logging/logging.cpp)
target_include_directories(market-maker-logging PUBLIC src)
target_compile_features(market-maker-logging PUBLIC cxx_std_20)
target_link_libraries(market-maker-logging PUBLIC spdlog::spdlog)

add_library(market-maker-json src/json.cpp)
target_link_libraries(market-maker-json PUBLIC Boost::headers)
target_compile_features(market-maker-json PUBLIC cxx_std_20)

add_library(market-maker-evm src/evm/encoding.cpp src/evm/transaction.cpp src/evm/uint256.cpp)
target_include_directories(market-maker-evm PUBLIC src)
target_include_directories(market-maker-evm SYSTEM PRIVATE ${SECP256K1_INCLUDE_DIR})
target_compile_features(market-maker-evm PUBLIC cxx_std_20)
target_link_libraries(market-maker-evm PUBLIC Boost::headers PRIVATE OpenSSL::Crypto ${SECP256K1_LIBRARY})

add_library(market-maker-publication src/publication/price_feed.cpp)
target_link_libraries(market-maker-publication PUBLIC market-maker-evm Boost::headers)

add_library(market-maker-network
    src/network/endpoint.cpp
    src/network/detail/connection.cpp
    src/network/ws_client.cpp
    src/network/http_client.cpp)
target_include_directories(market-maker-network PUBLIC src)
target_compile_features(market-maker-network PUBLIC cxx_std_20)
target_link_libraries(market-maker-network PUBLIC
    Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads)

add_library(market-maker-gateways
    src/gateways/reconnect.cpp
    src/gateways/detail/ws_failure.cpp)
target_include_directories(market-maker-gateways PUBLIC src)
target_compile_features(market-maker-gateways PUBLIC cxx_std_20)
target_link_libraries(market-maker-gateways PUBLIC Boost::headers PRIVATE OpenSSL::SSL)

add_library(market-maker-binance
    src/exchanges/binance/binance_gateway.cpp
    src/exchanges/binance/detail/messages.cpp)
target_link_libraries(market-maker-binance PUBLIC market-maker-network market-maker-gateways
                                         PRIVATE market-maker-json)

add_library(market-maker-base
    src/chains/base/base_gateway.cpp
    src/chains/base/detail/messages.cpp)
target_link_libraries(market-maker-base PUBLIC market-maker-network market-maker-evm market-maker-gateways
                                      PRIVATE market-maker-json)

add_library(market-maker-application src/application.cpp src/config.cpp)
target_link_libraries(market-maker-application PUBLIC market-maker-binance market-maker-base
                                                    market-maker-logging
                                                    market-maker-publication
                                                PRIVATE market-maker-json)

add_executable(market-maker src/main.cpp)
target_link_libraries(market-maker PRIVATE market-maker-application)

foreach(target market-maker market-maker-network market-maker-json market-maker-binance
               market-maker-base market-maker-logging market-maker-application market-maker-evm
               market-maker-gateways market-maker-publication)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

include(CTest)
if(BUILD_TESTING)
    find_package(GTest REQUIRED)
    add_library(market-maker-test-support
        tests/support/io.cpp
        tests/support/loopback.cpp
        tests/support/network.cpp)
    target_include_directories(market-maker-test-support PUBLIC tests)
    target_link_libraries(market-maker-test-support PUBLIC market-maker-network GTest::gtest)
    set_target_properties(market-maker-test-support PROPERTIES CXX_EXTENSIONS OFF)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(market-maker-test-support PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_executable(evm-encoding-test tests/evm_encoding_test.cpp)
    target_link_libraries(evm-encoding-test PRIVATE market-maker-evm)
    add_executable(evm-transaction-test tests/evm_transaction_test.cpp)
    target_link_libraries(evm-transaction-test PRIVATE market-maker-evm)
    add_executable(price-feed-test tests/price_feed_test.cpp)
    target_link_libraries(price-feed-test PRIVATE market-maker-publication)
    add_executable(gateway-helpers-test tests/gateway_helpers_test.cpp)
    target_link_libraries(gateway-helpers-test PRIVATE market-maker-gateways OpenSSL::SSL)
    add_executable(ws-client-test tests/ws_client_test.cpp)
    add_executable(http-client-test tests/http_client_test.cpp)
    add_executable(tls-client-test tests/tls_client_test.cpp)
    target_compile_definitions(tls-client-test PRIVATE
        MARKET_MAKER_TEST_TLS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/tls")
    add_executable(connection-helpers-test tests/connection_helpers_test.cpp)
    target_link_libraries(connection-helpers-test PRIVATE market-maker-network)
    add_executable(binance-messages-test tests/binance_messages_test.cpp)
    target_link_libraries(binance-messages-test PRIVATE market-maker-binance)
    add_executable(binance-gateway-test tests/binance_gateway_test.cpp)
    target_link_libraries(binance-gateway-test PRIVATE market-maker-binance)
    add_executable(base-messages-test tests/base_messages_test.cpp)
    target_link_libraries(base-messages-test PRIVATE market-maker-base)
    add_executable(base-gateway-test tests/base_gateway_test.cpp)
    target_link_libraries(base-gateway-test PRIVATE market-maker-base)
    add_executable(application-test tests/application_test.cpp)
    target_link_libraries(application-test PRIVATE market-maker-application)
    foreach(target ws-client-test http-client-test tls-client-test binance-gateway-test
                   base-gateway-test application-test)
        target_link_libraries(${target} PRIVATE market-maker-test-support)
    endforeach()
    add_executable(config-test tests/config_test.cpp)
    target_link_libraries(config-test PRIVATE market-maker-application)
    target_compile_definitions(config-test PRIVATE
        MARKET_MAKER_TEST_CONFIG_FILE="${CMAKE_CURRENT_SOURCE_DIR}/config.json")
    add_executable(logging-test tests/logging_test.cpp)
    target_link_libraries(logging-test PRIVATE market-maker-logging)
    include(GoogleTest)
    foreach(target ws-client-test http-client-test tls-client-test connection-helpers-test
                   binance-messages-test binance-gateway-test application-test config-test
                   logging-test base-messages-test base-gateway-test evm-encoding-test
                   gateway-helpers-test evm-transaction-test price-feed-test)
        target_link_libraries(${target} PRIVATE GTest::gtest_main)
        set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        gtest_discover_tests(${target}
            DISCOVERY_MODE PRE_TEST
            PROPERTIES TIMEOUT 10)
    endforeach()
endif()
