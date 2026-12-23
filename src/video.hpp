#pragma once
// H.264 Annex B and VP9: only what is needed to remux into MP4.
#include <algorithm>
#include <span>
#include <vector>

#include "util.hpp"

namespace criweb {

using Bytes = std::span<const uint8_t>;

class Bits {
public:
    explicit Bits(Bytes nal) {
        int zeros = 0;
        for (uint8_t b : nal.first(std::min<size_t>(nal.size(), 512))) {
            if (zeros >= 2 && b == 3) { zeros = 0; continue; }  // emulation prevention
            zeros = b ? 0 : zeros + 1;
            d.push_back(b);
        }
    }
    uint32_t u(int n) {
        uint32_t v = 0;
        while (n--) {
            if (pos >= d.size() * 8) throw Error("Truncated H.264 (wrong key?)");
            v = (v << 1) | ((d[pos / 8] >> (7 - pos % 8)) & 1);
            ++pos;
        }
        return v;
    }
    uint32_t ue() {
        int zeros = 0;
        while (!u(1))
            if (++zeros > 31) throw Error("Corrupt H.264 (wrong key?)");
        return ((1u << zeros) - 1) + u(zeros);
    }
    int32_t se() {
        const uint32_t k = ue();
        return k & 1 ? static_cast<int32_t>((k + 1) / 2) : -static_cast<int32_t>(k / 2);
    }

private:
    std::vector<uint8_t> d;
    size_t pos = 0;
};

struct Sps {
    uint32_t width = 0, height = 0, poc_type = 0;
    int frame_num_bits = 0, lsb_bits = 0;
    bool separate = false, frame_only = true;
};

inline Sps parse_sps(Bytes nal) {
    Bits b(nal.subspan(1));
    Sps s;
    const uint32_t profile = b.u(8);
    b.u(16);
    b.ue();
    uint32_t chroma = 1;
    static constexpr uint32_t high[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135};
    if (std::ranges::find(high, profile) != std::end(high)) {
        chroma = b.ue();
        if (chroma == 3) s.separate = b.u(1);
        b.ue();
        b.ue();
        b.u(1);
        if (b.u(1)) {
            for (int i = 0; i < (chroma != 3 ? 8 : 12); ++i) {
                if (!b.u(1)) continue;
                int last = 8, next = 8;
                for (int j = 0; j < (i < 6 ? 16 : 64); ++j) {
                    if (next) next = (last + b.se() + 256) % 256;
                    if (next) last = next;
                }
            }
        }
    }
    s.frame_num_bits = static_cast<int>(b.ue()) + 4;
    s.poc_type = b.ue();
    if (s.poc_type == 0) s.lsb_bits = static_cast<int>(b.ue()) + 4;
    else if (s.poc_type == 1) throw Error("H.264 with pic_order_cnt_type=1 is not supported");
    if (s.frame_num_bits > 16 || s.lsb_bits > 16) throw Error("Invalid H.264 SPS");
    b.ue();
    b.u(1);
    const uint32_t mbs_w = b.ue() + 1, map_h = b.ue() + 1;
    s.frame_only = b.u(1);
    if (!s.frame_only) b.u(1);
    b.u(1);
    uint32_t crop[4] = {};
    if (b.u(1))
        for (auto& c : crop) c = b.ue();
    const uint32_t ux = chroma == 1 || chroma == 2 ? 2 : 1;
    const uint32_t uy = (chroma == 1 ? 2 : 1) * (s.frame_only ? 1 : 2);
    s.width = mbs_w * 16 - ux * (crop[0] + crop[1]);
    s.height = (s.frame_only ? 1 : 2) * map_h * 16 - uy * (crop[2] + crop[3]);
    return s;
}

template <class F>
void for_each_nal(Bytes data, F&& f) {
    const auto find = [&](size_t from) {
        for (size_t i = from; i + 3 <= data.size(); ++i) {
            if (data[i + 2] > 1) { i += 2; continue; }
            if (!data[i] && !data[i + 1] && data[i + 2] == 1) return i;
        }
        return data.size();
    };
    for (size_t at = find(0); at < data.size();) {
        const size_t begin = at + 3, next = find(begin);
        size_t end = next;
        while (end > begin && !data[end - 1]) --end;
        if (end > begin) f(data.subspan(begin, end - begin));
        at = next;
    }
}

struct FrameInfo {
    bool key = false;
    uint32_t group = 0;
    int64_t poc = 0;
};

class H264 {
public:
    Sps sps;
    std::vector<uint8_t> sps_nal, pps_nal;

    // Parses one chunk (= one access unit). Returns false if it holds no picture.
    bool index(Bytes unit, FrameInfo& out) {
        int pictures = 0;
        for_each_nal(unit, [&](Bytes nal) {
            const int kind = nal[0] & 0x1F;
            if (kind == 7 && sps_nal.empty()) {
                sps_nal.assign(nal.begin(), nal.end());
                sps = parse_sps(nal);
            } else if (kind == 8 && pps_nal.empty()) {
                pps_nal.assign(nal.begin(), nal.end());
            } else if ((kind == 1 || kind == 5) && nal.size() > 1 && (nal[1] & 0x80)) {
                if (++pictures > 1) throw Error("H.264: more than one frame per USM chunk");
                if (sps_nal.empty()) throw Error("H.264 without SPS (wrong key?)");
                out = slice(nal);
            }
        });
        return pictures == 1;
    }

    static void to_avcc(Bytes unit, std::string& out) {
        for_each_nal(unit, [&](Bytes nal) {
            if ((nal[0] & 0x1F) == 9) return;
            put(out, nal.size(), 4);
            out.append(reinterpret_cast<const char*>(nal.data()), nal.size());
        });
    }

    std::string avcc() const {
        if (sps_nal.size() < 4 || pps_nal.empty()) throw Error("No valid H.264 video (wrong key?)");
        std::string c{1, char(sps_nal[1]), char(sps_nal[2]), char(sps_nal[3]), char(0xFF), char(0xE1)};
        put(c, sps_nal.size(), 2);
        c.append(sps_nal.begin(), sps_nal.end());
        c.push_back(1);
        put(c, pps_nal.size(), 2);
        c.append(pps_nal.begin(), pps_nal.end());
        return c;
    }

private:
    FrameInfo slice(Bytes nal) {
        const bool idr = (nal[0] & 0x1F) == 5;
        if (idr) { ++group; prev_msb = prev_lsb = 0; }
        FrameInfo f{idr, group, count++};
        if (sps.poc_type == 0) {
            Bits b(nal.subspan(1));
            b.ue();
            b.ue();
            b.ue();
            if (sps.separate) b.u(2);
            b.u(sps.frame_num_bits);
            if (!sps.frame_only && b.u(1)) throw Error("Field-interlaced H.264 is not supported");
            if (idr) b.ue();
            const int64_t lsb = b.u(sps.lsb_bits), span = int64_t{1} << sps.lsb_bits;
            int64_t msb = prev_msb;
            if (lsb < prev_lsb && prev_lsb - lsb >= span / 2) msb += span;
            else if (lsb > prev_lsb && lsb - prev_lsb > span / 2) msb -= span;
            f.poc = msb + lsb;
            if (nal[0] & 0x60) { prev_msb = msb; prev_lsb = lsb; }
        }
        return f;
    }
    uint32_t group = 0;
    int64_t count = 0, prev_msb = 0, prev_lsb = 0;
};

// Strips the IVF headers from a chunk, leaving the VP9 frame.
inline Bytes vp9_payload(Bytes chunk) {
    if (chunk.size() >= 32 && chunk[0] == 'D' && chunk[1] == 'K') chunk = chunk.subspan(32);
    if (chunk.size() < 13) throw Error("Truncated VP9 chunk");
    const size_t size = chunk[0] | chunk[1] << 8 | chunk[2] << 16 | size_t(chunk[3]) << 24;
    if (size + 12 != chunk.size()) throw Error("VP9: expected one frame per USM chunk");
    return chunk.subspan(12);
}

inline int vp9_profile(uint8_t head) { return ((head >> 5) & 1) | (((head >> 4) & 1) << 1); }
inline bool vp9_keyframe(uint8_t head) {
    return vp9_profile(head) == 3 ? !(head & 0x06) : !(head & 0x0C);
}

} // namespace criweb
