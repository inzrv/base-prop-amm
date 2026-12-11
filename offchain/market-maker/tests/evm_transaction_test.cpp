#include "evm/transaction.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <stdexcept>
#include <string>

namespace evm = market_maker::evm;

namespace {

// Public test key, never funded outside disposable local chains.
constexpr auto key = "0x0000000000000000000000000000000000000000000000000000000000000001";

TEST(EvmTransaction, UsesEthereumKeccakAndDerivesAddress)
{
    EXPECT_EQ(evm::keccak256(""),
              "0xc5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470");
    EXPECT_EQ(evm::keccak256("updatePrice(uint256)").substr(0, 10), "0x8d6cc56d");
    evm::TransactionSigner signer(key);
    EXPECT_EQ(signer.address(), "0x7e5f4552091a69125d5dfcb7b8c2659029395bdf");
}

TEST(EvmTransaction, MatchesIndependentFoundryEip1559Vectors)
{
    // Generated with Foundry 1.10.0 cast mktx (key=1, chain=31337, gas=100000,
    // to=0x1111...1111) and cast keccak. Includes both parity values, nonce zero,
    // minimal RLP integers, empty calldata and the 55/56-byte RLP boundary.
    struct Vector {
        std::uint64_t nonce;
        std::uint64_t priority;
        std::uint64_t fee;
        std::string data;
        std::string raw;
        std::string hash;
    };
    const Vector vectors[]{
        {0, 1'000'000, 2'000'000'000,
         "0x8d6cc56d0000000000000000000000000000000000000000000000000000005078544727",
         "0x02f890827a6980830f42408477359400830186a0941111111111111111111111111111111111111111"
         "80a48d6cc56d0000000000000000000000000000000000000000000000000000005078544727c001a0"
         "928414261d976ae4a602e2a976b31a3d30b8a232313ff89ee214280be5a4040ba0"
         "10a96ead6ed5e0463f251186827d97493b6fb0952b167ebc46471975e417a12c",
         "0x16c7af96fa261cfdfaa100ac50109db36b48a34d71c6a63f5282d96e27488751"},
        {128, 0, std::numeric_limits<std::uint64_t>::max(), "0x",
         "0x02f86e827a6981808088ffffffffffffffff830186a0941111111111111111111111111111111111111111"
         "8080c080a05d97b449b6daff92f979fb1f74860120758992c2bba9c4ddb27e38263dc8c223a0"
         "4d9fae264522921015e7381245d76f61ef9012b750c79a053a3444a7280c36a1",
         "0x14296a914a2a0689fd8afdb6d1e8248f011c5cc53738da1b4ae334fc84697ae2"},
        {255, 127, 128, "0x" + std::string(112, 'f'),
         "0x02f8a0827a6981ff7f8180830186a094111111111111111111111111111111111111111180b838" +
             std::string(112, 'f') +
             "c080a018f6b8657ee56011cf7fa424d06a6edd9ab2eb2dd573b7f49ba323ab4870cba3a0"
             "5a51c2f9a820c574c50c3cf5692518e4bb97122b5062de8861b5f1207b89f6a3",
         "0xc896e4055147d03dd8881ec1013f6c426eaa79e7a692bf62347bc7873fc036ba"},
    };
    evm::TransactionSigner signer(key);
    for (const auto& vector : vectors) {
        SCOPED_TRACE(vector.nonce);
        const auto transaction = signer.sign({
            .chain_id = 31337,
            .nonce = vector.nonce,
            .max_priority_fee_per_gas = vector.priority,
            .max_fee_per_gas = vector.fee,
            .gas_limit = 100000,
            .call = {"0x1111111111111111111111111111111111111111", vector.data},
        });
        EXPECT_EQ(transaction.raw, vector.raw);
        EXPECT_EQ(transaction.hash, vector.hash);
    }
}

TEST(EvmTransaction, RejectsInvalidKeysWithoutPrintingThem)
{
    for (const auto& invalid : {"0x" + std::string(64, '0'), "0x" + std::string(64, 'f'),
                                "0x" + std::string(64, 'z'), std::string("secret")}) {
        try {
            evm::TransactionSigner signer(invalid);
            FAIL() << "Invalid private key was accepted";
        } catch (const std::invalid_argument& error) {
            EXPECT_EQ(std::string(error.what()).find(invalid), std::string::npos);
        }
    }
}

TEST(EvmTransaction, RejectsInvalidFeesAndDestination)
{
    evm::TransactionSigner signer(key);
    evm::CallTransaction transaction{.chain_id = 31337,
                                     .max_priority_fee_per_gas = 2,
                                     .max_fee_per_gas = 1,
                                     .gas_limit = 100000,
                                     .call = {"0x1111111111111111111111111111111111111111", "0x"}};
    EXPECT_THROW(signer.sign(transaction), std::invalid_argument);
    transaction.max_fee_per_gas = 2;
    transaction.call.to = "0x11";
    EXPECT_THROW(signer.sign(transaction), std::runtime_error);
}

} // namespace
