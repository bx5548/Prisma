#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>
#include <deque>

namespace sound {
enum class Codec { other, ac3, eac3, truehd, dts, hd };
inline const wchar_t *name(Codec c) {
    switch (c) {
    case Codec::ac3:
        return L"Dolby Digital (AC-3)";
    case Codec::eac3:
        return L"Dolby Digital Plus (E-AC-3)";
    case Codec::truehd:
        return L"Dolby TrueHD";
    case Codec::dts:
        return L"DTS";
    case Codec::hd:
        return L"DTS-HD";
    default:
        return L"";
    }
}
using Bytes = std::vector<uint8_t>;
inline unsigned word(const uint8_t *p) {
    return p[0] * 256u + p[1];
}
inline void little(Bytes &dst, size_t i, unsigned v) {
    dst[i] = uint8_t(v);
    dst[i + 1] = uint8_t(v >> 8);
}
struct Burst {
    double pts;
    Bytes data;
};
struct Features {
    bool atmos = false, hd = false, ma = false, x = false;
};
// The JOC flag is in addbsi. Be conservative when optional mixing
// instructions use a layout that this header reader does not understand.
inline bool joc(const uint8_t *p, size_t n) {
    if (n < 10 || word(p) != 0x0b77 || (p[2] >> 3) || (p[5] >> 3) != 16 || p[4] >> 6)
        return false;
    size_t bit = 50;
    auto get = [&](unsigned k) {
        unsigned v = 0;
        if (bit + k > n * 8) {
            bit = n * 8 + 1;
            return 0u;
        }
        while (k--) {
            v = 2 * v + ((p[bit / 8] >> (7 - bit % 8)) & 1);
            ++bit;
        }
        return v;
    };
    unsigned acmod = (p[4] >> 1) & 7, count = (p[4] >> 4) & 3;
    if (!acmod)
        return false;
    if (get(1))
        bit += 8;
    if (get(1)) {
        if (acmod > 2)
            bit += 2;
        if (acmod > 2 && (acmod & 1))
            bit += 6;
        if (acmod & 4)
            bit += 6;
        if ((p[4] & 1) && get(1))
            bit += 5;
        if (get(1))
            bit += 6;
        if (get(1))
            bit += 6;
        auto mix = get(2);
        if (mix == 3)
            return false;
        bit += mix == 1 ? 5 : mix == 2 ? 12 : 0;
        if (acmod == 1 && get(1))
            bit += 14;
        if (get(1)) {
            constexpr unsigned blocks[] = {1, 2, 3, 6};
            for (unsigned i = 0; i < blocks[count]; ++i)
                if (!count || get(1))
                    bit += 5;
        }
    }
    if (get(1)) {
        bit += 5 + (acmod == 2 ? 4 : acmod >= 6 ? 2 : 0);
        if (get(1))
            bit += 8;
        ++bit;
    }
    if (count != 3)
        ++bit;
    return get(1) && get(6) == 1 && get(8) == 1 && bit + 8 <= n * 8;
}
// Input access units are in network order. IEC 61937 preambles and payload
// words are little endian on WASAPI. Never send this data to a PCM endpoint.
class Packer {
    Bytes group, mat;
    int blocks = 0, step = 0;
    double time = 0;
    uint16_t previous = 0;
    size_t pos = 0, origin = 0, occupied = 0;
    bool emit(unsigned type, unsigned length, size_t period, const uint8_t *p, size_t n, double pts) {
        if (length > 65535 || n > period - 8 || ready.size() >= 64)
            return false;
        Bytes b(period);
        little(b, 0, 0xf872);
        little(b, 2, 0x4e1f);
        little(b, 4, type);
        little(b, 6, length);
        for (size_t i = 0; i < n; ++i)
            b[8 + (i ^ 1)] = p[i];
        ready.push_back({pts, std::move(b)});
        return true;
    }
    // MAT 1.0 uses a 20 ms carrier with three reserved synchronization areas.
    // Count reserved bytes and the IEC header/gap in the input_timing clock.
    void startMat() {
        mat.assign(61424, 0);
        const uint8_t lead[] = {7,  158, 0,  3,   132, 1,   1,  1,   128, 0,
                                86, 165, 59, 244, 129, 131, 73, 128, 119, 224};
        const uint8_t mid[] = {195, 193, 66, 73, 59, 250, 130, 131, 73, 128, 119, 224};
        const uint8_t end[] = {195, 194, 192, 196, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 151, 17};
        memcpy(mat.data(), lead, sizeof lead);
        memcpy(mat.data() + 30708, mid, sizeof mid);
        memcpy(mat.data() + 61408, end, sizeof end);
    }
    bool finishMat() {
        if (!emit(22, 61424, 61440, mat.data(), mat.size(), time))
            return false;
        time += .020;
        origin += 61440;
        startMat();
        return true;
    }
    bool mlp(const uint8_t *p, size_t n, double pts) {
        while (n) {
            if (n < 8)
                return false;
            size_t bytes = (word(p) & 4095) * 2;
            if (bytes < 8 || bytes > n)
                return false;
            uint16_t stamp = uint16_t(word(p + 2));
            if (!memcmp(p + 4, "\xf8\x72\x6f\xba", 4)) {
                if (bytes < 12 || p[8] >> 4 > 2)
                    return false;
                step = 40 << (p[8] >> 4);
                // These fields are meaningful only inside a major sync header.
                if (bytes >= 32 && (p[20] >> 4) == 4 && (p[21] & 128))
                    features.atmos = true;
            }
            if (step) {
                if (mat.empty()) {
                    time = pts;
                    startMat();
                } else {
                    unsigned distance = uint16_t(stamp - previous) * 2560u / step;
                    if (distance > 61440)
                        return false;
                    pos += distance;
                }
                previous = stamp;
                size_t cursor = pos;
                if (cursor < origin || cursor < occupied)
                    return false;
                size_t used = 0;
                while (used < bytes) {
                    size_t offset = cursor - origin;
                    if (offset >= 61408) {
                        if (!finishMat())
                            return false;
                        cursor = std::max(cursor, origin);
                        continue;
                    }
                    if (offset < 20)
                        offset = 20;
                    if (offset >= 30708 && offset < 30720)
                        offset = 30720;
                    size_t take = std::min(bytes - used, (offset < 30708 ? 30708 : 61408) - offset);
                    memcpy(mat.data() + offset, p + used, take);
                    used += take;
                    cursor = origin + offset + take;
                }
                occupied = cursor;
                pts += 1.0 / 1200;
            }
            p += bytes;
            n -= bytes;
        }
        return true;
    }
    bool dolby(const uint8_t *p, size_t n, double pts) {
        while (n) {
            if (n < 7 || word(p) != 0x0b77 || (p[4] >> 6) != 0)
                return false;
            unsigned id = p[5] >> 3;
            size_t bytes;
            if (codec == Codec::ac3) {
                constexpr int rates[] = {32,  40,  48,  56,  64,  80,  96,  112, 128, 160,
                                         192, 224, 256, 320, 384, 448, 512, 576, 640};
                unsigned code = p[4] >> 1;
                if (code >= 19 || id > 8)
                    return false;
                bytes = rates[code] * 4;
                if (bytes > n || !emit(1 | ((p[5] & 7) << 8), unsigned(bytes * 8), 6144, p, bytes, pts))
                    return false;
                pts += .032;
            } else {
                bytes = ((word(p + 2) & 2047) + 1) * 2;
                if (id < 11 || id > 16 || bytes < 7 || bytes > n || (p[2] >> 6) == 3)
                    return false;
                if (!features.atmos)
                    features.atmos = joc(p, bytes);
                // Dependent substreams follow their independent frame, sometimes
                // in the next sample. Delay emission until the next independent AU.
                if ((p[2] >> 6) != 1 && !(p[2] & 0x38)) {
                    if (blocks == 6 && !flush())
                        return false;
                    if (!blocks)
                        time = pts;
                    constexpr int count[] = {1, 2, 3, 6};
                    int add = count[(p[4] >> 4) & 3];
                    blocks += add;
                    pts += add / 187.5;
                }
                if (!blocks || blocks > 6 || group.size() + bytes > 24568)
                    return false;
                group.insert(group.end(), p, p + bytes);
            }
            p += bytes;
            n -= bytes;
        }
        return true;
    }
    bool dts(const uint8_t *p, size_t n, double pts) {
        if (n < 12 || memcmp(p, "\x7f\xfe\x80\x01", 4) || ((p[8] >> 2) & 15) != 13)
            return false;
        size_t core = ((word(p + 5) & 1023) << 4) + (p[7] >> 4) + 1;
        int samples = (((word(p + 4) >> 2) & 127) + 1) * 32;
        if (core < 12 || core > n || (samples != 512 && samples != 1024 && samples != 2048))
            return false;
        size_t extra = (core + 3) & ~size_t(3);
        if (extra + 4 <= n && !memcmp(p + extra, "\x64\x58\x20\x25", 4)) {
            features.hd = true;
            for (size_t j = extra + 4; j + 4 <= n; ++j) {
                uint32_t sync = (word(p + j) << 16) | word(p + j + 2);
                if (sync == 0x41a29547)
                    features.ma = true;
                if (sync == 0x02000850 || (sync >= 0xf14000d0 && sync <= 0xf14000d4))
                    features.x = true;
            }
        }
        if (codec == Codec::dts) {
            if (n > ((core + 3) & ~size_t(3)))
                return false;
            return emit(samples == 512    ? 11
                        : samples == 1024 ? 12
                                          : 13,
                        unsigned(core * 8), samples * 4, p, core, pts);
        }
        // Type IV carries core and extensions together, including XLL and DTS:X.
        if (samples > 1024 || n + 20 > size_t(samples) * 64)
            return false;
        Bytes body = {1, 0, 0, 0, 0, 0, 0, 0, 254, 254, uint8_t(n >> 8), uint8_t(n)};
        body.insert(body.end(), p, p + n);
        unsigned length = ((unsigned(body.size()) + 23) & ~15u) - 8;
        return emit(17 | ((samples == 512 ? 4 : 5) << 8), length, samples * 64, body.data(), body.size(),
                    pts);
    }

  public:
    Codec codec;
    Features features;
    std::deque<Burst> ready;
    explicit Packer(Codec c) : codec(c) {}
    bool push(const uint8_t *p, size_t n, double pts) {
        if (!n || n > 262144)
            return false;
        switch (codec) {
        case Codec::truehd:
            return mlp(p, n, pts);
        case Codec::ac3:
        case Codec::eac3:
            return dolby(p, n, pts);
        case Codec::hd:
        case Codec::dts:
            return dts(p, n, pts);
        default:
            return false;
        }
    }
    bool flush() {
        if (blocks == 6) {
            if (!emit(21, unsigned(group.size()), 24576, group.data(), group.size(), time))
                return false;
            group.clear();
            blocks = 0;
        }
        if (!mat.empty()) {
            if (!finishMat())
                return false;
            mat.clear();
        }
        return !blocks;
    }
};
} // namespace sound
