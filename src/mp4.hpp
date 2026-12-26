#pragma once
// ISO BMFF boxes for fragmented MP4 (video = track 1, audio = track 2).
#include <initializer_list>
#include <vector>

#include "util.hpp"

namespace criweb::mp4 {

using S = std::string;

inline S box(const char* kind, std::initializer_list<S> parts) {
    size_t n = 8;
    for (const auto& p : parts) n += p.size();
    S s = be(n, 4) + kind;
    s.reserve(n);
    for (const auto& p : parts) s += p;
    return s;
}
inline S full(const char* kind, int version, uint32_t flags, const S& body = {}) {
    return box(kind, {be((uint32_t(version) << 24) | flags, 4), body});
}
inline S zeros(size_t n) { return S(n, '\0'); }
inline S matrix() {
    S m;
    for (uint32_t v : {0x10000u, 0u, 0u, 0u, 0x10000u, 0u, 0u, 0u, 0x40000000u}) put(m, v, 4);
    return m;
}

inline S video_entry(bool h264, uint32_t w, uint32_t h, const S& config) {
    const S body = zeros(6) + be(1, 2) + zeros(16) + be(w, 2) + be(h, 2) + be(0x480000, 4) +
                   be(0x480000, 4) + be(0, 4) + be(1, 2) + zeros(32) + be(24, 2) + be(0xFFFF, 2);
    return box(h264 ? "avc1" : "vp09", {body, box(h264 ? "avcC" : "vpcC", {config})});
}

inline S flac_entry(uint32_t rate, uint32_t channels, const S& streaminfo) {
    const S body = zeros(6) + be(1, 2) + zeros(8) + be(channels, 2) + be(16, 2) + be(0, 4) +
                   be(rate < 65536 ? rate << 16 : 0, 4);
    return box("fLaC", {body, full("dfLa", 0, 0, be(0x80000000u | streaminfo.size(), 4) + streaminfo)});
}

inline S trak(int id, uint32_t timescale, const S& entry, uint32_t w, uint32_t h, uint32_t media_start,
              uint32_t edit_duration = 0) {
    const bool video = id == 1;
    const S tkhd = full("tkhd", 0, 7, zeros(8) + be(id, 4) + zeros(8) + zeros(8) + zeros(4) +
                        be(video ? 0 : 0x100, 2) + zeros(2) + matrix() + be(w << 16, 4) + be(h << 16, 4));
    const S mdhd = full("mdhd", 0, 0, zeros(8) + be(timescale, 4) + zeros(4) + be(0x55C4, 2) + zeros(2));
    const S hdlr = full("hdlr", 0, 0, zeros(4) + (video ? "vide" : "soun") + zeros(13));
    const S mhd = video ? full("vmhd", 0, 1, zeros(8)) : full("smhd", 0, 0, zeros(4));
    const S dinf = box("dinf", {full("dref", 0, 0, be(1, 4) + full("url ", 0, 1))});
    const S stbl = box("stbl", {full("stsd", 0, 0, be(1, 4) + entry), full("stts", 0, 0, zeros(4)),
                                full("stsc", 0, 0, zeros(4)), full("stsz", 0, 0, zeros(8)),
                                full("stco", 0, 0, zeros(4))});
    // edit list: cancels the B-frame delay so audio stays in sync
    const S edts = media_start
        ? box("edts", {full("elst", 0, 0, be(1, 4) + be(edit_duration, 4) + be(media_start, 4) + be(1, 2) + zeros(2))})
        : S{};
    return box("trak", {tkhd, edts, box("mdia", {mdhd, hdlr, box("minf", {mhd, dinf, stbl})})});
}

inline S init_segment(const std::vector<S>& traks, uint32_t duration_ms) {
    const S mvhd = full("mvhd", 0, 0, zeros(8) + be(1000, 4) + be(duration_ms, 4) + be(0x10000, 4) +
                        be(0x100, 2) + zeros(10) + matrix() + zeros(24) + be(traks.size() + 1, 4));
    S mvex = full("mehd", 0, 0, be(duration_ms, 4));
    for (size_t i = 0; i < traks.size(); ++i) mvex += full("trex", 0, 0, be(i + 1, 4) + be(1, 4) + zeros(12));
    S tracks;
    for (const auto& t : traks) tracks += t;
    return box("ftyp", {"iso6", zeros(4), "iso6mp41"}) + box("moov", {mvhd, tracks, box("mvex", {mvex})});
}

struct Sample {
    uint32_t size, duration;
    bool key;
    int32_t offset;
};
struct Run {
    int track;
    uint64_t start;
    std::vector<Sample> samples;
    S data;
};

inline S fragment(uint32_t sequence, const std::vector<Run>& runs) {
    std::vector<size_t> offsets(runs.size(), 0);
    const auto moof = [&] {
        S trafs;
        for (size_t i = 0; i < runs.size(); ++i) {
            const auto& r = runs[i];
            S rows = be(r.samples.size(), 4) + be(offsets[i], 4);
            for (const auto& s : r.samples) {
                put(rows, s.duration, 4);
                put(rows, s.size, 4);
                put(rows, s.key ? 0x02000000u : 0x01010000u, 4);
                put(rows, uint32_t(s.offset), 4);
            }
            trafs += box("traf", {full("tfhd", 0, 0x020000, be(r.track, 4)), full("tfdt", 1, 0, be(r.start, 8)),
                                  full("trun", 1, 0xF01, rows)});
        }
        return box("moof", {full("mfhd", 0, 0, be(sequence, 4)), trafs});
    };
    size_t position = moof().size() + 8, total = 0;
    for (size_t i = 0; i < runs.size(); ++i) {
        offsets[i] = position;
        position += runs[i].data.size();
        total += runs[i].data.size();
    }
    S out = moof();
    out.reserve(out.size() + total + 8);
    out += be(total + 8, 4) + "mdat";
    for (const auto& r : runs) out += r.data;
    return out;
}

} // namespace criweb::mp4
