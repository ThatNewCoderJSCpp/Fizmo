#include "fizmo_library.hpp"
#include "scrypt.hpp"
#include "hash.hpp"
#include "hmac.hpp"
#include "encoding.hpp"
#include "secure_memory.hpp"
#include "../Random/random_std_int.hpp"

#include <cstring>
#include <limits>
#include <stdexcept>

namespace fizmo {
namespace crypto {

namespace {

inline std::uint32_t rotl32(std::uint32_t x, unsigned n) noexcept { return (x << n) | (x >> (32 - n)); }

void salsa20_8(std::uint32_t b[16]) noexcept {
    std::uint32_t x[16];
    std::memcpy(x, b, sizeof(x));
    for (int i = 0; i < 8; i += 2) {
        x[4] ^= rotl32(x[0] + x[12], 7);   x[8] ^= rotl32(x[4] + x[0], 9);
        x[12] ^= rotl32(x[8] + x[4], 13);  x[0] ^= rotl32(x[12] + x[8], 18);
        x[9] ^= rotl32(x[5] + x[1], 7);    x[13] ^= rotl32(x[9] + x[5], 9);
        x[1] ^= rotl32(x[13] + x[9], 13);  x[5] ^= rotl32(x[1] + x[13], 18);
        x[14] ^= rotl32(x[10] + x[6], 7);  x[2] ^= rotl32(x[14] + x[10], 9);
        x[6] ^= rotl32(x[2] + x[14], 13);  x[10] ^= rotl32(x[6] + x[2], 18);
        x[3] ^= rotl32(x[15] + x[11], 7);  x[7] ^= rotl32(x[3] + x[15], 9);
        x[11] ^= rotl32(x[7] + x[3], 13);  x[15] ^= rotl32(x[11] + x[7], 18);
        x[1] ^= rotl32(x[0] + x[3], 7);    x[2] ^= rotl32(x[1] + x[0], 9);
        x[3] ^= rotl32(x[2] + x[1], 13);   x[0] ^= rotl32(x[3] + x[2], 18);
        x[6] ^= rotl32(x[5] + x[4], 7);    x[7] ^= rotl32(x[6] + x[5], 9);
        x[4] ^= rotl32(x[7] + x[6], 13);   x[5] ^= rotl32(x[4] + x[7], 18);
        x[11] ^= rotl32(x[10] + x[9], 7);  x[8] ^= rotl32(x[11] + x[10], 9);
        x[9] ^= rotl32(x[8] + x[11], 13);  x[10] ^= rotl32(x[9] + x[8], 18);
        x[12] ^= rotl32(x[15] + x[14], 7); x[13] ^= rotl32(x[12] + x[15], 9);
        x[14] ^= rotl32(x[13] + x[12], 13); x[15] ^= rotl32(x[14] + x[13], 18);
    }
    for (int i = 0; i < 16; ++i) b[i] += x[i];
}

void block_mix(const std::uint32_t* in, std::uint32_t* out, std::size_t r) noexcept {
    std::uint32_t x[16];
    std::memcpy(x, in + (2 * r - 1) * 16, sizeof(x));
    for (std::size_t i = 0; i < 2 * r; ++i) {
        for (int k = 0; k < 16; ++k) x[k] ^= in[i * 16 + k];
        salsa20_8(x);
        std::uint32_t* dest = out + ((i & 1) ? (r + i / 2) : (i / 2)) * 16;
        std::memcpy(dest, x, sizeof(x));
    }
}

void ro_mix(std::uint8_t* b, std::size_t r, std::uint64_t n, std::uint32_t* v, std::uint32_t* xy) noexcept {
    const std::size_t words = 32 * r;
    std::uint32_t* x = xy;
    std::uint32_t* y = xy + words;
    for (std::size_t k = 0; k < words; ++k) {
        const std::uint8_t* p = b + 4 * k;
        x[k] = std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
    }
    for (std::uint64_t i = 0; i < n; ++i) {
        std::memcpy(v + i * words, x, words * sizeof(std::uint32_t));
        block_mix(x, y, r);
        std::swap(x, y);
    }
    for (std::uint64_t i = 0; i < n; ++i) {
        const std::uint64_t j = (std::uint64_t(x[(2 * r - 1) * 16]) | (std::uint64_t(x[(2 * r - 1) * 16 + 1]) << 32)) & (n - 1);
        const std::uint32_t* vj = v + j * words;
        for (std::size_t k = 0; k < words; ++k) x[k] ^= vj[k];
        block_mix(x, y, r);
        std::swap(x, y);
    }
    for (std::size_t k = 0; k < words; ++k) {
        std::uint8_t* p = b + 4 * k;
        p[0] = std::uint8_t(x[k]);
        p[1] = std::uint8_t(x[k] >> 8);
        p[2] = std::uint8_t(x[k] >> 16);
        p[3] = std::uint8_t(x[k] >> 24);
    }
}

bool read_number(const std::string& s, std::size_t& at, std::uint32_t& out) {
    const std::size_t begin = at;
    std::uint64_t v = 0;
    while (at < s.size() && s[at] >= '0' && s[at] <= '9') {
        v = v * 10 + std::uint64_t(s[at] - '0');
        if (v > 0xFFFFFFFFULL) return false;
        ++at;
    }
    if (at == begin || (at - begin > 1 && s[begin] == '0')) return false;
    out = std::uint32_t(v);
    return true;
}

bool expect(const std::string& s, std::size_t& at, const char* text) {
    const std::size_t n = std::strlen(text);
    if (s.compare(at, n, text) != 0) return false;
    at += n;
    return true;
}

bool unpadded_decode(const std::string& text, std::vector<std::uint8_t>& out) {
    if (text.empty() || text.size() % 4 == 1 || text.find('=') != std::string::npos) return false;
    std::string padded = text;
    while (padded.size() % 4) padded += '=';
    return base64_decode(padded, out);
}

void check_params(std::uint64_t cost, std::uint32_t block_size, std::uint32_t parallelism, std::size_t length) {
    if (cost < 2 || (cost & (cost - 1)) != 0) throw std::invalid_argument("scrypt: the cost (N) has to be a power of 2 above 1");
    if (block_size == 0 || parallelism == 0) throw std::invalid_argument("scrypt: the block size (r) and parallelism (p) have to be at least 1");
    if (std::uint64_t(block_size) * parallelism >= (1ULL << 30)) throw std::invalid_argument("scrypt: block size (r) times parallelism (p) has to be below 2^30");
    if (length == 0 || length > 0xFFFFFFFFULL) throw std::invalid_argument("scrypt: the length has to be from 1 to 4294967295 bytes");
    if (cost > (std::numeric_limits<std::size_t>::max() / 128) / block_size) throw std::invalid_argument("scrypt: the cost (N) and block size (r) need more memory than this computer can address");
    if (block_size < 4 && cost >= (1ULL << (16 * block_size))) throw std::invalid_argument("scrypt: the cost (N) has to be below 2^(16 r)");
}

} // namespace

std::vector<std::uint8_t> scrypt(const void* password, std::size_t password_size, const void* salt, std::size_t salt_size, std::uint64_t cost, std::uint32_t block_size, std::uint32_t parallelism, std::size_t length) {
    check_params(cost, block_size, parallelism, length);
    const std::size_t r = block_size;
    const std::size_t chunk = 128 * r;
    std::vector<std::uint8_t> b = pbkdf2<SHA256>(password, password_size, salt, salt_size, 1, chunk * parallelism);
    std::vector<std::uint32_t> v(static_cast<std::size_t>(cost) * 32 * r);
    std::vector<std::uint32_t> xy(64 * r);
    for (std::uint32_t i = 0; i < parallelism; ++i) ro_mix(b.data() + i * chunk, r, cost, v.data(), xy.data());
    std::vector<std::uint8_t> out = pbkdf2<SHA256>(password, password_size, b.data(), b.size(), 1, length);
    secure_zero(v.data(), v.size() * sizeof(std::uint32_t));
    secure_zero(xy.data(), xy.size() * sizeof(std::uint32_t));
    secure_zero(b.data(), b.size());
    return out;
}

std::vector<std::uint8_t> scrypt(const std::string& password, const std::string& salt, std::uint64_t cost, std::uint32_t block_size, std::uint32_t parallelism, std::size_t length) {
    return scrypt(password.data(), password.size(), salt.data(), salt.size(), cost, block_size, parallelism, length);
}

std::string scrypt_encode(const ScryptParams& params, const std::vector<std::uint8_t>& salt, const std::vector<std::uint8_t>& hash) {
    return "$scrypt$ln=" + std::to_string(params.log_n) + ",r=" + std::to_string(params.block_size) + ",p=" + std::to_string(params.parallelism)
         + "$" + base64_encode(salt.data(), salt.size(), false) + "$" + base64_encode(hash.data(), hash.size(), false);
}

bool scrypt_decode(const std::string& encoded, ScryptParams& params, std::vector<std::uint8_t>& salt, std::vector<std::uint8_t>& hash) {
    std::size_t at = 0;
    ScryptParams p;
    if (!expect(encoded, at, "$scrypt$ln=") || !read_number(encoded, at, p.log_n)) return false;
    if (!expect(encoded, at, ",r=") || !read_number(encoded, at, p.block_size)) return false;
    if (!expect(encoded, at, ",p=") || !read_number(encoded, at, p.parallelism)) return false;
    if (!expect(encoded, at, "$")) return false;
    const std::size_t dollar = encoded.find('$', at);
    if (dollar == std::string::npos) return false;
    std::vector<std::uint8_t> s;
    std::vector<std::uint8_t> h;
    if (!unpadded_decode(encoded.substr(at, dollar - at), s) || !unpadded_decode(encoded.substr(dollar + 1), h)) return false;
    if (p.log_n < 1 || p.log_n > 63 || p.block_size < 1 || p.parallelism < 1 || s.size() < 8 || h.size() < 16) return false;
    if (std::uint64_t(p.block_size) * p.parallelism >= (1ULL << 30)) return false;
    p.salt_length = std::uint32_t(s.size());
    p.hash_length = std::uint32_t(h.size());
    params = p;
    salt = s;
    hash = h;
    return true;
}

bool is_scrypt_hash(const std::string& encoded) {
    ScryptParams p;
    std::vector<std::uint8_t> salt;
    std::vector<std::uint8_t> hash;
    return scrypt_decode(encoded, p, salt, hash);
}

std::string scrypt_hash(const std::string& password, const ScryptParams& params) {
    if (params.log_n < 1 || params.log_n > 63) throw std::invalid_argument("scrypt: log_n has to be from 1 to 63");
    if (params.salt_length < 8 || params.salt_length > 1024) throw std::invalid_argument("scrypt: the salt length has to be from 8 to 1024 bytes");
    if (params.hash_length < 16 || params.hash_length > 1024) throw std::invalid_argument("scrypt: the hash length has to be from 16 to 1024 bytes");
    std::vector<std::uint8_t> salt(params.salt_length);
    random_bytes(salt.data(), salt.size());
    std::vector<std::uint8_t> hash = scrypt(password.data(), password.size(), salt.data(), salt.size(), params.cost(), params.block_size, params.parallelism, params.hash_length);
    std::string out = scrypt_encode(params, salt, hash);
    secure_zero(hash.data(), hash.size());
    secure_zero(salt.data(), salt.size());
    return out;
}

bool scrypt_verify(const std::string& password, const std::string& encoded) {
    ScryptParams p;
    std::vector<std::uint8_t> salt;
    std::vector<std::uint8_t> expected;
    if (!scrypt_decode(encoded, p, salt, expected)) return false;
    if (p.log_n > 30 || p.parallelism > scrypt_verify_parallelism_limit || p.memory_bytes() > scrypt_verify_memory_limit || salt.size() > 1024 || expected.size() > 1024) return false;
    std::vector<std::uint8_t> got;
    try {
        got = scrypt(password.data(), password.size(), salt.data(), salt.size(), p.cost(), p.block_size, p.parallelism, expected.size());
    } catch (const std::invalid_argument&) {
        return false;
    }
    const bool same = got.size() == expected.size() && secure_compare(got.data(), expected.data(), got.size());
    secure_zero(got.data(), got.size());
    return same;
}

bool scrypt_needs_rehash(const std::string& encoded, const ScryptParams& params) {
    ScryptParams p;
    std::vector<std::uint8_t> salt;
    std::vector<std::uint8_t> hash;
    if (!scrypt_decode(encoded, p, salt, hash)) return true;
    return p.log_n < params.log_n || p.block_size < params.block_size || p.parallelism < params.parallelism || p.hash_length < params.hash_length || p.salt_length < params.salt_length;
}

} // namespace crypto
} // namespace fizmo
