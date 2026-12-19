#pragma once
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>
namespace gb::detail {
using Bytes=std::vector<std::uint8_t>;
inline constexpr std::size_t fileLimit=32u*1024u*1024u;
struct Writer {
    Bytes out;
    template<class... Ts> void operator()(Ts const&... v) { (one(v),...); }
    void one(bool v) { out.push_back(v?1:0); }
    template<class T> requires (std::is_integral_v<T> && !std::is_same_v<T,bool>)
    void one(T v) {
        using U=std::make_unsigned_t<T>;
        auto b=std::bit_cast<U>(v);
        for(unsigned i=0; i<sizeof(T); ++i) out.push_back(static_cast<std::uint8_t>(b>>(i*8)));
    }
    template<class T> requires std::is_enum_v<T>
    void one(T v) { one(static_cast<std::underlying_type_t<T>>(v)); }
    template<class T,std::size_t N> void one(std::array<T,N> const& a) { for(auto const& v:a) one(v); }
    template<class T,std::size_t N> void one(T const(&a)[N]) { for(auto const& v:a) one(v); }
    template<class T> void one(std::vector<T> const& a) {
        if(a.size()>fileLimit) throw std::runtime_error("state vector too long");
        one(static_cast<std::uint32_t>(a.size()));
        for(auto const& v:a) one(v);
    }
};
struct Reader {
    std::span<const std::uint8_t> data;
    std::size_t pos{};
    template<class... Ts> void operator()(Ts&... v) { (one(v),...); }
    void one(bool& v) { std::uint8_t b{}; one(b); if(b>1) throw std::runtime_error("invalid boolean"); v=b!=0; }
    template<class T> requires (std::is_integral_v<T> && !std::is_same_v<T,bool>)
    void one(T& v) {
        if(data.size()-pos<sizeof(T)) throw std::runtime_error("truncated state");
        std::uint64_t b=0;
        for(unsigned i=0;i<sizeof(T);++i) b|=static_cast<std::uint64_t>(data[pos++])<<(i*8);
        v=std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(b));
    }
    template<class T> requires std::is_enum_v<T>
    void one(T& v) { std::underlying_type_t<T> x{}; one(x); v=static_cast<T>(x); }
    template<class T,std::size_t N> void one(std::array<T,N>& a) { for(auto& v:a) one(v); }
    template<class T,std::size_t N> void one(T (&a)[N]) { for(auto& v:a) one(v); }
    template<class T> void one(std::vector<T>& a) {
        std::uint32_t size{}; one(size);
        if(size>fileLimit || size>data.size()-pos) throw std::runtime_error("invalid state vector length");
        a.resize(size); for(auto& v:a) one(v);
    }
};
}
