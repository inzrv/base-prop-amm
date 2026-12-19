#include "evm/encoding.hpp"
#include "evm/uint256.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace evm = market_maker::evm;

namespace {

TEST(EvmEncoding, ParsesCanonicalQuantitiesIncludingUint64Maximum)
{
    EXPECT_EQ(evm::parse_quantity_u64("0x0"), 0u);
    EXPECT_EQ(evm::parse_quantity_u64("0xf"), 15u);
    EXPECT_EQ(evm::parse_quantity_u64("0xAbCd"), 43981u);
    EXPECT_EQ(evm::parse_quantity_u64("0xffffffffffffffff"),
              std::numeric_limits<std::uint64_t>::max());
}

TEST(EvmEncoding, RejectsInvalidAndOverflowingQuantities)
{
    for (const std::string_view value : {"", "0x", "0X1", "1", "0x00", "0x01", "0x-1", "0x+1",
                                         "0xg", "0x1g", "0x 1", "0x1 ", "0x10000000000000000"}) {
        SCOPED_TRACE(value);
        EXPECT_THROW(evm::parse_quantity_u64(value), std::runtime_error);
    }
    EXPECT_THROW(evm::parse_quantity_u64(std::string_view("0x1\0f", 5)), std::runtime_error);
}

TEST(EvmEncoding, FormatsCanonicalQuantitiesAndRoundTripsBoundaryValues)
{
    EXPECT_EQ(evm::format_quantity_u64(0), "0x0");
    EXPECT_EQ(evm::format_quantity_u64(15), "0xf");
    EXPECT_EQ(evm::format_quantity_u64(16), "0x10");
    EXPECT_EQ(evm::format_quantity_u64(std::numeric_limits<std::uint64_t>::max()),
              "0xffffffffffffffff");
    for (const std::uint64_t value :
         {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{255}, std::uint64_t{256},
          std::uint64_t{1} << 63u, std::numeric_limits<std::uint64_t>::max()}) {
        EXPECT_EQ(evm::parse_quantity_u64(evm::format_quantity_u64(value)), value);
    }
}

TEST(EvmEncoding, NormalizesBytesWithoutApplyingQuantityRules)
{
    EXPECT_EQ(evm::normalize_hex_data("0x"), "0x");
    EXPECT_EQ(evm::normalize_hex_data("0x00"), "0x00");
    EXPECT_EQ(evm::normalize_hex_data("0x0001aBcdEF"), "0x0001abcdef");
    EXPECT_THROW(evm::normalize_hex_data("0x0"), std::runtime_error);
    EXPECT_THROW(evm::parse_quantity_u64("0x00"), std::runtime_error);
}

TEST(EvmEncoding, RejectsMalformedByteStrings)
{
    for (const std::string value : {"", "00", "0X00", "0x123", "0xgg", "0x01 2", "0x 0"}) {
        SCOPED_TRACE(value);
        EXPECT_THROW(evm::normalize_hex_data(value), std::runtime_error);
    }
    EXPECT_THROW(evm::normalize_hex_data(std::string("0x0\0", 4)), std::runtime_error);
}

TEST(EvmEncoding, NormalizesAddressesAndHashesOfTheirExactSizes)
{
    const auto address = "0x" + std::string(40, 'A');
    const auto hash = "0x" + std::string(64, 'B');
    EXPECT_NO_THROW(evm::validate_address(address));
    EXPECT_NO_THROW(evm::validate_hash(hash));
    EXPECT_EQ(evm::normalize_address(address), "0x" + std::string(40, 'a'));
    EXPECT_EQ(evm::normalize_hash(hash), "0x" + std::string(64, 'b'));
    EXPECT_EQ(evm::normalize_address("0x" + std::string(40, '0')), "0x" + std::string(40, '0'));
    EXPECT_EQ(evm::normalize_hash("0x" + std::string(64, '0')), "0x" + std::string(64, '0'));
}

TEST(EvmEncoding, RejectsWrongAddressAndHashSizesAndDigits)
{
    for (const auto digits : {0, 38, 39, 41, 42, 64}) {
        const auto value = "0x" + std::string(digits, 'a');
        SCOPED_TRACE(value);
        EXPECT_THROW(evm::validate_address(value), std::runtime_error);
        EXPECT_THROW(evm::normalize_address(value), std::runtime_error);
    }
    for (const auto digits : {0, 40, 62, 63, 65, 66}) {
        const auto value = "0x" + std::string(digits, 'a');
        SCOPED_TRACE(value);
        EXPECT_THROW(evm::validate_hash(value), std::runtime_error);
        EXPECT_THROW(evm::normalize_hash(value), std::runtime_error);
    }
    EXPECT_THROW(evm::validate_address("0X" + std::string(40, 'a')), std::runtime_error);
    EXPECT_THROW(evm::validate_hash("0X" + std::string(64, 'a')), std::runtime_error);
    EXPECT_THROW(evm::normalize_address("0x" + std::string(39, 'a') + "g"), std::runtime_error);
    EXPECT_THROW(evm::normalize_hash("0x" + std::string(63, 'a') + "g"), std::runtime_error);
}

TEST(EvmEncoding, AcceptsStandardBlockTagsAndCanonicalBlockNumbers)
{
    for (const std::string_view value : {"latest", "pending", "earliest", "safe", "finalized",
                                         "0x0", "0x10", "0xAbC", "0xffffffffffffffff"}) {
        SCOPED_TRACE(value);
        EXPECT_NO_THROW(evm::validate_block_parameter(value));
    }
}

TEST(EvmEncoding, RejectsUnknownTagsAndInvalidBlockNumbers)
{
    for (const std::string_view value : {"", "LATEST", "head", "pending ", "0", "0x", "0x01", "0X1",
                                         "0x-1", "0x10000000000000000"}) {
        SCOPED_TRACE(value);
        EXPECT_THROW(evm::validate_block_parameter(value), std::runtime_error);
    }
}

} // namespace

TEST(EvmUnits, PreservesExactTokenAmounts)
{
    const evm::Uint256 amount = evm::parse_units("1.000000000000000001", 18);
    EXPECT_EQ(amount, 1'000'000'000'000'000'001ULL);
    EXPECT_EQ(evm::format_units(amount, 18), "1.000000000000000001");
    EXPECT_EQ(evm::parse_units("00012.340", 6), 12'340'000);
    EXPECT_EQ(evm::format_units(12'340'000, 6), "12.34");
    EXPECT_EQ(evm::format_units(1, 6), "0.000001");
    EXPECT_EQ(evm::format_units(0, 18), "0");
    EXPECT_EQ(evm::format_units(10'000'000, 6), "10");
}

TEST(EvmUnits, RejectsInvalidAndInexactAmounts)
{
    for (const auto* input : {"", ".1", "1.", "-1", "1.2.3", "1e2", " 1", "0.0000001"}) {
        EXPECT_THROW(evm::parse_units(input, 6), std::invalid_argument);
    }
    EXPECT_THROW(evm::parse_units("1.1", 0), std::invalid_argument);
}

TEST(EvmUnits, ChecksUint256Boundaries)
{
    const auto maximum = std::numeric_limits<evm::Uint256>::max();
    const auto text = evm::format_units(maximum, 0);
    EXPECT_EQ(evm::parse_units(text, 0), maximum);
    EXPECT_EQ(evm::parse_units(evm::format_units(maximum, 18), 18), maximum);
    EXPECT_THROW(evm::parse_units(text, 1), std::overflow_error);
    EXPECT_THROW(evm::parse_units(text.substr(0, text.size() - 1) + "6", 0), std::overflow_error);
}
