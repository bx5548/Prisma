#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>

// Inspect only codec configuration records. A file name or an arbitrary
// HDR10 SEI must never be sufficient to label a stream as Dolby Vision.
namespace vision {
struct Config {
    int profile = 0, compat = 0;
    bool rpu = false, base = false, enhancement = false;
    bool eligible() const {
        return base && rpu && !enhancement &&
               ((profile == 8 && compat == 1) || (profile == 5 && compat == 0));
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
