#define NOMINMAX
#include <windows.h>
#include "Endpoint.h"
#include "Matroska.h"
#include <cassert>
#include <cstdio>
using namespace sound;
static unsigned le(const Bytes &b, size_t i) { return b[i] + 256 * b[i + 1]; }
static void check(const Packer &p, unsigned pc, unsigned pd, size_t size) {
    assert(!p.ready.empty());
    auto &b = p.ready.front().data;
    assert(b.size() == size && le(b, 0) == 0xf872 && le(b, 2) == 0x4e1f && le(b, 4) == pc && le(b, 6) == pd);
}
int main() {
    // Same MKV header over a bounded byte stream and over a chunked GET.
    // An unknown HTTP length must not hide track numbers or languages.
    Bytes header = {0x1a,0x45,0xdf,0xa3,0x80, 0x18,0x53,0x80,0x67,0xff,
                    0x16,0x54,0xae,0x6b,0x99, 0xae,0x97,
                    0xd7,0x81,3, 0x83,0x81,2, 0x86,0x88,'A','_','T','R','U','E','H','D',
                    0x22,0xb5,0x9c,0x83,'e','n','g', 0x1f,0x43,0xb6,0x75,0xff};
    header.resize(128);
    for (uint64_t length : {uint64_t(header.size()), uint64_t(INT64_MAX)}) {
        mkv::File file([&](uint64_t offset, uint8_t *dest, size_t count) {
            if (offset > header.size() || count > header.size() - offset) return false;
            memcpy(dest, header.data() + offset, count);
            return true;
        }, length);
        assert(file.open() && file.audio.size() == 1);
        assert(file.audio[0].number == 3 && file.audio[0].language == "eng");
        assert(file.audio[0].codec == Codec::truehd);
    }
    Bytes ac(128);
    ac[0] = 11;
    ac[1] = 119;
    ac[5] = 64;
    Packer a(Codec::ac3);
    for (size_t n = 0; n < ac.size(); ++n)
        assert(!a.push(ac.data(), n, 0));
    assert(a.push(ac.data(), ac.size(), 1));
    check(a, 1, 1024, 6144);
    assert(le(a.ready[0].data, 8) == 0x0b77);
    Bytes dd(16);
    dd[0] = 11;
    dd[1] = 119;
    dd[3] = 7;
    dd[4] = 4;
    dd[5] = 128;
    Packer plus(Codec::eac3);
    for (int i = 0; i < 6; ++i)
        assert(plus.push(dd.data(), dd.size(), i / 187.5));
    dd[2] = 64;
    assert(plus.push(dd.data(), dd.size(), 0));
    assert(plus.flush());
    check(plus, 21, 112, 24576);
    dd[2] = 0;
    dd[4] = 0x3f;
    // Independent 5.1, no mixing metadata, addbsil=1, JOC flag.
    dd[6] = 4;
    dd[7] = 16;
    dd[8] = 16;
    assert(joc(dd.data(), dd.size()));
    dd[8] = 0;
    assert(!joc(dd.data(), dd.size()));

    Bytes core(100);
    core[0] = 127;
    core[1] = 254;
    core[2] = 128;
    core[3] = 1;
    core[5] = 60;
    core[6] = 6;
    core[7] = 48;
    core[8] = 52;
    Packer d(Codec::dts);
    assert(d.push(core.data(), core.size(), 0));
    check(d, 11, 800, 2048);
    core.insert(core.end(), {0x64, 0x58, 0x20, 0x25, 0x41, 0xa2, 0x95, 0x47, 2, 0, 8, 0x50});
    assert(!d.push(core.data(), core.size(), 0));
    Packer hd(Codec::hd);
    assert(hd.push(core.data(), core.size(), 0));
    check(hd, 0x411, 136, 32768);
    assert(hd.features.hd && hd.features.x && hd.features.ma);
    assert(le(hd.ready[0].data, 18) == core.size());
    for (size_t i = 0; i < core.size(); ++i)
        assert(hd.ready[0].data[20 + (i ^ 1)] == core[i]);

    Packer mat(Codec::truehd);
    Bytes unit(32);
    unit[1] = 16;
    unit[4] = 248;
    unit[5] = 114;
    unit[6] = 111;
    unit[7] = 186;
    unit[20] = 64;
    unit[21] = 128;
    for (int i = 0; i < 48; ++i) {
        uint16_t t = uint16_t(65500 + i * 40);
        unit[2] = uint8_t(t >> 8);
        unit[3] = uint8_t(t);
        assert(mat.push(unit.data(), unit.size(), i / 1200.));
    }
    assert(mat.flush() && mat.ready.size() == 2 && mat.features.atmos);
    check(mat, 22, 61424, 61440);
    auto &first = mat.ready.front().data;
    assert(le(first, 8) == 0x079e && le(first, 30716) == 0xc3c1 && le(first, 61416) == 0xc3c2);
    assert(le(first, 28) == 16 && le(first, 2568) == 16 && le(first, 30728) == 16);
    assert(std::abs(mat.ready[1].pts - .020) < .00001);
    Packer plain(Codec::truehd);
    unit[20] = 48;
    assert(plain.push(unit.data(), unit.size(), 0));
    unit[4] = 0;
    unit[20] = 64;
    unit[3] += 40;
    assert(plain.push(unit.data(), unit.size(), .001) && !plain.features.atmos);
    auto wave = carrier(Codec::truehd, 8, 48000);
    assert(wave.FormatExt.Format.nChannels == 8 && wave.FormatExt.Format.nSamplesPerSec == 192000);
    assert(wave.FormatExt.SubFormat.Data1 == 12 && wave.FormatExt.SubFormat.Data2 == 0xcea);
    assert(carrier(Codec::eac3, 6, 48000).FormatExt.Format.nAvgBytesPerSec == 768000);
    assert(carrier(Codec::ac3, 6, 48000).FormatExt.Format.nAvgBytesPerSec == 192000);
    Bytes lace = {1};
    for (int i = 0; i < 2; ++i)
        lace.insert(lace.end(), ac.begin(), ac.end());
    Packer laced(Codec::ac3);
    assert(mkv::Reader::split(lace, 0, 2, 0, laced) && laced.ready.size() == 2);
    assert(!mkv::Reader::split(Bytes{2, 255}, 0, 1, 0, laced));
    assert(!mkv::Reader::split(Bytes{2, 0}, 0, 3, 0, laced));
    puts("AC-3, E-AC-3/JOC, TrueHD/MAT, DTS core/HD/XLL/X, WASAPI carriers, lacing OK");
}
