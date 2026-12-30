#include "Vision.h"
#include <cassert>
#include <vector>
#include <cstdio>
int main() {
    using namespace vision;
    uint8_t edid[256] = {0,255,255,255,255,255,255,0};
    edid[126] = 1;
    auto checksum = [](uint8_t *p) {
        p[127] = 0;
        for (int i = 0; i < 127; ++i) p[127] -= p[i];
    };
    checksum(edid);
    auto cta = edid + 128;
    uint8_t blocks[] = {2,3,8,0,0xe3,6,4,1,0xe4,1,0x46,0xd0,0};
    memcpy(cta, blocks, sizeof blocks);
    checksum(cta);
    assert(hdr10WithoutDolby(edid, sizeof edid));
    assert(!hdr10WithoutDolby(edid, 128));
    cta[6] = 0;
    checksum(cta);
    assert(!hdr10WithoutDolby(edid, sizeof edid));
    cta[6] = 4;
    cta[2] = 13;
    checksum(cta);
    assert(!hdr10WithoutDolby(edid, sizeof edid));
    cta[2] = 12;
    checksum(cta);
    assert(!hdr10WithoutDolby(edid, sizeof edid));
    memcpy(cta + 8, "\xeb\x01\x46\xd0\x00\x48\x0a\x7e\x86\x60\x76\x94", 12);
    cta[2] = 20;
    checksum(cta);
    assert(!hdr10WithoutDolby(edid, sizeof edid));
    memcpy(edid + 8, "\x4c\x2d\x1b\x72", 4);
    checksum(edid);
    assert(hdr10WithoutDolby(edid, sizeof edid));
    cta[6] = 0;
    checksum(cta);
    assert(!hdr10WithoutDolby(edid, sizeof edid));
    std::vector<uint8_t> mp4 = {0, 0, 0, 13, 'd', 'v', 'v', 'C', 1, 0, 16, 53, 16};
    std::vector<uint8_t> mkv = {0,    0x41, 0xe7, 0x84, 'd', 'v', 'v', 'C',
                                0x41, 0xed, 0x85, 1,    0,   16,  53,  16};
    for (auto v : {mp4, mkv}) {
        bool mat = v.size() == mkv.size();
        for (size_t n = 0; n < v.size(); n++)
            assert(!inspect(v.data(), n, mat).eligible());
        auto read = [&]() { return inspect(v.data(), v.size(), mat); };
        assert(read().eligible() && read().profile == 8);
        assert(read().useHdr10Base(true) && !read().useHdr10Base(false));
        v.back() = 64;
        assert(!read().eligible());
        assert(!read().useHdr10Base(true));
        v.back() = 0;
        v[v.size() - 3] = 10;
        assert(read().eligible());
        assert(!read().useHdr10Base(true));
        v[v.size() - 2] = 49;
        assert(!read().eligible());
        v[v.size() - 2] = 55;
        v[v.size() - 3] = 14;
        assert(!read().dualLayer7());
        v.back() = 0x60;
        assert(read().dualLayer7());
        assert(read().useHdr10Base(true) && !read().useHdr10Base(false));
        for (int flag : {1, 2, 4}) {
            v[v.size() - 2] = 55 ^ flag;
            assert(!read().dualLayer7());
            assert(!read().useHdr10Base(true));
        }
        v[v.size() - 2] = 55;
        assert(!read().eligible());
    }
    uint8_t sample[] = {0, 0, 0, 6, 124, 1, 25, 0, 0, 0};
    assert(rpuSample(sample, sizeof sample));
    assert(!rpuSample(sample, sizeof sample - 1));
    sample[4] = 0x26;
    assert(!rpuSample(sample, sizeof sample));
    sample[4] = 124;
    sample[3] = 1;
    assert(rpuSample(sample, sizeof sample));
    sample[6] = 0;
    assert(!rpuSample(sample, sizeof sample));
    puts("DV 8.1, 5, 7, 8.4, absent RPU and truncation OK");
}
