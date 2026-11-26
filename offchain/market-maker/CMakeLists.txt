cmake_minimum_required(VERSION 3.20)
project(base_prop_amm_market_maker LANGUAGES CXX)

add_executable(market-maker src/main.cpp)
target_compile_features(market-maker PRIVATE cxx_std_20)
set_target_properties(market-maker PROPERTIES CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(market-maker PRIVATE -Wall -Wextra -Wpedantic)
endif()
