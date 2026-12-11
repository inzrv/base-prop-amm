#include "transaction.hpp"
#include "encoding.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <secp256k1.h>
#include <secp256k1_recovery.h>

#include <algorithm>
#include <array>
#include <span>
#include <stdexcept>
#include <vector>

namespace market_maker::evm {
namespace {

using Bytes = std::vector<unsigned char>;
using Digest = std::array<unsigned char, 32>;

int hex_digit(char value)
{
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

void decode_hex(std::string_view value, std::span<unsigned char> output)
{
    if (!value.starts_with("0x") || value.size() != output.size() * 2 + 2) {
        throw std::invalid_argument("Invalid hexadecimal byte string");
    }
    for (std::size_t i = 0; i < output.size(); ++i) {
        const auto high = hex_digit(value[2 + 2 * i]);
        const auto low = hex_digit(value[3 + 2 * i]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("Invalid hexadecimal byte string");
        }
        output[i] = static_cast<unsigned char>(high * 16 + low);
    }
}

Bytes bytes(const HexData& hex)
{
    const auto normalized = normalize_hex_data(hex);
    Bytes result((normalized.size() - 2) / 2);
    decode_hex(normalized, result);
    return result;
}

std::string hex(std::span<const unsigned char> input)
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result = "0x";
    result.reserve(2 + input.size() * 2);
    for (const auto byte : input) {
        result += digits[byte >> 4U];
        result += digits[byte & 15U];
    }
    return result;
}

Digest digest(std::span<const unsigned char> input)
{
    Digest output{};
    std::size_t length = 0;
    if (EVP_Q_digest(nullptr, "KECCAK-256", nullptr, input.data(), input.size(), output.data(),
                     &length) != 1 ||
        length != output.size()) {
        throw std::runtime_error("OpenSSL Keccak-256 is unavailable");
    }
    return output;
}

Bytes integer(std::uint64_t value)
{
    Bytes result;
    for (; value != 0; value >>= 8U) {
        result.push_back(static_cast<unsigned char>(value & 255U));
    }
    std::reverse(result.begin(), result.end());
    return result;
}

void prefix(Bytes& output, std::size_t size, unsigned char offset)
{
    if (size <= 55) {
        output.push_back(static_cast<unsigned char>(offset + size));
    } else {
        const auto length = integer(size);
        output.push_back(static_cast<unsigned char>(offset + 55 + length.size()));
        output.insert(output.end(), length.begin(), length.end());
    }
}

void append(Bytes& list, std::span<const unsigned char> value)
{
    if (value.size() != 1 || value.front() >= 0x80) {
        prefix(list, value.size(), 0x80);
    }
    list.insert(list.end(), value.begin(), value.end());
}

void append_integer(Bytes& list, std::span<const unsigned char> value)
{
    while (!value.empty() && value.front() == 0) {
        value = value.subspan(1);
    }
    append(list, value);
}

Bytes envelope(const Bytes& fields)
{
    Bytes result{0x02};
    prefix(result, fields.size(), 0xc0);
    result.insert(result.end(), fields.begin(), fields.end());
    return result;
}

} // namespace

struct TransactionSigner::Impl {
    std::unique_ptr<secp256k1_context, decltype(&secp256k1_context_destroy)> context{
        secp256k1_context_create(SECP256K1_CONTEXT_NONE), secp256k1_context_destroy};
    Digest key{};
    Address address;

    ~Impl()
    {
        OPENSSL_cleanse(key.data(), key.size());
    }
};

TransactionSigner::TransactionSigner(std::string_view private_key) : impl_(std::make_unique<Impl>())
{
    decode_hex(private_key, impl_->key);
    if (!impl_->context ||
        secp256k1_ec_seckey_verify(impl_->context.get(), impl_->key.data()) != 1) {
        throw std::invalid_argument("Invalid secp256k1 private key");
    }
    Digest seed{};
    if (RAND_bytes(seed.data(), static_cast<int>(seed.size())) != 1 ||
        secp256k1_context_randomize(impl_->context.get(), seed.data()) != 1) {
        throw std::runtime_error("Cannot initialize transaction signer");
    }
    OPENSSL_cleanse(seed.data(), seed.size());
    secp256k1_pubkey public_key;
    std::array<unsigned char, 65> serialized{};
    auto length = serialized.size();
    if (secp256k1_ec_pubkey_create(impl_->context.get(), &public_key, impl_->key.data()) != 1 ||
        secp256k1_ec_pubkey_serialize(impl_->context.get(), serialized.data(), &length, &public_key,
                                      SECP256K1_EC_UNCOMPRESSED) != 1) {
        throw std::runtime_error("Cannot derive transaction signer address");
    }
    const auto hash = digest(std::span(serialized).subspan(1));
    impl_->address = hex(std::span(hash).last(20));
}

TransactionSigner::~TransactionSigner() = default;

const Address& TransactionSigner::address() const noexcept
{
    return impl_->address;
}

SignedTransaction TransactionSigner::sign(const CallTransaction& transaction) const
{
    if (transaction.chain_id == 0 || transaction.gas_limit == 0 ||
        transaction.max_fee_per_gas == 0 ||
        transaction.max_priority_fee_per_gas > transaction.max_fee_per_gas) {
        throw std::invalid_argument("Invalid EIP-1559 transaction settings");
    }
    validate_address(transaction.call.to);
    Bytes fields;
    for (const auto value :
         {transaction.chain_id, transaction.nonce, transaction.max_priority_fee_per_gas,
          transaction.max_fee_per_gas, transaction.gas_limit}) {
        append(fields, integer(value));
    }
    append(fields, bytes(transaction.call.to));
    append(fields, {}); // Zero ETH value.
    append(fields, bytes(transaction.call.data));
    fields.push_back(0xc0); // Empty access list.
    const auto signing_hash = digest(envelope(fields));
    secp256k1_ecdsa_recoverable_signature signature;
    std::array<unsigned char, 64> compact{};
    int recovery_id = 0;
    // libsecp256k1 uses deterministic RFC6979 nonces and produces low-S signatures.
    if (secp256k1_ecdsa_sign_recoverable(impl_->context.get(), &signature, signing_hash.data(),
                                         impl_->key.data(), nullptr, nullptr) != 1 ||
        secp256k1_ecdsa_recoverable_signature_serialize_compact(
            impl_->context.get(), compact.data(), &recovery_id, &signature) != 1 ||
        recovery_id > 1) {
        throw std::runtime_error("Cannot sign EIP-1559 transaction");
    }
    append(fields, integer(static_cast<std::uint64_t>(recovery_id)));
    append_integer(fields, std::span(compact).first(32));
    append_integer(fields, std::span(compact).last(32));
    const auto raw = envelope(fields);
    return {.hash = hex(digest(raw)), .raw = hex(raw)};
}

Hash keccak256(std::string_view bytes)
{
    return hex(digest({reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size()}));
}

} // namespace market_maker::evm
