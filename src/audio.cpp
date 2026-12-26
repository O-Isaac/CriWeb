// CriWeb audio: in-memory CPK -> AWB -> HCA/ADX -> streamed 16-bit PCM WAV.
#include <nanobind/stl/string.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "adx/adx_codec.hpp"
#include "awb/awb_container.hpp"
#include "cpk/cpk_container.hpp"
#include "hca/criweb_hca.hpp"
#include "hca/hca_reader.hpp"

#include "aac.hpp"
#include "audio.hpp"

namespace nb = nanobind;
namespace hca = cricodecs::hca;
namespace adx = cricodecs::adx;
namespace awb = cricodecs::awb;
namespace cpk = cricodecs::cpk;

namespace criweb {
namespace {

struct AudioError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct InvalidCpk : AudioError { using AudioError::AudioError; };
struct MissingAwb : AudioError { using AudioError::AudioError; };
struct NoTracks : AudioError { using AudioError::AudioError; };
struct UnsupportedCodec : AudioError { using AudioError::AudioError; };
struct IncompatibleTracks : AudioError { using AudioError::AudioError; };
struct Decryption : AudioError { using AudioError::AudioError; };

constexpr size_t wav_header_size = 44;
constexpr size_t key_probe_frames = 64;

struct Track {
    size_t offset = 0, size = 0;  // inside the AWB
    bool is_hca = false;
    uint32_t channels = 0, rate = 0;
    uint64_t samples = 0;  // per channel
    hca::HcaHeader header{};
};

void put_le(std::string& s, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) s.push_back(static_cast<char>(value >> (8 * i)));
}

// Extracts the only .awb entry of the CPK (decompressing CRILAYLA when needed).
std::vector<uint8_t> extract_awb(std::span<const uint8_t> data) {
    if (data.size() < 16 || std::memcmp(data.data(), "CPK ", 4) != 0)
        throw InvalidCpk("Not a CPK file (missing 'CPK ' header)");
    try {
        auto archive = cpk::Cpk::load(data);
        if (!archive) throw InvalidCpk("Invalid CPK: " + archive.error());
        for (size_t i = 0; i < archive->file_count(); ++i) {
            const auto* entry = archive->try_file(i);
            if (!entry) continue;
            auto name = entry->full_path().extension().string();
            std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            // banks stored without file names are recognised by their signature
            if (!name.empty() && name != ".awb") continue;
            auto bytes = archive->file_bytes(i);
            if (!bytes) throw InvalidCpk("Invalid CPK entry: " + bytes.error());
            const bool afs2 = bytes->size() >= 4 && std::memcmp(bytes->data(), "AFS2", 4) == 0;
            if (afs2) return std::move(*bytes);
            if (name == ".awb") throw NoTracks("The .awb entry is not an AFS2 bank");
        }
    } catch (const AudioError&) {
        throw;
    } catch (const std::exception& e) {
        throw InvalidCpk(std::string("Invalid CPK: ") + e.what());
    }
    throw MissingAwb("The CPK contains no AWB bank");
}

class AudioStream {
public:
    AudioStream(nb::bytes content, uint64_t key, size_t chunk_size,
                std::string format = "auto", uint32_t bitrate = 0)
        : m_key(key), m_chunk(chunk_size), m_format(std::move(format)), m_bitrate(bitrate) {
        std::ranges::transform(m_format, m_format.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (m_format == "mp4" || m_format == "aac") m_format = "m4a";
        if (m_format != "auto" && m_format != "m4a" && m_format != "wav")
            throw nb::value_error("format must be 'auto', 'm4a' (or 'aac') or 'wav'");
        if (m_chunk < wav_header_size) throw nb::value_error("chunk_size must be at least 44 bytes");
        const std::span<const uint8_t> data(reinterpret_cast<const uint8_t*>(content.c_str()), content.size());
        {
            nb::gil_scoped_release release;
            m_awb = extract_awb(data);  // the input is not needed after this
            open_tracks();
        }
        const bool aac = aac::supported(m_rate, m_channels);
        if (m_format == "auto") m_format = aac ? "m4a" : "wav";
        if (m_format == "m4a") {
            if (!aac)
                throw UnsupportedCodec("AAC output supports 1-2 channels and standard sample rates; use format='wav'");
            const uint32_t bitrate = m_bitrate ? m_bitrate : aac::default_bitrate(m_rate, m_channels);
            if (bitrate < 4000 * m_channels || bitrate > aac::max_bitrate(m_rate, m_channels))
                throw nb::value_error("bitrate is out of range for the sample rate and channel count");
            try {
                nb::gil_scoped_release release;
                encode_aac(bitrate);
            } catch (const AudioError&) {
                throw;
            } catch (const std::exception& e) {
                throw UnsupportedCodec(std::string("AAC encoding failed: ") + e.what());
            }
        }
    }

    nb::bytes next() {
        if (m_encoded_mode) {
            if (m_encoded_pos >= m_encoded.size()) throw nb::stop_iteration();
            const size_t n = std::min(m_chunk, m_encoded.size() - m_encoded_pos);
            nb::bytes out(m_encoded.data() + m_encoded_pos, n);
            m_encoded_pos += n;
            return out;
        }
        std::string out;
        {
            nb::gil_scoped_release release;
            out = next_chunk();
        }
        if (out.empty()) throw nb::stop_iteration();
        return nb::bytes(out.data(), out.size());
    }

    uint64_t length() const { return m_encoded_mode ? m_encoded.size() : wav_header_size + m_data_size; }
    double duration() const { return double(m_samples) / m_rate; }
    uint32_t sample_rate() const { return m_rate; }
    uint32_t channels() const { return m_channels; }
    size_t tracks() const { return m_track_count; }
    const std::string& format() const { return m_format; }
    uint32_t bitrate() const { return m_encoded_mode ? m_encoded_bitrate : 0; }

private:
    std::span<const uint8_t> bytes_of(const Track& t) const {
        return std::span<const uint8_t>(m_awb).subspan(t.offset, t.size);
    }

    void open_tracks() {
        uint16_t subkey = 0;
        try {
            // moves no data: the container keeps its own copy only while parsing
            auto bank = awb::AwbContainer::load(std::span<const uint8_t>(m_awb));
            if (!bank) throw NoTracks("Invalid AWB: " + bank.error());
            if (!bank->file_count()) throw NoTracks("The AWB bank is empty");
            subkey = bank->subkey();
            m_subkey = subkey;
            for (uint32_t i = 0; i < bank->file_count(); ++i) {
                const auto& e = bank->entry(i);
                if (e.offset > m_awb.size() || e.size > m_awb.size() - e.offset || e.size < 8)
                    throw NoTracks("AWB track " + std::to_string(i) + " is empty or truncated");
                m_tracks.push_back(open_track(size_t(e.offset), size_t(e.size), i));
            }
        } catch (const AudioError&) {
            throw;
        } catch (const std::exception& e) {
            throw NoTracks(std::string("Invalid AWB: ") + e.what());
        }

        m_track_count = m_tracks.size();
        m_rate = m_tracks.front().rate;
        m_channels = m_tracks.front().channels;
        for (size_t i = 0; i < m_tracks.size(); ++i) {
            const auto& t = m_tracks[i];
            if (t.rate != m_rate || t.channels != m_channels)
                throw IncompatibleTracks("Track " + std::to_string(i) + " has a different sample rate or channel count");
            m_samples += t.samples;
        }
        if (!m_samples) throw NoTracks("The AWB bank has no decodable audio");
        m_data_size = m_samples * m_channels * 2;
        if (m_data_size > 0xFFFFFFFFull - 36) throw UnsupportedCodec("Audio is too large for the output file");
    }

    Track open_track(size_t offset, size_t size, uint32_t index) {
        Track t{offset, size};
        const auto data = bytes_of(t);
        const std::string where = "Track " + std::to_string(index) + ": ";
        if ((data[0] & 0x7F) == 'H' && (data[1] & 0x7F) == 'C' && (data[2] & 0x7F) == 'A') {
            const size_t header_size = size_t(data[6]) << 8 | data[7];
            if (header_size > size) throw UnsupportedCodec(where + "truncated HCA header");
            auto header = hca::detail::parse_header(data.first(header_size));
            if (!header) throw UnsupportedCodec(where + "invalid HCA header: " + header.error());
            t.is_hca = true;
            t.header = *header;
            t.channels = header->fmt.channel_count;
            t.rate = header->fmt.sample_rate;
            const auto frames = header->available_frame_count(size);
            if (header->codec.frame_size < 8 || frames < header->fmt.frame_count)
                throw UnsupportedCodec(where + "truncated HCA data");
            t.samples = header->sample_count_for_frames(frames);
            check_format(t, where);
            verify_key(t, where);
        } else if (data[0] == 0x80 && data[1] == 0x00) {
            adx::AdxDecoder decoder;
            if (!decoder.load(data) || decoder.is_ahx()) throw UnsupportedCodec(where + "unsupported ADX/AHX");
            const auto& h = decoder.header();
            if (data.size() > 19 && data[19] != 0) throw UnsupportedCodec(where + "encrypted ADX is not supported");
            t.channels = h.channels;
            t.rate = h.sample_rate;
            t.samples = h.sample_count;
            check_format(t, where);
            // bounds the allocation: a sample needs at least 3 bits of input
            if (t.samples > uint64_t(size) * 3) throw UnsupportedCodec(where + "implausible ADX length");
        } else {
            throw UnsupportedCodec(where + "unsupported codec (only HCA and ADX)");
        }
        return t;
    }

    static void check_format(const Track& t, const std::string& where) {
        if (t.channels < 1 || t.channels > 8 || t.rate < 1 || t.rate > 384000)
            throw UnsupportedCodec(where + "unsupported channel count or sample rate");
    }

    // Test-decodes frames spread over the track, so a wrong key fails before any output.
    void verify_key(const Track& t, const std::string& where) const {
        const auto type = t.header.cipher.type;
        if (type == 0) return;
        if (type == 56 && !m_key) throw Decryption(where + "the HCA audio is encrypted; pass the key");
        hca::StreamDecoder probe(t.header, m_key, m_subkey);
        const auto data = bytes_of(t);
        const size_t frames = t.header.fmt.frame_count, size = t.header.codec.frame_size;
        const size_t step = std::max<size_t>(1, frames / key_probe_frames);
        size_t tried = 0, bad = 0;
        for (size_t i = 0; i < frames; i += step, ++tried)
            bad += !probe.frame_is_clean(data.data() + t.header.file.header_size + i * size);
        if (bad * 10 > tried) throw Decryption(where + "wrong key (the HCA frames do not decrypt)");
    }

    void open_decoder(const Track& t) {
        if (t.is_hca) {
            m_decoder = std::make_unique<hca::StreamDecoder>(t.header, m_key, m_subkey);
            m_frame = 0;
        } else {
            adx::AdxDecoder decoder;
            m_pcm.resize(size_t(t.samples) * t.channels);
            if (!decoder.load(bytes_of(t)) || !decoder.decode_into(m_pcm))
                throw UnsupportedCodec("Could not decode an ADX track");
        }
        m_left = t.samples * t.channels;
    }

    // Appends more PCM of the current track to m_pcm.
    void refill() {
        if (!m_left && m_current < m_tracks.size()) {
            m_pcm.clear();
            m_pcm_pos = 0;
            open_decoder(m_tracks[m_current++]);
        }
        const auto& t = m_tracks[m_current - 1];
        if (t.is_hca && m_pcm_pos == m_pcm.size()) {
            m_pcm.clear();
            m_pcm_pos = 0;
            const size_t size = t.header.codec.frame_size;
            if (m_frame >= t.header.fmt.frame_count) throw UnsupportedCodec("HCA track ended early");
            const auto* frame = bytes_of(t).data() + t.header.file.header_size + m_frame++ * size;
            if (auto r = m_decoder->decode(frame, m_pcm); !r) throw UnsupportedCodec(r.error());
        }
    }

    // Reads interleaved int16 samples from the tracks in bank order.
    void read_values(int16_t* dst, size_t count) {
        while (count) {
            if (!m_left && m_current >= m_tracks.size())
                throw UnsupportedCodec("Truncated audio");
            refill();
            const size_t available = std::min({m_pcm.size() - m_pcm_pos, size_t(m_left), count});
            if (!available) throw UnsupportedCodec("Truncated audio");
            std::copy_n(m_pcm.data() + m_pcm_pos, available, dst);
            m_pcm_pos += available;
            m_left -= available;
            dst += available;
            count -= available;
        }
    }

    void encode_aac(uint32_t bitrate) {
        aac::Encoder encoder(m_rate, m_channels, bitrate);
        const uint64_t frame_count = aac::frames_for(m_samples);
        std::vector<std::string> frames;
        frames.reserve(size_t(frame_count));
        std::vector<int16_t> block(size_t(1024) * m_channels);
        uint64_t done = 0;
        for (uint64_t i = 0; i < frame_count; ++i) {
            const uint32_t want = done < m_samples
                ? uint32_t(std::min<uint64_t>(1024, m_samples - done)) : 0;
            std::fill(block.begin(), block.end(), 0);
            if (want) {
                read_values(block.data(), size_t(want) * m_channels);
                done += want;
            }
            frames.push_back(encoder.encode(block.data()));
        }
        m_encoded = aac::build_m4a(m_rate, m_channels, bitrate, m_samples, frames);
        m_encoded_bitrate = bitrate;
        m_encoded_mode = true;
        m_done = true;
        m_decoder.reset();
        std::vector<int16_t>().swap(m_pcm);
        std::vector<uint8_t>().swap(m_awb);
        std::vector<Track>().swap(m_tracks);
    }

    std::string next_chunk() {
        if (m_done) return {};
        std::string out;
        out.reserve(m_chunk);
        if (!m_header_sent) {
            m_header_sent = true;
            out += "RIFF";
            put_le(out, 36 + m_data_size, 4);
            out += "WAVEfmt ";
            put_le(out, 16, 4);
            put_le(out, 1, 2);  // PCM
            put_le(out, m_channels, 2);
            put_le(out, m_rate, 4);
            put_le(out, uint64_t(m_rate) * m_channels * 2, 4);
            put_le(out, m_channels * 2, 2);
            put_le(out, 16, 2);
            out += "data";
            put_le(out, m_data_size, 4);
        }
        while (out.size() + 2 <= m_chunk && (m_left || m_current < m_tracks.size())) {
            refill();
            // end padding of the last HCA frame is dropped by limiting to m_left
            const size_t n = std::min({(m_chunk - out.size()) / 2, m_pcm.size() - m_pcm_pos, size_t(m_left)});
            for (size_t i = 0; i < n; ++i) put_le(out, uint16_t(m_pcm[m_pcm_pos + i]), 2);
            m_pcm_pos += n;
            m_left -= n;
        }
        if (!m_left && m_current >= m_tracks.size()) release();
        return out;
    }

    void release() {
        m_done = true;
        m_decoder.reset();
        std::vector<int16_t>().swap(m_pcm);
        std::vector<uint8_t>().swap(m_awb);
        std::vector<Track>().swap(m_tracks);
    }

    uint64_t m_key;
    uint16_t m_subkey = 0;
    size_t m_chunk;
    std::string m_format;
    uint32_t m_bitrate = 0, m_encoded_bitrate = 0;
    std::string m_encoded;
    size_t m_encoded_pos = 0;
    bool m_encoded_mode = false;
    std::vector<uint8_t> m_awb;
    std::vector<Track> m_tracks;
    size_t m_track_count = 0, m_current = 0, m_frame = 0, m_pcm_pos = 0;
    uint32_t m_rate = 0, m_channels = 0;
    uint64_t m_samples = 0, m_data_size = 0, m_left = 0;
    std::unique_ptr<hca::StreamDecoder> m_decoder;
    std::vector<int16_t> m_pcm;
    bool m_header_sent = false, m_done = false;
};

} // namespace

void register_audio(nb::module_& m) {
    auto base = nb::exception<AudioError>(m, "AudioError", PyExc_ValueError);
    nb::exception<InvalidCpk>(m, "InvalidCpkError", base.ptr());
    nb::exception<MissingAwb>(m, "MissingAwbError", base.ptr());
    nb::exception<NoTracks>(m, "NoTracksError", base.ptr());
    nb::exception<UnsupportedCodec>(m, "UnsupportedCodecError", base.ptr());
    nb::exception<IncompatibleTracks>(m, "IncompatibleTracksError", base.ptr());
    nb::exception<Decryption>(m, "DecryptionError", base.ptr());

    nb::class_<AudioStream>(m, "AudioStream")
        .def(nb::init<nb::bytes, uint64_t, size_t, std::string, uint32_t>(), nb::arg("content"),
             nb::arg("key"), nb::arg("chunk_size"), nb::arg("format") = "auto", nb::arg("bitrate") = 0)
        .def("__iter__", [](nb::object self) { return self; })
        .def("__next__", &AudioStream::next)
        .def_prop_ro("content_type", [](const AudioStream& a) {
            return a.format() == "m4a" ? "audio/mp4" : "audio/wav";
        })
        .def_prop_ro("length", &AudioStream::length)
        .def_prop_ro("duration", &AudioStream::duration)
        .def_prop_ro("sample_rate", &AudioStream::sample_rate)
        .def_prop_ro("channels", &AudioStream::channels)
        .def_prop_ro("tracks", &AudioStream::tracks)
        .def_prop_ro("format", &AudioStream::format)
        .def_prop_ro("bitrate", &AudioStream::bitrate);
}

} // namespace criweb
