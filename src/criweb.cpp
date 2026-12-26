// CriWeb core: in-memory USM -> fragmented MP4, one fragment at a time.
#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <numeric>
#include <optional>

#include "adx/adx_codec.hpp"
#include "hca/criweb_hca.hpp"
#include "hca/hca_codec.hpp"
#include "hca/hca_key_recovery.hpp"
#include "hca/hca_reader.hpp"
#include "usm/usm_container.hpp"

#include "aac.hpp"
#include "audio.hpp"
#include "flac.hpp"
#include "mp4.hpp"
#include "video.hpp"

namespace nb = nanobind;
namespace usm = cricodecs::usm;
namespace hca = cricodecs::hca;
namespace adx = cricodecs::adx;

namespace criweb {

struct Ref {
    size_t offset;  // payload position inside the input
    uint32_t size, padding;
};

struct Frame {
    Ref ref;
    bool key;
    uint32_t group;
    int64_t poc;
    int32_t shift = 0;  // presentation position - decode position
};

struct Movie {
    Bytes data;
    std::vector<Ref> video, audio;
    std::optional<usm::UsmAudioCodec> codec;
    uint32_t rate = 0, per_frame = 0;

    Movie(Bytes input, int channel) : data(input) {
        if (data.size() < 32 || data[0] != 'C' || data[1] != 'R' || data[2] != 'I' || data[3] != 'D')
            throw Error("Input is not a USM file (CRID missing)");
        for (const auto chunk : usm::chunk_views(data)) {
            const auto type = chunk.chunk_type();
            const int ch = chunk.header().channel_no;
            const bool is_video = type == usm::UsmChunkType::SFV && ch == 0;
            const bool is_audio = type == usm::UsmChunkType::SFA && ch == channel;
            if (!is_video && !is_audio) continue;
            const auto payload = chunk.payload();
            const auto kind = chunk.payload_type();
            if (is_audio && kind == usm::UsmPayloadType::Header) {
                if (auto table = cricodecs::utf::UtfTable::load(payload))
                    if (auto value = table->get<uint8_t>(0, "audio_codec"))
                        codec = static_cast<usm::UsmAudioCodec>(*value);
            }
            if (kind != usm::UsmPayloadType::Stream || payload.empty()) continue;
            const Ref ref{size_t(payload.data() - data.data()), uint32_t(payload.size()), chunk.header().padding};
            if (is_video) {
                if (video.empty()) set_rate(chunk.header().frame_rate);
                video.push_back(ref);
            } else {
                audio.push_back(ref);
            }
        }
        if (video.empty()) throw Error("The USM has no video");
    }

    void set_rate(uint32_t fps100) {
        if (!fps100) throw Error("Video frame rate not found");
        // USM stores fps*100; NTSC rates are rounded
        if (fps100 == 2997) { rate = 30000; per_frame = 1001; }
        else if (fps100 == 5994) { rate = 60000; per_frame = 1001; }
        else if (fps100 == 2397 || fps100 == 2398) { rate = 24000; per_frame = 1001; }
        else { rate = fps100; per_frame = 100; }
    }

    Bytes raw(const Ref& r) const { return data.subspan(r.offset, r.size); }

    // Copies the chunk and removes the USM mask.
    Bytes plain(const Ref& r, const usm::UsmCrypto& crypto, bool is_audio, std::vector<uint8_t>& scratch) const {
        const bool masked = crypto.has_key() && (!is_audio || codec == usm::UsmAudioCodec::Adx);
        if (!masked) return raw(r);
        const auto padded = data.subspan(r.offset, r.size + r.padding);
        scratch.assign(padded.begin(), padded.end());
        if (is_audio) crypto.decrypt_audio(scratch);
        else crypto.decrypt_video(scratch);
        return Bytes(scratch).first(r.size);
    }

    std::vector<uint8_t> audio_bytes(const usm::UsmCrypto& crypto) const {
        std::vector<uint8_t> out, scratch;
        for (const auto& r : audio) {
            const auto part = plain(r, crypto, true, scratch);
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }
};

// ---------- Keys ----------

// Unmasked ADX has the top 3 bits of every scale set to zero.
bool adx_is_masked(const Movie& movie) {
    const auto bytes = movie.audio_bytes({});
    if (bytes.size() < 8 || bytes[0] != 0x80) return false;
    const size_t start = size_t(bytes[2] << 8 | bytes[3]) + 4, block = bytes[5];
    if (bytes[4] != 3 || bytes[19] != 0 || block < 2) return false;
    size_t bad = 0, total = 0;
    for (size_t at = start; at + block <= bytes.size(); at += block, ++total) {
        if (bytes[at] == 0x80 && bytes[at + 1] == 0x01) break;  // end of stream
        bad += (bytes[at] & 0xE0) != 0;
    }
    return total && bad * 20 > total;
}

// Returns a key only when the audio verifies it; nullopt when the USM is not encrypted.
std::optional<uint64_t> find_key(const Movie& movie, Bytes input) {
    if (movie.audio.empty()) return std::nullopt;  // without audio there is nothing to verify against
    const auto first = movie.raw(movie.audio.front());
    if (first.size() > 2 && first[0] == 0x80 && first[1] == 0x00) {
        if (!adx_is_masked(movie)) return std::nullopt;
        usm::UsmReader reader;
        if (auto r = reader.load(input); !r) throw Error(r.error());
        auto result = usm::recover_key(reader);
        if (result && !result->candidates.empty()) {
            const auto& best = result->candidates.front();
            if (best.audio_score >= 0.9f) return best.key;
        }
        throw KeyError("Could not verify the key from the ADX audio; pass it with key=");
    }
    const auto bytes = movie.audio_bytes({});
    auto header = hca::detail::parse_header(bytes);
    if (!header) throw Error("Unrecognized HCA audio: " + header.error());
    if (header->cipher.type != 56) return std::nullopt;
    auto source = hca::Hca::load(std::span<const uint8_t>(bytes));
    if (!source) throw Error(source.error());
    auto result = hca::recover_key(*source);
    if (result && !result->candidates.empty()) {
        const auto& best = result->candidates.front();
        if (best.score >= 0.99) return best.key;
    }
    throw KeyError("Could not recover the key reliably (audio too short, silent or simple); pass it with key=");
}

// ---------- Conversion ----------

class Converter {
public:
    Converter(nb::bytes input, std::optional<uint64_t> key, std::optional<int> channel, double seconds,
              std::string audio_codec = "auto", uint32_t audio_bitrate = 0)
        : m_input(std::move(input))
        , m_movie(Bytes(reinterpret_cast<const uint8_t*>(m_input.c_str()), m_input.size()), channel.value_or(-1))
        , m_audio_bitrate(audio_bitrate) {
        m_audio_codec = normalized_codec(std::move(audio_codec));
        nb::gil_scoped_release release;
        m_key = key ? key : find_key(m_movie, m_movie.data);
        if (m_key && *m_key) m_crypto.init_key(*m_key);
        index_video();
        open_audio();
        setup_audio();
        m_step = std::max<size_t>(1, size_t(std::llround(seconds * m_movie.rate / m_movie.per_frame)));
        build_header();
    }

    nb::bytes next() {
        std::string out;
        {
            nb::gil_scoped_release release;
            if (!m_header_sent) {
                m_header_sent = true;
                out = m_header;
            } else {
                out = fragment();
            }
        }
        if (out.empty()) throw nb::stop_iteration();
        return nb::bytes(out.data(), out.size());
    }

    std::optional<uint64_t> key() const { return m_key; }
    double duration() const { return m_duration; }
    const std::vector<std::string>& codecs() const { return m_codecs; }

private:
    static std::string normalized_codec(std::string codec) {
        std::ranges::transform(codec, codec.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (codec == "auto" || codec == "flac") return codec;
        if (codec == "aac" || codec == "aac-lc" || codec == "m4a" || codec == "mp4") return "aac";
        throw nb::value_error("audio_codec must be 'auto', 'aac' or 'flac'");
    }

    void setup_audio() {
        if (!m_channels) return;
        bool use_aac = false;
        if (m_audio_codec == "aac" || (m_audio_codec == "auto" && aac::supported(m_audio_rate, m_channels))) {
            if (!aac::supported(m_audio_rate, m_channels))
                throw Error("AAC audio supports 1-2 channels and standard sample rates; use audio_codec='flac'");
            use_aac = true;
        }
        if (!use_aac) return;
        if (!m_audio_bitrate) m_audio_bitrate = aac::default_bitrate(m_audio_rate, m_channels);
        if (m_audio_bitrate < 4000 * m_channels || m_audio_bitrate > aac::max_bitrate(m_audio_rate, m_channels))
            throw Error("audio_bitrate is out of range for the sample rate and channel count");
        m_aac = std::make_unique<aac::Encoder>(m_audio_rate, m_channels, m_audio_bitrate);
        m_aac_frames_total = aac::frames_for(m_total);
        m_use_aac = true;
    }

    void index_video() {
        std::vector<uint8_t> scratch;
        const auto head = m_movie.plain(m_movie.video.front(), m_crypto, false, scratch);
        m_h264 = !(head.size() >= 4 && head[0] == 'D' && head[1] == 'K' && head[2] == 'I' && head[3] == 'F');
        if (!m_h264) {
            if (head.size() < 45 || head[8] != 'V' || head[9] != 'P' || head[10] != '9') throw Error("IVF stream is not VP9");
            m_width = head[12] | head[13] << 8;
            m_height = head[14] | head[15] << 8;
        } else if (head.size() >= 4 && !head[0] && !head[1] && head[2] == 1 && head[3] == 0xB3) {
            throw Error("MPEG-1/2 video (Sofdec Prime): browsers cannot play it");
        }
        m_frames.reserve(m_movie.video.size());
        uint32_t group = 0;
        for (const auto& ref : m_movie.video) {
            const auto unit = m_movie.plain(ref, m_crypto, false, scratch);
            FrameInfo info;
            if (m_h264) {
                if (!m_parser.index(unit, info)) continue;
            } else {
                const uint8_t first = vp9_payload(unit)[0];
                if (vp9_profile(first) > 1) throw Error("10/12-bit VP9 is not supported");
                if (m_frames.empty()) m_profile = vp9_profile(first);
                info.key = vp9_keyframe(first);
                group += info.key;
                info.group = group;
                info.poc = int64_t(m_frames.size());
            }
            m_frames.push_back({ref, info.key, info.group, info.poc});
        }
        if (m_frames.empty()) throw Error("No video frames found (wrong key?)");

        std::vector<uint32_t> order(m_frames.size());
        std::iota(order.begin(), order.end(), 0u);
        std::ranges::stable_sort(order, {}, [&](uint32_t i) { return std::pair(m_frames[i].group, m_frames[i].poc); });
        for (uint32_t rank = 0; rank < order.size(); ++rank) {
            const uint32_t i = order[rank];
            m_frames[i].shift = int32_t(rank) - int32_t(i);
            m_delay = std::max(m_delay, -m_frames[i].shift);
        }
    }

    void open_audio() {
        if (m_movie.audio.empty()) return;
        const auto first = m_movie.raw(m_movie.audio.front());
        if (first.size() > 2 && first[0] == 0x80 && first[1] == 0x00) {
            const auto bytes = m_movie.audio_bytes(m_crypto);
            adx::AdxDecoder decoder;
            if (!decoder.load(std::span<const uint8_t>(bytes)) || decoder.is_ahx()) throw Error("Unsupported ADX/AHX audio");
            const auto& h = decoder.header();
            m_audio_rate = h.sample_rate;
            m_channels = h.channels;
            m_total = h.sample_count;
            if (m_channels < 1 || m_channels > 8) throw Error("Unsupported channel count");
            m_pcm.resize(size_t(m_total) * m_channels);
            if (!decoder.decode_into(m_pcm)) throw Error("Could not decode the ADX audio");
        } else {
            pull_audio(8);
            const uint32_t header_size = m_raw.size() >= 8 ? uint32_t(m_raw[6] << 8 | m_raw[7]) : 0;
            pull_audio(header_size);
            auto header = hca::detail::parse_header(std::span<const uint8_t>(m_raw).first(
                std::min<size_t>(header_size, m_raw.size())));
            if (!header) throw Error("Unrecognized audio: " + header.error());
            m_hca = *header;
            if (m_hca.codec.frame_size < 8) throw Error("Invalid HCA header");
            if (m_hca.cipher.type == 56 && !m_key) throw KeyError("The audio is encrypted and no key is available");
            size_t bytes = 0;
            for (const auto& r : m_movie.audio) bytes += r.size;
            m_hca_frames = m_hca.available_frame_count(bytes);
            m_audio_rate = m_hca.fmt.sample_rate;
            m_channels = m_hca.fmt.channel_count;
            m_total = m_hca.sample_count_for_frames(m_hca_frames);
            if (m_channels < 1 || m_channels > 8) throw Error("Unsupported channel count");
            m_decoder = std::make_unique<hca::StreamDecoder>(m_hca, m_key.value_or(0));
            m_raw_pos = m_hca.file.header_size;
            decode_until(std::min<uint64_t>(m_total, flac::block_size));  // fail early on damaged data
        }
    }

    bool pull_audio(size_t wanted) {
        while (m_raw.size() < wanted) {
            if (m_next_audio >= m_movie.audio.size()) return false;
            const auto part = m_movie.raw(m_movie.audio[m_next_audio++]);
            m_raw.insert(m_raw.end(), part.begin(), part.end());
        }
        return true;
    }

    // Decodes HCA until the buffer holds samples [m_audio_pos, end).
    void decode_until(uint64_t end) {
        if (!m_decoder) return;
        const size_t size = m_hca.codec.frame_size;
        while (m_audio_pos + m_pcm.size() / m_channels < end && m_hca_done < m_hca_frames) {
            if (!pull_audio(m_raw_pos + size)) break;
            if (auto r = m_decoder->decode(m_raw.data() + m_raw_pos, m_pcm); !r) throw Error(r.error());
            m_raw_pos += size;
            ++m_hca_done;
            if (m_raw_pos > 65536) {
                m_raw.erase(m_raw.begin(), m_raw.begin() + std::ptrdiff_t(m_raw_pos));
                m_raw_pos = 0;
            }
        }
    }

    void build_header() {
        std::string config;
        if (m_h264) {
            config = m_parser.avcc();
            m_width = m_parser.sps.width;
            m_height = m_parser.sps.height;
            char name[12];
            std::snprintf(name, sizeof name, "avc1.%02x%02x%02x", m_parser.sps_nal[1], m_parser.sps_nal[2],
                          m_parser.sps_nal[3]);
            m_codecs.push_back(name);
        } else {
            config = {1, 0, 0, 0, char(m_profile), 41, char(0x82), 1, 1, 1, 0, 0};
            m_codecs.push_back("vp09.0" + std::to_string(m_profile) + ".41.08");
        }
        m_duration = double(m_frames.size()) * m_movie.per_frame / m_movie.rate;
        std::vector<std::string> traks{mp4::trak(1, m_movie.rate,
            mp4::video_entry(m_h264, m_width, m_height, config), m_width, m_height,
            uint32_t(m_delay) * m_movie.per_frame)};
        if (m_channels) {
            m_duration = std::max(m_duration, double(m_total) / m_audio_rate);
            if (m_use_aac) {
                const uint32_t edit_duration = uint32_t(std::llround(double(m_total) * 1000.0 / m_audio_rate));
                traks.push_back(mp4::trak(2, m_audio_rate,
                    aac::mp4a_entry(m_audio_rate, m_channels, m_audio_bitrate),
                    0, 0, aac::encoder_delay, edit_duration));
                m_codecs.push_back("mp4a.40.2");
            } else {
                traks.push_back(mp4::trak(2, m_audio_rate,
                    mp4::flac_entry(m_audio_rate, m_channels, flac::streaminfo(m_audio_rate, m_channels, m_total)),
                    0, 0, 0));
                m_codecs.push_back("flac");
            }
        }
        m_header = mp4::init_segment(traks, uint32_t(std::llround(m_duration * 1000)));
    }

    std::string fragment() {
        std::vector<mp4::Run> runs;
        std::vector<uint8_t> scratch;
        if (m_video_pos < m_frames.size()) {
            const size_t end = std::min(m_frames.size(), m_video_pos + m_step);
            mp4::Run run{1, uint64_t(m_video_pos) * m_movie.per_frame, {}, {}};
            for (; m_video_pos < end; ++m_video_pos) {
                const auto& f = m_frames[m_video_pos];
                const auto unit = m_movie.plain(f.ref, m_crypto, false, scratch);
                const size_t before = run.data.size();
                if (m_h264) {
                    H264::to_avcc(unit, run.data);
                } else {
                    const auto frame = vp9_payload(unit);
                    run.data.append(reinterpret_cast<const char*>(frame.data()), frame.size());
                }
                run.samples.push_back({uint32_t(run.data.size() - before), m_movie.per_frame, f.key,
                                       (f.shift + m_delay) * int32_t(m_movie.per_frame)});
            }
            runs.push_back(std::move(run));
        }
        if (m_channels) {
            // emit audio up to the same instant as the video
            const uint64_t limit = m_video_pos < m_frames.size()
                ? std::min<uint64_t>(m_total, uint64_t(m_video_pos) * m_movie.per_frame * m_audio_rate / m_movie.rate)
                : m_total;
            if (m_use_aac) {
                const uint64_t target = limit + aac::encoder_delay;
                if (m_aac_frames * 1024 < target) {
                    mp4::Run run{2, m_aac_frames * 1024, {}, {}};
                    size_t used = 0;
                    std::vector<int16_t> block(size_t(1024) * m_channels);
                    while (m_aac_frames * 1024 < target) {
                        const uint64_t input_pos = m_aac_frames * 1024;
                        const uint32_t want = input_pos < m_total
                            ? uint32_t(std::min<uint64_t>(1024, m_total - input_pos)) : 0;
                        std::fill(block.begin(), block.end(), 0);
                        if (want) {
                            if (m_decoder) {
                                // drop encoded samples before decoding more
                                m_pcm.erase(m_pcm.begin(), m_pcm.begin() + std::ptrdiff_t(used));
                                used = 0;
                                decode_until(m_audio_pos + want);
                            }
                            if (m_pcm.size() - used < size_t(want) * m_channels)
                                throw Error("Truncated audio");
                            std::copy_n(m_pcm.data() + used, size_t(want) * m_channels, block.data());
                            used += size_t(want) * m_channels;
                            m_audio_pos += want;
                        }
                        const auto bytes = m_aac->encode(block.data());
                        const uint32_t sample_duration = m_aac_frames + 1 == m_aac_frames_total
                            ? aac::last_frame_duration(m_total) : 1024;
                        run.data += bytes;
                        run.samples.push_back({uint32_t(bytes.size()), sample_duration, true, 0});
                        ++m_aac_frames;
                    }
                    m_pcm.erase(m_pcm.begin(), m_pcm.begin() + std::ptrdiff_t(used));
                    if (!run.samples.empty()) runs.push_back(std::move(run));
                }
            } else if (m_audio_pos < m_total) {
                mp4::Run run{2, m_audio_pos, {}, {}};
                size_t used = 0;
                while (m_audio_pos < limit) {
                    const uint32_t want = uint32_t(std::min<uint64_t>(flac::block_size, m_total - m_audio_pos));
                    if (m_decoder) {
                        // drop encoded samples before decoding more
                        m_pcm.erase(m_pcm.begin(), m_pcm.begin() + std::ptrdiff_t(used));
                        used = 0;
                        decode_until(m_audio_pos + want);
                    }
                    if (m_pcm.size() - used < size_t(want) * m_channels) throw Error("Truncated audio");
                    const auto bytes = flac::frame(m_pcm.data() + used, want, m_channels, m_flac_number++);
                    used += size_t(want) * m_channels;
                    run.data += bytes;
                    run.samples.push_back({uint32_t(bytes.size()), want, true, 0});
                    m_audio_pos += want;
                }
                m_pcm.erase(m_pcm.begin(), m_pcm.begin() + std::ptrdiff_t(used));
                if (!run.samples.empty()) runs.push_back(std::move(run));
            }
        }
        return runs.empty() ? std::string{} : mp4::fragment(++m_sequence, runs);
    }

    nb::bytes m_input;  // keeps the input alive without copying it
    Movie m_movie;
    usm::UsmCrypto m_crypto;
    std::optional<uint64_t> m_key;

    bool m_h264 = true;
    H264 m_parser;
    std::vector<Frame> m_frames;
    uint32_t m_width = 0, m_height = 0, m_sequence = 0, m_flac_number = 0;
    int m_delay = 0, m_profile = 0;
    size_t m_video_pos = 0, m_step = 1;

    hca::HcaHeader m_hca{};
    std::unique_ptr<hca::StreamDecoder> m_decoder;
    std::vector<uint8_t> m_raw;
    std::vector<int16_t> m_pcm;
    size_t m_next_audio = 0, m_raw_pos = 0;
    uint32_t m_hca_frames = 0, m_hca_done = 0, m_audio_rate = 0, m_channels = 0;
    uint64_t m_total = 0, m_audio_pos = 0, m_aac_frames = 0, m_aac_frames_total = 0;
    std::string m_audio_codec;
    uint32_t m_audio_bitrate = 0;
    bool m_use_aac = false;
    std::unique_ptr<aac::Encoder> m_aac;

    std::string m_header;
    bool m_header_sent = false;
    double m_duration = 0;
    std::vector<std::string> m_codecs;
};

std::optional<uint64_t> recover_one(nb::bytes input, int channel) {
    const Bytes data(reinterpret_cast<const uint8_t*>(input.c_str()), input.size());
    nb::gil_scoped_release release;
    return find_key(Movie(data, channel), data);
}

} // namespace criweb

NB_MODULE(_core, m) {
    criweb::register_audio(m);

    auto error = nb::exception<criweb::Error>(m, "UsmError", PyExc_ValueError);
    nb::exception<criweb::KeyError>(m, "KeyRecoveryError", error.ptr());

    nb::class_<criweb::Converter>(m, "Converter")
        .def(nb::init<nb::bytes, std::optional<uint64_t>, std::optional<int>, double, std::string, uint32_t>(),
             nb::arg("data"), nb::arg("key").none(), nb::arg("audio_channel").none(),
             nb::arg("fragment_seconds"), nb::arg("audio_codec") = "auto", nb::arg("audio_bitrate") = 0)
        .def("__iter__", [](nb::object self) { return self; })
        .def("__next__", &criweb::Converter::next)
        .def_prop_ro("key", &criweb::Converter::key)
        .def_prop_ro("duration", &criweb::Converter::duration)
        .def_prop_ro("codecs", &criweb::Converter::codecs)
        .def_prop_ro("content_type", [](const criweb::Converter& c) {
            std::string list;
            for (const auto& codec : c.codecs()) list += (list.empty() ? "" : ",") + codec;
            return "video/mp4; codecs=\"" + list + "\"";
        });

    m.def("recover_one", &criweb::recover_one, nb::arg("data"), nb::arg("audio_channel"));
}
