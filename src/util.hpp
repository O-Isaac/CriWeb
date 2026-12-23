#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>

namespace criweb {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct KeyError : Error {
    using Error::Error;
};

inline void put(std::string& s, uint64_t value, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) s.push_back(static_cast<char>(value >> (8 * i)));
}
inline std::string be(uint64_t value, int bytes) {
    std::string s;
    put(s, value, bytes);
    return s;
}

} // namespace criweb
