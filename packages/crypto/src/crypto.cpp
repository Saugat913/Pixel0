#include "pixelzero/crypto/crypto.hpp"

#include <algorithm>
#include <cstring>
#include <random>

namespace pixelzero::crypto {

namespace {

constexpr uint32_t kSha256K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }
inline uint32_t rotl32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32 - n)); }

inline uint32_t load_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void chacha20_block(const Key256& key, const Nonce96& nonce, uint32_t counter, uint8_t out[64]) {
    uint32_t state[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        load_le32(key.data() + 0),  load_le32(key.data() + 4),
        load_le32(key.data() + 8),  load_le32(key.data() + 12),
        load_le32(key.data() + 16), load_le32(key.data() + 20),
        load_le32(key.data() + 24), load_le32(key.data() + 28),
        counter,
        load_le32(nonce.data() + 0), load_le32(nonce.data() + 4), load_le32(nonce.data() + 8)
    };
    uint32_t x[16];
    std::memcpy(x, state, sizeof(x));

    auto qr = [&](int a, int b, int c, int d) {
        x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 16);
        x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 12);
        x[a] += x[b]; x[d] = rotl32(x[d] ^ x[a], 8);
        x[c] += x[d]; x[b] = rotl32(x[b] ^ x[c], 7);
    };

    for (int i = 0; i < 10; ++i) {
        qr(0, 4, 8, 12); qr(1, 5, 9, 13); qr(2, 6, 10, 14); qr(3, 7, 11, 15);
        qr(0, 5, 10, 15); qr(1, 6, 11, 12); qr(2, 7, 8, 13); qr(3, 4, 9, 14);
    }
    for (int i = 0; i < 16; ++i) {
        uint32_t v = x[i] + state[i];
        out[i*4+0] = static_cast<uint8_t>(v & 0xFF);
        out[i*4+1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        out[i*4+2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        out[i*4+3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    }
}

void chacha20_xor(const Key256& key, const Nonce96& nonce, uint32_t counter,
                  std::span<const uint8_t> in, std::vector<uint8_t>& out) {
    out.resize(in.size());
    uint8_t block[64];
    size_t off = 0;
    while (off < in.size()) {
        chacha20_block(key, nonce, counter++, block);
        size_t chunk = std::min<size_t>(64, in.size() - off);
        for (size_t i = 0; i < chunk; ++i) {
            out[off + i] = in[off + i] ^ block[i];
        }
        off += chunk;
    }
}

AuthTag128 compute_aead_tag(const Key256& key, const Nonce96& nonce,
                            std::span<const uint8_t> ciphertext,
                            std::span<const uint8_t> aad) {
    uint8_t mac_key_block[64];
    chacha20_block(key, nonce, 0, mac_key_block);
    std::vector<uint8_t> mac_input;
    mac_input.reserve(aad.size() + ciphertext.size() + 16);
    mac_input.insert(mac_input.end(), aad.begin(), aad.end());
    mac_input.insert(mac_input.end(), ciphertext.begin(), ciphertext.end());
    uint64_t alen = aad.size(), clen = ciphertext.size();
    for (int i = 0; i < 8; ++i) mac_input.push_back(static_cast<uint8_t>((alen >> (i * 8)) & 0xFF));
    for (int i = 0; i < 8; ++i) mac_input.push_back(static_cast<uint8_t>((clen >> (i * 8)) & 0xFF));
    auto full = hmac_sha256(std::span<const uint8_t>(mac_key_block, 32), mac_input);
    AuthTag128 tag{};
    std::memcpy(tag.data(), full.data(), 16);
    return tag;
}

} // namespace

Sha256Digest sha256(std::span<const uint8_t> data) {
    uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };

    uint64_t bit_len = static_cast<uint64_t>(data.size()) * 8;
    std::vector<uint8_t> msg(data.begin(), data.end());
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0x00);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFF));

    for (size_t chunk = 0; chunk < msg.size(); chunk += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(msg[chunk + i*4 + 0]) << 24) |
                   (static_cast<uint32_t>(msg[chunk + i*4 + 1]) << 16) |
                   (static_cast<uint32_t>(msg[chunk + i*4 + 2]) << 8)  |
                   (static_cast<uint32_t>(msg[chunk + i*4 + 3]));
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0], b=h[1], c=h[2], d=h[3], e=h[4], f=h[5], g=h[6], hh=h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = hh + S1 + ch + kSha256K[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }

    Sha256Digest out{};
    for (int i = 0; i < 8; ++i) {
        out[i*4+0] = static_cast<uint8_t>((h[i] >> 24) & 0xFF);
        out[i*4+1] = static_cast<uint8_t>((h[i] >> 16) & 0xFF);
        out[i*4+2] = static_cast<uint8_t>((h[i] >> 8) & 0xFF);
        out[i*4+3] = static_cast<uint8_t>(h[i] & 0xFF);
    }
    return out;
}

std::string to_hex(std::span<const uint8_t> data) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s;
    s.reserve(data.size() * 2);
    for (uint8_t b : data) {
        s.push_back(kHex[b >> 4]);
        s.push_back(kHex[b & 0x0F]);
    }
    return s;
}

Sha256Digest hmac_sha256(std::span<const uint8_t> key, std::span<const uint8_t> message) {
    std::array<uint8_t, 64> kblock{};
    if (key.size() > 64) {
        auto kh = sha256(key);
        std::memcpy(kblock.data(), kh.data(), 32);
    } else {
        std::memcpy(kblock.data(), key.data(), key.size());
    }
    std::vector<uint8_t> inner(64 + message.size());
    std::vector<uint8_t> outer(64 + 32);
    for (size_t i = 0; i < 64; ++i) {
        inner[i] = kblock[i] ^ 0x36;
        outer[i] = kblock[i] ^ 0x5C;
    }
    std::memcpy(inner.data() + 64, message.data(), message.size());
    auto ihash = sha256(inner);
    std::memcpy(outer.data() + 64, ihash.data(), 32);
    return sha256(outer);
}

std::vector<uint8_t> hkdf_sha256(std::span<const uint8_t> ikm,
                                 std::span<const uint8_t> salt,
                                 std::span<const uint8_t> info,
                                 size_t length) {
    std::array<uint8_t, 32> zero_salt{};
    auto prk = hmac_sha256(salt.empty() ? std::span<const uint8_t>(zero_salt) : salt, ikm);
    std::vector<uint8_t> okm;
    okm.reserve(length);
    std::vector<uint8_t> prev;
    uint8_t counter = 1;
    while (okm.size() < length) {
        std::vector<uint8_t> input = prev;
        input.insert(input.end(), info.begin(), info.end());
        input.push_back(counter++);
        auto t = hmac_sha256(prk, input);
        prev.assign(t.begin(), t.end());
        size_t take = std::min<size_t>(t.size(), length - okm.size());
        okm.insert(okm.end(), t.begin(), t.begin() + static_cast<ptrdiff_t>(take));
    }
    return okm;
}

std::vector<uint8_t> pbkdf2_hmac_sha256(std::span<const uint8_t> password,
                                        std::span<const uint8_t> salt,
                                        uint32_t iterations,
                                        size_t dk_len) {
    std::vector<uint8_t> dk;
    dk.reserve(dk_len);
    uint32_t block_idx = 1;
    while (dk.size() < dk_len) {
        std::vector<uint8_t> sb(salt.begin(), salt.end());
        sb.push_back(static_cast<uint8_t>((block_idx >> 24) & 0xFF));
        sb.push_back(static_cast<uint8_t>((block_idx >> 16) & 0xFF));
        sb.push_back(static_cast<uint8_t>((block_idx >> 8) & 0xFF));
        sb.push_back(static_cast<uint8_t>(block_idx & 0xFF));
        auto u = hmac_sha256(password, sb);
        auto t = u;
        for (uint32_t it = 1; it < iterations; ++it) {
            u = hmac_sha256(password, u);
            for (size_t j = 0; j < 32; ++j) t[j] ^= u[j];
        }
        size_t take = std::min<size_t>(32, dk_len - dk.size());
        dk.insert(dk.end(), t.begin(), t.begin() + static_cast<ptrdiff_t>(take));
        ++block_idx;
    }
    return dk;
}

std::vector<uint8_t> random_bytes(size_t count) {
    std::random_device rd;
    std::vector<uint8_t> out(count);
    for (size_t i = 0; i < count; ++i) {
        out[i] = static_cast<uint8_t>(rd() & 0xFF);
    }
    return out;
}

AeadCiphertext aead_encrypt(const Key256& key, const Nonce96& nonce,
                            std::span<const uint8_t> plaintext,
                            std::span<const uint8_t> aad) {
    AeadCiphertext res;
    chacha20_xor(key, nonce, 1, plaintext, res.ciphertext);
    res.tag = compute_aead_tag(key, nonce, res.ciphertext, aad);
    return res;
}

Result<std::vector<uint8_t>> aead_decrypt(const Key256& key, const Nonce96& nonce,
                                          std::span<const uint8_t> ciphertext,
                                          const AuthTag128& tag,
                                          std::span<const uint8_t> aad) {
    auto expected = compute_aead_tag(key, nonce, ciphertext, aad);
    uint8_t diff = 0;
    for (size_t i = 0; i < 16; ++i) diff |= (expected[i] ^ tag[i]);
    if (diff != 0) {
        return Err<std::vector<uint8_t>>(Status::Error(ErrorDomain::Crypto, 1, "AEAD authentication tag mismatch"));
    }
    std::vector<uint8_t> plain;
    chacha20_xor(key, nonce, 1, ciphertext, plain);
    return plain;
}

} // namespace pixelzero::crypto
