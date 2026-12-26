#pragma once
// AAC-LC encoding and small MP4/M4A helpers (in memory, no persistent cache).
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace criweb::aac {

inline bool supported_rate(uint32_t rate) {
    switch (rate) {
    case 96000: case 88200: case 64000: case 48000: case 44100: case 32000:
    case 24000: case 22050: case 16000: case 12000: case 11025: case 8000:
        return true;
    default:
        return false;
    }
}

inline bool supported(uint32_t rate, uint32_t channels) {
    return channels >= 1 && channels <= 2 && supported_rate(rate);
}

inline uint32_t max_bitrate(uint32_t sample_rate, uint32_t channels) {
    const uint64_t cap = std::min<uint64_t>(160000ull * channels, 6ull * sample_rate * channels);
    return static_cast<uint32_t>(cap);
}

inline uint32_t default_bitrate(uint32_t sample_rate, uint32_t channels) {
    const uint32_t wanted = channels <= 1 ? 64000u : 128000u;
    return std::min(wanted, max_bitrate(sample_rate, channels));
}

// vo-aacenc MDCT/switching delay; MP4 edit lists trim these priming samples.
inline constexpr uint32_t encoder_delay = 1600;

inline uint64_t frames_for(uint64_t samples) {
    return (samples + encoder_delay + 1023) / 1024;
}

// Samples represented by the final AAC access unit (1..1024) once the
// priming samples are accounted for.
inline uint32_t last_frame_duration(uint64_t samples) {
    if (!samples) return 0;
    const uint64_t covered = (frames_for(samples) - 1) * 1024;
    return static_cast<uint32_t>(std::min<uint64_t>(1024, samples + encoder_delay - covered));
}

// Raw AAC-LC encoder: exactly 1024 interleaved int16 samples per channel in,
// one raw AAC access unit (no ADTS header) out.
class Encoder {
public:
    Encoder(uint32_t sample_rate, uint32_t channels, uint32_t bitrate);
    ~Encoder();
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    Encoder(Encoder&&) noexcept;
    Encoder& operator=(Encoder&&) noexcept;

    std::string encode(const int16_t* pcm);
    uint32_t bitrate() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// MP4 sample entry ("mp4a" + "esds") for an AAC-LC track.
std::string mp4a_entry(uint32_t sample_rate, uint32_t channels, uint32_t bitrate);

// Regular (non-fragmented, fast-start) M4A file with one AAC-LC track.
// frames are raw access units, each decoding 1024 samples/channel; the edit list
// trims encoder_delay priming samples and the padding after total_samples.
std::string build_m4a(uint32_t sample_rate, uint32_t channels, uint32_t bitrate,
                      uint64_t total_samples, const std::vector<std::string>& frames);

} // namespace criweb::aac
