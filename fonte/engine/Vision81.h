#pragma once
#include <memory>
#include <vector>
#include <atomic>

extern "C" size_t prisma_rpu81(const uint8_t *, size_t, uint8_t *, size_t);

namespace vision {
struct Conversion {
    std::atomic<unsigned> converted{0}, removed{0}, frames{0};
    std::atomic<HRESULT> error{S_OK};
};

// Keep the original HEVC framing. A valid four-byte length can itself look
// like a three-byte start code, so check the entire length chain first.
inline bool lengthPrefixed(const BYTE *p, size_t n) {
    while (n) {
        if (n < 6) return false;
        size_t len = be(p);
        if (len < 2 || len > n - 4) return false;
        n -= len + 4;
        p += len + 4;
    }
    return true;
}
inline size_t startCode(const BYTE *p, size_t at, size_t n) {
    for (; at + 3 <= n; ++at)
        if (p[at] == 0 && p[at+1] == 0 && (p[at+2] == 1 ||
            (p[at+2] == 0 && at + 4 <= n && p[at+3] == 1))) return at;
    return n;
}

struct AccessUnit {
    std::vector<BYTE> bytes;
    std::vector<DWORD> sizes;
    unsigned rpu = 0, el = 0;
    bool picture = false;
    bool convert(const BYTE *p, size_t n) {
        if (n < 5 || n > 64u*1024*1024) return false;
        const bool lengths = lengthPrefixed(p, n);
        if (!lengths && startCode(p, 0, n) != 0) return false;
        size_t copy = 0;
        for (size_t at=0; at<n;) {
            size_t prefix = lengths || p[at+2]==0 ? 4 : 3;
            size_t begin = at + prefix;
            size_t end = lengths ? begin + be(p+at) : startCode(p, begin, n);
            if (end < begin+2 || (p[begin]&0x80) || !(p[begin+1]&7)) return false;
            unsigned type = p[begin] >> 1;
            if (type <= 31) picture = true;
            if (type == 62 || type == 63) {
                if (bytes.empty()) bytes.reserve(n);
                bytes.insert(bytes.end(),p+copy,p+at);
                copy = end;
                if (type == 63) ++el;
                else {
                    size_t offset = bytes.size();
                    bytes.insert(bytes.end(),p+at,p+begin);
                    size_t data = bytes.size();
                    bytes.resize(data + 65536);
                    auto len = prisma_rpu81(p+begin,end-begin,bytes.data()+data,65536);
                    if (!len) return false;
                    bytes.resize(data + len);
                    if (lengths)
                        for (unsigned k=0; k<4; ++k) bytes[offset+k] = BYTE(len >> (24-8*k));
                    sizes.push_back(DWORD(prefix + len));
                    ++rpu;
                }
            }
            if (type != 62 && type != 63) sizes.push_back(DWORD(end-at));
            at = end;
        }
        if (copy) bytes.insert(bytes.end(),p+copy,p+n);
        return !copy || !bytes.empty();
    }
};
} // namespace vision
