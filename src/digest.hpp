#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#else
#include <openssl/evp.h>
#endif
namespace gb::detail {
using Digest=std::array<std::uint8_t,32>;
inline Digest digest(std::span<const std::uint8_t> data) {
    Digest d{};
#ifdef __APPLE__
    if (!CC_SHA256(data.data(),static_cast<CC_LONG>(data.size()),d.data()))
        throw std::runtime_error("SHA-256 unavailable");
#else
    unsigned n=0;
    if(EVP_Digest(data.data(),data.size(),d.data(),&n,EVP_sha256(),nullptr)!=1 || n!=d.size())
        throw std::runtime_error("SHA-256 unavailable");
#endif
    return d;
}
inline std::string toHex(Digest const& d) {
    const char* hex="0123456789abcdef";
    std::string out; out.reserve(64);
    for(auto b:d) { out+=hex[b>>4]; out+=hex[b&15]; }
    return out;
}
}
