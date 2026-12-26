// AAC-LC encoder wrapper (vendored VisualOn vo-aacenc) and M4A writer.
#include "aac.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "mp4.hpp"
#include "util.hpp"

extern "C" {
#include "cmnMemory.h"
#include "voAAC.h"
}

namespace criweb::aac {

namespace {

int sampling_index(uint32_t rate) {
    static constexpr uint32_t rates[] = {
        96000, 88200, 64000, 48000, 44100, 32000,
        24000, 22050, 16000, 12000, 11025, 8000,
    };
    for (int i = 0; i < 12; ++i)
        if (rates[i] == rate) return i;
    return -1;
}

std::string descriptor(uint8_t tag, const std::string& body) {
    std::string out(1, char(tag));
    size_t n = body.size();
    do {
        uint8_t byte = static_cast<uint8_t>(n & 0x7F);
        n >>= 7;
        if (n) byte |= 0x80;
        out.push_back(static_cast<char>(byte));
    } while (n);
    out += body;
    return out;
}

std::string audio_specific_config(uint32_t rate, uint32_t channels) {
    const int index = sampling_index(rate);
    if (index < 0 || channels < 1 || channels > 2)
        throw Error("Unsupported AAC configuration (1-2 channels, standard sample rate)");
    // AAC-LC (object type 2), 4-bit sampling index, 4-bit channel config, 3 zero GA bits.
    const uint16_t config = static_cast<uint16_t>((2u << 11) | (uint32_t(index) << 7) | (channels << 3));
    std::string out;
    put(out, config, 2);
    return out;
}

std::string esds_box(uint32_t rate, uint32_t channels, uint32_t bitrate) {
    const std::string asc = audio_specific_config(rate, channels);
    std::string config;
    config.push_back(char(0x40));  // MPEG-4 Audio
    config.push_back(char(0x15));  // audio stream, reserved bit set
    put(config, 6144, 3);          // bufferSizeDB
    put(config, bitrate, 4);       // maxBitrate
    put(config, bitrate, 4);       // avgBitrate
    config += descriptor(5, asc);  // DecoderSpecificInfo (AudioSpecificConfig)

    std::string es;
    put(es, 1, 2);                 // ES_ID
    es.push_back(0);               // flags
    es += descriptor(4, config);   // DecoderConfigDescriptor
    es += descriptor(6, std::string(1, char(0x02)));  // SLConfigDescriptor
    return mp4::full("esds", 0, 0, descriptor(3, es));
}

} // namespace

struct Encoder::Impl {
    VO_AUDIO_CODECAPI api{};
    VO_MEM_OPERATOR memory{};
    VO_HANDLE handle = nullptr;
    uint32_t rate = 0, channels = 0, bitrate = 0;

    Impl(uint32_t sample_rate, uint32_t channel_count, uint32_t requested_bitrate)
        : rate(sample_rate), channels(channel_count), bitrate(requested_bitrate) {
        if (!supported(rate, channels))
            throw Error("AAC encoder supports 1-2 channels and standard sample rates");
        if (!bitrate) bitrate = default_bitrate(rate, channels);
        if (bitrate < 4000 * channels || bitrate > max_bitrate(rate, channels))
            throw Error("AAC bitrate is out of range for the sample rate and channel count");
        if (voGetAACEncAPI(&api) != VO_ERR_NONE)
            throw Error("Could not initialize the AAC encoder API");

        memory.Alloc = cmnMemAlloc;
        memory.Free = cmnMemFree;
        memory.Set = cmnMemSet;
        memory.Copy = cmnMemCopy;
        memory.Check = cmnMemCheck;
        memory.Compare = cmnMemCompare;
        memory.Move = cmnMemMove;

        VO_CODEC_INIT_USERDATA user{};
        user.memflag = VO_IMF_USERMEMOPERATOR;
        user.memData = &memory;
        if (api.Init(&handle, VO_AUDIO_CodingAAC, &user) != VO_ERR_NONE || !handle) {
            handle = nullptr;
            throw Error("Could not create the AAC encoder");
        }

        AACENC_PARAM params{};
        params.sampleRate = static_cast<int>(rate);
        params.bitRate = static_cast<int>(bitrate);
        params.nChannels = static_cast<short>(channels);
        params.adtsUsed = 0;  // raw AAC access units, muxed by our MP4 writer
        if (api.SetParam(handle, VO_PID_AAC_ENCPARAM, &params) != VO_ERR_NONE) {
            api.Uninit(handle);
            handle = nullptr;
            throw Error("Could not configure the AAC encoder");
        }
    }

    ~Impl() {
        if (handle) api.Uninit(handle);
    }

    std::string encode(const int16_t* pcm) {
        VO_CODECBUFFER input{};
        input.Buffer = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(pcm));
        input.Length = 1024u * channels * sizeof(int16_t);
        if (api.SetInputData(handle, &input) != VO_ERR_NONE)
            throw Error("Could not submit PCM to the AAC encoder");

        std::string out(8192, '\0');
        VO_CODECBUFFER output{};
        output.Buffer = reinterpret_cast<uint8_t*>(out.data());
        output.Length = static_cast<uint32_t>(out.size());
        VO_AUDIO_OUTPUTINFO info{};
        const VO_U32 result = api.GetOutputData(handle, &output, &info);
        if (result != VO_ERR_NONE || !output.Length)
            throw Error("AAC encoding failed");
        out.resize(output.Length);
        return out;
    }
};

Encoder::Encoder(uint32_t sample_rate, uint32_t channels, uint32_t bitrate)
    : m_impl(std::make_unique<Impl>(sample_rate, channels, bitrate)) {}

Encoder::~Encoder() = default;
Encoder::Encoder(Encoder&&) noexcept = default;
Encoder& Encoder::operator=(Encoder&&) noexcept = default;

std::string Encoder::encode(const int16_t* pcm) { return m_impl->encode(pcm); }
uint32_t Encoder::bitrate() const { return m_impl->bitrate; }

std::string mp4a_entry(uint32_t sample_rate, uint32_t channels, uint32_t bitrate) {
    if (!supported(sample_rate, channels))
        throw Error("Unsupported AAC configuration");
    if (!bitrate) bitrate = default_bitrate(sample_rate, channels);
    if (bitrate < 4000 * channels || bitrate > max_bitrate(sample_rate, channels))
        throw Error("AAC bitrate is out of range for the sample rate and channel count");
    // AudioSampleEntry (version 0) + esds. Sample rate is also in esds for >65535 Hz.
    std::string body(6, '\0');
    put(body, 1, 2);  // data_reference_index
    put(body, 0, 2);  // version
    put(body, 0, 2);  // revision
    put(body, 0, 4);  // vendor
    put(body, channels, 2);
    put(body, 16, 2);  // sample size
    put(body, 0, 2);   // compression id
    put(body, 0, 2);   // packet size
    put(body, uint64_t(sample_rate < 65536 ? sample_rate << 16 : 0), 4);
    return mp4::box("mp4a", {body, esds_box(sample_rate, channels, bitrate)});
}

std::string build_m4a(uint32_t sample_rate, uint32_t channels, uint32_t bitrate,
                      uint64_t total_samples, const std::vector<std::string>& frames) {
    if (!supported(sample_rate, channels)) throw Error("Unsupported AAC configuration");
    if (frames.empty() || !total_samples) throw Error("No audio to write");
    if (!bitrate) bitrate = default_bitrate(sample_rate, channels);
    if (bitrate < 4000 * channels || bitrate > max_bitrate(sample_rate, channels))
        throw Error("AAC bitrate is out of range for the sample rate and channel count");

    uint64_t payload = 0;
    for (const auto& f : frames) {
        if (f.empty()) throw Error("Empty AAC frame");
        payload += f.size();
    }
    if (payload + 8 > 0xFFFFFFFFull) throw Error("Audio is too large for an M4A file");
    if (uint64_t(frames.size()) * 1024 < total_samples + encoder_delay)
        throw Error("Not enough AAC frames to cover the audio and encoder delay");

    const uint32_t duration_ms = static_cast<uint32_t>(
        std::llround(double(total_samples) * 1000.0 / double(sample_rate)));
    const uint64_t media_samples = uint64_t(frames.size()) * 1024;

    const std::string ftyp = mp4::box("ftyp", {"M4A ", mp4::zeros(4), "M4A isommp42"});

    const std::string tkhd = mp4::full("tkhd", 0, 7, mp4::zeros(8) + be(1, 4) + mp4::zeros(4) +
        be(duration_ms, 4) + mp4::zeros(8) + mp4::zeros(4) + be(0x100, 2) + mp4::zeros(2) +
        mp4::matrix() + mp4::zeros(8));
    const std::string mdhd = mp4::full("mdhd", 0, 0, mp4::zeros(8) + be(sample_rate, 4) +
        be(media_samples, 4) + be(0x55C4, 2) + mp4::zeros(2));
    const std::string elst = mp4::full("elst", 0, 0, be(1, 4) + be(duration_ms, 4) +
        be(encoder_delay, 4) + be(1, 2) + mp4::zeros(2));
    const std::string edts = mp4::box("edts", {elst});
    const std::string hdlr = mp4::full("hdlr", 0, 0, mp4::zeros(4) + std::string("soun") + mp4::zeros(13));
    const std::string smhd = mp4::full("smhd", 0, 0, mp4::zeros(4));
    const std::string dinf = mp4::box("dinf", {mp4::full("dref", 0, 0, be(1, 4) + mp4::full("url ", 0, 1))});

    const uint32_t final_duration = last_frame_duration(total_samples);
    const std::string stts = final_duration == 1024 || frames.size() == 1
        ? mp4::full("stts", 0, 0, be(1, 4) + be(frames.size(), 4) + be(1024, 4))
        : mp4::full("stts", 0, 0, be(2, 4) + be(frames.size() - 1, 4) + be(1024, 4) +
                                  be(1, 4) + be(final_duration, 4));
    const std::string stsc = mp4::full("stsc", 0, 0,
        be(1, 4) + be(1, 4) + be(frames.size(), 4) + be(1, 4));
    std::string stsz_body = be(0, 4) + be(frames.size(), 4);
    for (const auto& f : frames) put(stsz_body, f.size(), 4);
    const std::string stsz = mp4::full("stsz", 0, 0, stsz_body);

    auto make_moov = [&](uint32_t data_offset) {
        const std::string stsd = mp4::full("stsd", 0, 0,
            be(1, 4) + mp4a_entry(sample_rate, channels, bitrate));
        const std::string stco = mp4::full("stco", 0, 0, be(1, 4) + be(data_offset, 4));
        const std::string stbl = mp4::box("stbl", {stsd, stts, stsc, stsz, stco});
        const std::string minf = mp4::box("minf", {smhd, dinf, stbl});
        const std::string mdia = mp4::box("mdia", {mdhd, hdlr, minf});
        const std::string trak = mp4::box("trak", {tkhd, edts, mdia});
        const std::string mvhd = mp4::full("mvhd", 0, 0, mp4::zeros(8) + be(1000, 4) + be(duration_ms, 4) +
            be(0x10000, 4) + be(0x100, 2) + mp4::zeros(10) + mp4::matrix() + mp4::zeros(24) + be(2, 4));
        return mp4::box("moov", {mvhd, trak});
    };

    const std::string moov0 = make_moov(0);
    const uint32_t data_offset = static_cast<uint32_t>(ftyp.size() + moov0.size() + 8);
    const std::string moov = make_moov(data_offset);

    std::string out;
    out.reserve(ftyp.size() + moov.size() + 8 + payload);
    out += ftyp;
    out += moov;
    put(out, payload + 8, 4);
    out += "mdat";
    for (const auto& f : frames) out += f;
    return out;
}

} // namespace criweb::aac
