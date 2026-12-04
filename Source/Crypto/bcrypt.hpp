#ifndef FIZMO_CRYPTO_BCRYPT_HPP
#define FIZMO_CRYPTO_BCRYPT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fizmo {
namespace crypto {

constexpr std::uint32_t bcrypt_min_cost = 4;
constexpr std::uint32_t bcrypt_max_cost = 31;
constexpr std::uint32_t bcrypt_default_cost = 12;
constexpr std::uint32_t bcrypt_verify_cost_limit = 20;
constexpr std::size_t bcrypt_max_password = 72;
constexpr std::size_t bcrypt_salt_size = 16;
constexpr std::size_t bcrypt_hash_size = 23;

std::vector<std::uint8_t> bcrypt(const void* password, std::size_t password_size, const std::uint8_t* salt, std::uint32_t cost);

std::string bcrypt_encode(std::uint32_t cost, const std::vector<std::uint8_t>& salt, const std::vector<std::uint8_t>& hash, char variant = 'b');

bool bcrypt_decode(const std::string& encoded, std::uint32_t& cost, std::vector<std::uint8_t>& salt, std::vector<std::uint8_t>& hash, char& variant);

bool is_bcrypt_hash(const std::string& encoded);

std::string bcrypt_hash(const std::string& password, std::uint32_t cost = bcrypt_default_cost);

std::string bcrypt_hash(const std::string& password, std::uint32_t cost, const std::vector<std::uint8_t>& salt);

bool bcrypt_verify(const std::string& password, const std::string& encoded);

bool bcrypt_needs_rehash(const std::string& encoded, std::uint32_t cost = bcrypt_default_cost);

} // namespace crypto
} // namespace fizmo

#endif // FIZMO_CRYPTO_BCRYPT_HPP
