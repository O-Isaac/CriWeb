#pragma once
// Added by CriWeb.
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <vector>

#include "hca_header.hpp"

namespace cricodecs::hca {

class StreamDecoder {
public:
    StreamDecoder(const HcaHeader& info, uint64_t keycode);
    ~StreamDecoder();
    /// Decodes one frame and appends its interleaved PCM to out.
    std::expected<void, std::string> decode(const uint8_t* frame, std::vector<int16_t>& out);

private:
    struct State;
    std::unique_ptr<State> m_state;
};

} // namespace cricodecs::hca
