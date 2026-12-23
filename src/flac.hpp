#pragma once
// 16-bit FLAC encoder: fixed predictors + Rice coding. Lossless and fast.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "util.hpp"

namespace criweb::flac {

inline constexpr uint32_t block_size = 4096;

class BitWriter {
public:
    std::string& out;
    uint64_t acc = 0;
    int bits = 0;
    void put(uint32_t v, int n) {
        acc = (acc << n) | (v & ((uint64_t{1} << n) - 1));
        bits += n;
        while (bits >= 8) { bits -= 8; out.push_back(char(acc >> bits)); }
    }
    void flush() { if (bits) put(0, 8 - bits); }
};

inline uint8_t crc8(const char* p, size_t n) {
    uint8_t c = 0;
    while (n--) {
        c ^= uint8_t(*p++);
        for (int i = 0; i < 8; ++i) c = c & 0x80 ? uint8_t(c << 1) ^ 0x07 : uint8_t(c << 1);
    }
    return c;
}

inline uint16_t crc16(const char* p, size_t n) {
    static const auto table = [] {
        std::array<uint16_t, 256> t{};
        for (int i = 0; i < 256; ++i) {
            uint16_t c = uint16_t(i << 8);
            for (int b = 0; b < 8; ++b) c = c & 0x8000 ? uint16_t(c << 1) ^ 0x8005 : uint16_t(c << 1);
            t[i] = c;
        }
        return t;
    }();
    uint16_t c = 0;
    while (n--) c = uint16_t(c << 8) ^ table[(c >> 8) ^ uint8_t(*p++)];
    return c;
}

inline std::string streaminfo(uint32_t rate, uint32_t channels, uint64_t total) {
    std::string s;
    criweb::put(s, block_size, 2);
    criweb::put(s, block_size, 2);
    criweb::put(s, 0, 6);
    criweb::put(s, (uint64_t(rate) << 44) | (uint64_t(channels - 1) << 41) | (uint64_t(15) << 36) | total, 8);
    s.append(16, '\0');  // unknown MD5
    return s;
}

inline void subframe(BitWriter& w, const int16_t* pcm, uint32_t n, uint32_t stride) {
    std::vector<int32_t> x(n), res(n), best(n);
    for (uint32_t i = 0; i < n; ++i) x[i] = pcm[size_t(i) * stride];

    int order = 0;
    uint64_t best_sum = ~0ull;
    res = x;
    for (int o = 0; o <= 4 && uint32_t(o) < n; ++o) {
        uint64_t sum = 0;
        for (uint32_t i = 4; i < n; ++i) sum += std::abs(res[i]);
        if (sum < best_sum) { best_sum = sum; order = o; best = res; }
        for (uint32_t i = n - 1; i > uint32_t(o); --i) res[i] -= res[i - 1];  // next difference
    }

    const uint64_t mean = best_sum / std::max<uint32_t>(n, 1);
    int k = 0;
    while (k < 14 && (uint64_t{1} << k) < mean) ++k;

    w.put(0x10 | (order << 1), 8);  // FIXED subframe
    for (int i = 0; i < order; ++i) w.put(uint32_t(x[i]), 16);
    w.put(0, 2);  // 4-bit Rice parameters
    w.put(0, 4);  // single partition
    w.put(k, 4);
    for (uint32_t i = order; i < n; ++i) {
        const uint32_t u = (uint32_t(best[i]) << 1) ^ uint32_t(best[i] >> 31);
        uint32_t q = u >> k;
        while (q >= 32) { w.put(0, 32); q -= 32; }
        w.put(1, int(q) + 1);
        if (k) w.put(u, k);
    }
}

inline std::string frame(const int16_t* pcm, uint32_t n, uint32_t channels, uint32_t number) {
    std::string f{char(0xFF), char(0xF8), char(0x70), char(((channels - 1) << 4) | 0x08)};
    if (number < 0x80) {
        f.push_back(char(number));
    } else {  // frame number encoded like UTF-8
        int extra = 1;
        while (number >> (6 + 5 * extra)) ++extra;
        f.push_back(char((0xFF << (7 - extra)) | (number >> (6 * extra))));
        for (int i = extra - 1; i >= 0; --i) f.push_back(char(0x80 | ((number >> (6 * i)) & 0x3F)));
    }
    criweb::put(f, n - 1, 2);
    f.push_back(char(crc8(f.data(), f.size())));
    BitWriter w{f};
    for (uint32_t c = 0; c < channels; ++c) subframe(w, pcm + c, n, channels);
    w.flush();
    criweb::put(f, crc16(f.data(), f.size()), 2);
    return f;
}

} // namespace criweb::flac
