#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include "sensitive_memory.h"

#pragma comment(lib, "bcrypt.lib")

namespace nthcrypto {

constexpr auto kMaxUlong = static_cast<std::size_t>((std::numeric_limits<ULONG>::max)());

constexpr std::size_t kKeyBytes = 32;
constexpr std::size_t kSaltBytes = 16;
constexpr std::size_t kNonceBytes = 12;
constexpr std::size_t kTagBytes = 16;
constexpr std::size_t kHmacBytes = 32;
constexpr std::uint32_t kDefaultPbkdf2Iterations = 600000;

using Key = std::array<std::uint8_t, kKeyBytes>;
using Salt = std::array<std::uint8_t, kSaltBytes>;
using Nonce = std::array<std::uint8_t, kNonceBytes>;
using Tag = std::array<std::uint8_t, kTagBytes>;
using Hmac = std::array<std::uint8_t, kHmacBytes>;

template<class T> void Wipe(T& value) {
    if (!value.empty()) SecureZeroMemory(value.data(), value.size());
}

inline bool Random(void* destination, std::size_t bytes) {
    return bytes <= kMaxUlong && BCryptGenRandom(nullptr,
        static_cast<PUCHAR>(destination), static_cast<ULONG>(bytes),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}

inline bool DeriveKey(const nthmem::Bytes& password,
                      const Salt& salt, std::uint32_t iterations, Key& key) {
    if (password.empty() || !iterations || password.size() > kMaxUlong) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    const auto opened = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
        nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (opened < 0) return false;
    const auto status = BCryptDeriveKeyPBKDF2(algorithm,
        const_cast<PUCHAR>(password.data()), static_cast<ULONG>(password.size()),
        const_cast<PUCHAR>(salt.data()), static_cast<ULONG>(salt.size()),
        iterations, key.data(), static_cast<ULONG>(key.size()), 0);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return status >= 0;
}

inline bool AesGcm(const Key& key, const Nonce& nonce,
                   const std::uint8_t* associated, std::size_t associatedBytes,
                   const std::uint8_t* input, std::size_t inputBytes,
                   nthmem::Bytes& output, Tag& tag, bool encrypt, bool* tagMismatch = nullptr) {
    if (associatedBytes > kMaxUlong || inputBytes > kMaxUlong) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE keyHandle = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0)
        return false;
    const wchar_t mode[] = BCRYPT_CHAIN_MODE_GCM;
    if (BCryptSetProperty(algorithm, BCRYPT_CHAINING_MODE,
            reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)), sizeof(mode), 0) < 0 ||
        BCryptGenerateSymmetricKey(algorithm, &keyHandle, nullptr, 0,
            const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0) < 0) {
        if (keyHandle) BCryptDestroyKey(keyHandle);
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return false;
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info{};
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(nonce.data());
    info.cbNonce = static_cast<ULONG>(nonce.size());
    info.pbAuthData = associatedBytes ? const_cast<PUCHAR>(associated) : nullptr;
    info.cbAuthData = static_cast<ULONG>(associatedBytes);
    info.pbTag = tag.data();
    info.cbTag = static_cast<ULONG>(tag.size());
    output.assign(inputBytes, 0);
    ULONG completed = 0;
    const auto status = encrypt ?
        BCryptEncrypt(keyHandle, inputBytes ? const_cast<PUCHAR>(input) : nullptr,
            static_cast<ULONG>(inputBytes), &info, nullptr, 0,
            output.empty() ? nullptr : output.data(), static_cast<ULONG>(output.size()),
            &completed, 0) :
        BCryptDecrypt(keyHandle, inputBytes ? const_cast<PUCHAR>(input) : nullptr,
            static_cast<ULONG>(inputBytes), &info, nullptr, 0,
            output.empty() ? nullptr : output.data(), static_cast<ULONG>(output.size()),
            &completed, 0);
    BCryptDestroyKey(keyHandle);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (tagMismatch) *tagMismatch = static_cast<ULONG>(status) == 0xC000A002u; // STATUS_AUTH_TAG_MISMATCH
    if (status < 0 || completed != inputBytes) {
        Wipe(output);
        output.clear();
        return false;
    }
    return true;
}

inline bool Encrypt(const Key& key, const Nonce& nonce,
                    const nthmem::Bytes& plain,
                    const nthmem::Bytes& associated,
                    nthmem::Bytes& cipher, Tag& tag) {
    tag.fill(0);
    return AesGcm(key, nonce, associated.data(), associated.size(),
        plain.data(), plain.size(), cipher, tag, true);
}

inline bool Decrypt(const Key& key, const Nonce& nonce,
                    const nthmem::Bytes& cipher,
                    const nthmem::Bytes& associated,
                    const Tag& expectedTag, nthmem::Bytes& plain, bool* tagMismatch = nullptr) {
    auto tag = expectedTag;
    const bool result = AesGcm(key, nonce, associated.data(), associated.size(),
        cipher.data(), cipher.size(), plain, tag, false, tagMismatch);
    Wipe(tag);
    return result;
}

inline bool ComputeHmac(const Key& key, const nthmem::Bytes& data,
                        Hmac& result) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (data.size() > kMaxUlong ||
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr,
            BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) return false;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0,
            const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()), 0) < 0 ||
        (!data.empty() && BCryptHashData(hash, const_cast<PUCHAR>(data.data()),
            static_cast<ULONG>(data.size()), 0) < 0) ||
        BCryptFinishHash(hash, result.data(), static_cast<ULONG>(result.size()), 0) < 0) {
        if (hash) BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return false;
    }
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return true;
}

inline bool ConstantTimeEqual(const void* left, const void* right, std::size_t bytes) {
    const auto* a = static_cast<const std::uint8_t*>(left);
    const auto* b = static_cast<const std::uint8_t*>(right);
    std::uint8_t difference{};
    for (std::size_t index = 0; index < bytes; ++index) difference |= a[index] ^ b[index];
    return difference == 0;
}

} // namespace nthcrypto
