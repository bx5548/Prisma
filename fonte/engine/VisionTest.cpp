#include "Vision.h"
#include <cassert>
#include <vector>
#include <cstdio>
int main() {
    using namespace vision;
    std::vector<uint8_t> mp4 = {0, 0, 0, 13, 'd', 'v', 'v', 'C', 1, 0, 16, 53, 16};
    std::vector<uint8_t> mkv = {0,    0x41, 0xe7, 0x84, 'd', 'v', 'v', 'C',
                                0x41, 0xed, 0x85, 1,    0,   16,  53,  16};
    for (auto v : {mp4, mkv}) {
        bool mat = v.size() == mkv.size();
        for (size_t n = 0; n < v.size(); n++)
            assert(!inspect(v.data(), n, mat).eligible());
        auto read = [&]() { return inspect(v.data(), v.size(), mat); };
        assert(read().eligible() && read().profile == 8);
        v.back() = 64;
        assert(!read().eligible());
        v.back() = 0;
        v[v.size() - 3] = 10;
        assert(read().eligible());
        v[v.size() - 2] = 49;
        assert(!read().eligible());
        v[v.size() - 2] = 55;
        v[v.size() - 3] = 14;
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
