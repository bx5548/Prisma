#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>

// Inspect only codec configuration records. A file name or an arbitrary
// HDR10 SEI must never be sufficient to label a stream as Dolby Vision.
namespace vision {
// Require a complete EDID. A missing extension can hide Dolby capability.
inline bool hdr10WithoutDolby(const uint8_t *data, size_t size) {
    if (size < 128 || memcmp(data, "\0\xff\xff\xff\xff\xff\xff\0", 8) ||
        size != 128u * (1u + data[126]))
        return false;
    bool hdr = false;
    for (size_t offset = 0; offset < size; offset += 128) {
        auto p = data + offset;
        uint8_t sum = 0;
        for (int i = 0; i < 128; ++i)
            sum += p[i];
        if (sum) return false;
        if (!offset || p[0] != 2 || !p[2]) continue;
        size_t end = p[2];
        if (end < 4 || end > 127) return false;
        for (size_t i = 4; i < end;) {
            int tag = p[i] >> 5;
            size_t n = p[i++] & 31;
            if (i + n > end) return false;
            auto block = p + i;
            // CTA static HDR metadata, PQ and metadata type 1.
            if (tag == 7 && n >= 3 && block[0] == 6 && (block[1] & 4) && (block[2] & 1))
                hdr = true;
            // SAM721B reports this DV block even on the user's HDR10-only path.
            // Ignore just that signature, still requiring PQ and type 1 metadata.
            if (tag == 7 && n == 11 && !memcmp(data + 8, "\x4c\x2d\x1b\x72", 4) &&
                !memcmp(block, "\x01\x46\xd0\x00\x48\x0a\x7e\x86\x60\x76\x94", 11)) {
                i += n;
                continue;
            }
            if ((tag == 7 && n >= 4 && block[0] == 1 &&
                 !memcmp(block + 1, "\x46\xd0\0", 3)) ||
                (tag == 3 && n >= 3 && !memcmp(block, "\x46\xd0\0", 3)))
                return false;
            i += n;
        }
    }
    return hdr;
}
struct Config {
    int profile = 0, compat = 0;
    bool rpu = false, base = false, enhancement = false;
    // Request the original dual-layer descriptor only when both layers and RPU are declared.
    bool dualLayer7() const {
        return profile == 7 && compat == 6 && base && enhancement && rpu;
    }
    bool eligible() const {
        return base && rpu && !enhancement &&
               ((profile == 8 && compat == 1) || (profile == 5 && compat == 0));
    }
    bool useHdr10Base(bool hdr10Only) const {
        return hdr10Only && (dualLayer7() || (profile == 8 && eligible()));
    }
};
inline uint32_t be(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
// HEVC layer 0, temporal_id_plus1=1, type 62, Dolby RPU prefix 0x19.
// This is a bounded signature check, not validation of the RPU payload.
inline bool rpuSample(const uint8_t *p, size_t n) {
    for (size_t i = 4; i + 4 <= n; i++) {
        if (p[i] != 0x7c || p[i + 1] != 0x01 || p[i + 2] != 0x19)
            continue;
        uint32_t size = be(p + i - 4);
        if (size == 1 || (size >= 6 && size <= n - i && size <= 65535))
            return true;
    }
    return false;
}
inline Config record(const uint8_t *p, size_t n) {
    if (n < 5 || p[0] != 1 || p[1] > 1)
        return {};
    return {p[2] >> 1, p[4] >> 4, bool(p[3] & 4), bool(p[3] & 1), bool(p[3] & 2)};
}
inline bool marker(const uint8_t *p) { return !memcmp(p, "dvcC", 4) || !memcmp(p, "dvvC", 4); }
inline size_t vint(const uint8_t *p, size_t n, size_t &v) {
    if (!n || !p[0])
        return 0;
    size_t k = 1, mask = 128;
    while (!(p[0] & mask)) {
        mask >>= 1;
        ++k;
    }
    if (k > n || k > 4)
        return 0;
    v = p[0] & (mask - 1);
    for (size_t i = 1; i < k; i++)
        v = (v << 8) | p[i];
    return k;
}
inline Config inspect(const uint8_t *p, size_t n, bool mkv) {
    for (size_t i = 4; i + 9 <= n; i++) {
        if (!marker(p + i))
            continue;
        if (!mkv) {
            const size_t length = be(p + i - 4);
            if (length >= 13 && length <= 128 && length <= n - (i - 4)) {
                auto cfg = record(p + i + 4, length - 8);
                if (cfg.profile)
                    return cfg;
            }
        } else {
            // Matroska BlockAddIDType (41e7) then BlockAddIDExtraData (41ed).
            if (p[i - 3] != 0x41 || p[i - 2] != 0xe7 || p[i - 1] != 0x84)
                continue;
            for (size_t j = i + 4; j + 3 <= n && j < i + 128; j++) {
                if (p[j] != 0x41 || p[j + 1] != 0xed)
                    continue;
                size_t bytes = 0, sz = vint(p + j + 2, n - j - 2, bytes);
                if (sz && bytes <= 128 && bytes <= n - j - 2 - sz)
                    return record(p + j + 2 + sz, bytes);
            }
        }
    }
    return {};
}
} // namespace vision
