#ifndef FIZMO_CRYPTO_SCRYPT_HPP
#define FIZMO_CRYPTO_SCRYPT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fizmo {
namespace crypto {

struct ScryptParams {
    std::uint32_t log_n       = 17;
    std::uint32_t block_size  = 8;
    std::uint32_t parallelism = 1;
    std::uint32_t hash_length = 32;
    std::uint32_t salt_length = 16;

    std::uint64_t cost() const noexcept { return std::uint64_t(1) << log_n; }
    std::uint64_t memory_bytes() const noexcept { return 128ULL * block_size * cost(); }
};

constexpr std::uint64_t scrypt_verify_memory_limit = 1ULL << 30;
constexpr std::uint32_t scrypt_verify_parallelism_limit = 16;

std::vector<std::uint8_t> scrypt(const void* password, std::size_t password_size, const void* salt, std::size_t salt_size, std::uint64_t cost, std::uint32_t block_size, std::uint32_t parallelism, std::size_t length);

std::vector<std::uint8_t> scrypt(const std::string& password, const std::string& salt, std::uint64_t cost, std::uint32_t block_size, std::uint32_t parallelism, std::size_t length);

std::string scrypt_encode(const ScryptParams& params, const std::vector<std::uint8_t>& salt, const std::vector<std::uint8_t>& hash);

bool scrypt_decode(const std::string& encoded, ScryptParams& params, std::vector<std::uint8_t>& salt, std::vector<std::uint8_t>& hash);

bool is_scrypt_hash(const std::string& encoded);

std::string scrypt_hash(const std::string& password, const ScryptParams& params = ScryptParams());

bool scrypt_verify(const std::string& password, const std::string& encoded);

bool scrypt_needs_rehash(const std::string& encoded, const ScryptParams& params = ScryptParams());

} // namespace crypto
} // namespace fizmo

#endif // FIZMO_CRYPTO_SCRYPT_HPP
