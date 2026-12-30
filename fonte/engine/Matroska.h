#pragma once
#include "Burst.h"
#include <string>
#include <cmath>
#include <functional>

namespace mkv {
using sound::Bytes;
using sound::Codec;
struct Track {
    uint64_t number = 0;
    Codec codec = Codec::other;
    std::string language = "eng";
    std::string codecId;
    unsigned rate = 48000, channels = 0;
    bool primary = true;
    sound::Features features;
};
struct Chapter {
    double start;
    std::string title;
};
struct Node {
    uint64_t id, data, end;
};
using Read = std::function<bool(uint64_t, uint8_t *, size_t)>;
struct File {
    Read read;
    uint64_t end, base = 0, first = 0, cues = 0, scale = 1000000;
    std::vector<Track> audio;
    File(Read r, uint64_t size) : read(std::move(r)), end(size) {}
    static unsigned width(uint8_t b) {
        if (!b)
            return 0;
        unsigned k = 1;
        while (!(b & 128)) {
            ++k;
            b <<= 1;
        }
        return k;
    }
    static uint64_t integer(const uint8_t *p, size_t n) {
        uint64_t v = 0;
        while (n--)
            v = (v << 8) | *p++;
        return v;
    }
    bool node(uint64_t at, uint64_t limit, Node &e) {
        uint8_t p[12] = {};
        if (at >= limit || !read(at, p, std::min<uint64_t>(limit - at, sizeof p)))
            return false;
        unsigned a = width(p[0]);
        if (!a || a > 4)
            return false;
        unsigned b = width(p[a]);
        if (!b || a + b > limit - at)
            return false;
        e.id = integer(p, a);
        e.data = at + a + b;
        auto mask = (uint64_t(1) << (b * 7)) - 1;
        auto n = integer(p + a, b) & mask;
        if (n == mask && (e.id == 0x18538067 || e.id == 0x1f43b675))
            n = limit - e.data;
        if (n > limit - e.data)
            return false;
        e.end = e.data + n;
        return true;
    }
    template <class Fn> void children(Node parent, Fn visit, unsigned max = 4096) {
        Node e;
        for (auto at = parent.data; max-- && node(at, parent.end, e); at = e.end)
            visit(e);
    }
    uint64_t num(Node e) {
        uint8_t data[8];
        size_t n = e.end - e.data;
        return n <= 8 && read(e.data, data, n) ? integer(data, n) : 0;
    }
    std::string str(Node e) {
        size_t n = e.end - e.data;
        std::string s(n <= 64 ? n : 0, 0);
        if (!s.empty() && read(e.data, (uint8_t *)s.data(), s.size()))
            return s;
        return {};
    }
    void track(Node entry) {
        Track t;
        uint64_t kind = 0, transfer = 0, primaries = 0;
        bool encoded = false;
        std::string id;
        children(entry, [&](Node f) {
            switch (f.id) {
            case 0xd7:
                t.number = num(f);
                break;
            case 0x83:
                kind = num(f);
                break;
            case 0x88:
                t.primary = num(f) != 0;
                break;
            case 0x86:
                id = str(f);
                break;
            case 0x22b59c:
                t.language = str(f);
                break;
            case 0x6d80:
                encoded = true;
                break;
            case 0xe0: // Video / Colour
                children(f, [&](Node v) {
                    if (v.id == 0x55b0)
                        children(v, [&](Node colour) {
                            if (colour.id == 0x55ba) transfer = num(colour);
                            if (colour.id == 0x55bb) primaries = num(colour);
                        });
                });
                break;
            case 0xe1:
                children(f, [&](Node a) {
                    if (a.id == 0x9f)
                        t.channels = unsigned(num(a));
                    if (a.id == 0xb5) {
                        auto raw = num(a);
                        double hz = 0;
                        if (a.end - a.data == 4) {
                            uint32_t bits = uint32_t(raw);
                            float v;
                            memcpy(&v, &bits, 4);
                            hz = v;
                        }
                        if (a.end - a.data == 8)
                            memcpy(&hz, &raw, 8);
                        t.rate = hz >= 8000 && hz <= 192000 ? unsigned(hz) : 0;
                    }
                });
                break;
            }
        });
        if (!t.number)
            return;
        if (kind == 1) {
            ++videoCount;
            hdr10 = videoCount == 1 && transfer == 16 && primaries == 9;
        }
        if (kind != 2 || audio.size() >= 256)
            return;
        t.codecId = id;
        if (!encoded && t.channels <= 8) {
            if (id == "A_TRUEHD")
                t.codec = Codec::truehd;
            if (id == "A_DTS")
                t.codec = Codec::dts;
            if (id == "A_DTS/LOSSLESS" || id == "A_DTS/EXPRESS")
                t.codec = id == "A_DTS/LOSSLESS" ? Codec::hd : Codec::other;
            if (id == "A_AC3")
                t.codec = Codec::ac3;
            if (id == "A_EAC3")
                t.codec = Codec::eac3;
        }
        if (t.language.size() > 12 ||
            t.language.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-0123456789") !=
                std::string::npos)
            t.language.clear();
        audio.push_back(t);
    }
    unsigned videoCount = 0;
    bool hdr10 = false;
    std::vector<Chapter> chapters;
    void readEdition(Node edition) {
        bool skip = false;
        children(edition, [&](Node atom) {
            if ((atom.id == 0x45bd || atom.id == 0x45dd) && num(atom))
                skip = true; // Hidden or ordered edition
            if (skip || atom.id != 0xb6 || chapters.size() >= 1024)
                return;
            Chapter chapter{-1, {}};
            bool visible = true;
            children(atom, [&](Node field) {
                if (field.id == 0x91 && field.end > field.data && field.end - field.data <= 8)
                    chapter.start = num(field) / 1e9;
                if ((field.id == 0x98 && num(field)) || (field.id == 0x4598 && !num(field)) || field.id == 0x6e67)
                    visible = false;
                if (field.id == 0x80 && chapter.title.empty())
                    children(field, [&](Node display) {
                        if (display.id == 0x85)
                            chapter.title = str(display);
                    }, 16);
            }, 64);
            if (visible && chapter.start >= 0)
                chapters.push_back(chapter);
        });
        if (skip) chapters.clear();
    }
    bool open() {
        Node e;
        if (!node(0, end, e) || e.id != 0x1a45dfa3 || !node(e.end, end, e) || e.id != 0x18538067)
            return false;
        base = e.data;
        end = e.end;
        auto at = base;
        for (int i = 0; i < 128 && node(at, end, e); ++i, at = e.end) {
            if (e.id == 0x1f43b675) {
                first = at;
                break;
            }
            if (e.end - e.data > 4194304)
                continue;
            if (e.id == 0x1043a770)
                children(e, [&](Node edition) {
                    if (edition.id == 0x45b9 && chapters.empty())
                        readEdition(edition);
                }, 32);
            if (e.id == 0x1654ae6b)
                children(
                    e,
                    [&](Node f) {
                        if (f.id == 0xae)
                            track(f);
                    },
                    256);
            if (e.id == 0x1549a966)
                children(e, [&](Node f) {
                    if (f.id == 0x2ad7b1)
                        scale = num(f);
                });
            if (e.id == 0x1c53bb6b)
                cues = at;
            if (e.id == 0x114d9b74)
                children(e, [&](Node f) {
                    uint64_t id = 0, off = 0;
                    if (f.id == 0x4dbb)
                        children(f, [&](Node g) {
                            if (g.id == 0x53ab)
                                id = num(g);
                            if (g.id == 0x53ac)
                                off = num(g);
                        });
                    if (id == 0x1c53bb6b && off < end - base)
                        cues = base + off;
                });
        }
        return first && scale && scale <= 1000000000;
    }
    double seconds(uint64_t ticks) const { return ticks * (scale * 1e-9); }
    uint64_t seek(double target) {
        uint64_t result = first;
        Node index;
        if (target < 1 || !cues || !node(cues, end, index) || index.id != 0x1c53bb6b ||
            index.end - index.data > 16777216)
            return result;
        Node point;
        auto at = index.data;
        for (int i = 0; i < 250000 && node(at, index.end, point); ++i, at = point.end) {
            if (point.id != 0xbb)
                continue;
            uint64_t t = 0, off = 0;
            children(
                point,
                [&](Node f) {
                    if (f.id == 0xb3)
                        t = num(f);
                    if (f.id == 0xb7)
                        children(
                            f,
                            [&](Node g) {
                                if (g.id == 0xf1)
                                    off = num(g);
                            },
                            32);
                },
                32);
            if (seconds(t) > target - .25)
                break;
            if (off && off < end - base)
                result = base + off;
        }
        return result;
    }
};
struct Reader {
    File &file;
    uint64_t number, next, at = 0, limit = 0, ticks = 0;
    Reader(File &f, uint64_t id, double target) : file(f), number(id), next(f.seek(target)) {}
    template <class Receiver>
    static bool split(const Bytes &b, size_t i, unsigned mode, double pts, Receiver &out) {
        if (i >= b.size())
            return false;
        size_t frames = mode ? b[i++] + 1u : 1;
        size_t sizes[256] = {}, total = 0;
        for (size_t k = 0; k + 1 < frames; ++k) {
            if (i >= b.size())
                return false;
            if (mode == 1) {
                do {
                    if (i >= b.size())
                        return false;
                    sizes[k] += b[i];
                } while (b[i++] == 255);
            } else if (mode == 2)
                sizes[k] = (b.size() - i) / frames;
            else {
                unsigned w = File::width(b[i]);
                if (!w || w > b.size() - i)
                    return false;
                auto mask = (uint64_t(1) << (w * 7)) - 1;
                auto value = File::integer(&b[i], w) & mask;
                sizes[k] = k ? sizes[k - 1] + value - (mask >> 1) : value;
                i += w;
            }
            if (!sizes[k] || sizes[k] > b.size() - total)
                return false;
            total += sizes[k];
        }
        if (total >= b.size() - i)
            return false;
        sizes[frames - 1] = b.size() - i - total;
        for (size_t k = 0; k < frames; ++k) {
            auto &v = b[i];
            if (!out.push(&v, sizes[k], pts))
                return false;
            if (out.codec == Codec::ac3)
                pts += .032;
            if (out.codec == Codec::eac3) {
                constexpr int count[] = {1, 2, 3, 6};
                pts += count[(b[i + 4] >> 4) & 3] / 187.5;
            }
            if (out.codec == Codec::dts || out.codec == Codec::hd)
                pts += (((sound::word(&v + 4) >> 2) & 127) + 1) / 1500.;
            i += sizes[k];
        }
        return true;
    }
    template <class Receiver> int packet(Receiver &out) {
        Node e;
        for (int count = 0; count < 20000; count++) {
            if (at >= limit) {
                if (next >= file.end)
                    return 0;
                if (!file.node(next, file.end, e))
                    return -1;
                next = e.end;
                if (e.id == 0x1f43b675) {
                    at = e.data;
                    limit = e.end;
                }
                continue;
            }
            if (!file.node(at, limit, e))
                return -1;
            at = e.end;
            if (e.id == 0xe7)
                ticks = file.num(e);
            if (e.id == 0xa0)
                file.children(
                    e,
                    [&](Node f) {
                        if (f.id == 0xa1)
                            e = f;
                    },
                    32);
            if (e.id != 0xa3 && e.id != 0xa1)
                continue;
            uint8_t head[11] = {};
            auto n = e.end - e.data;
            if (n < 5 || !file.read(e.data, head, std::min<uint64_t>(n, 11)))
                return -1;
            unsigned w = File::width(head[0]);
            if (!w || n <= w + 3)
                return -1;
            if ((File::integer(head, w) & ((uint64_t(1) << (7 * w)) - 1)) != number)
                continue;
            if (n > 1048576)
                return -1;
            Bytes b(n);
            if (!file.read(e.data, b.data(), n))
                return -1;
            double pts = file.seconds(ticks) + int16_t(sound::word(head + w)) * (file.scale * 1e-9);
            return split(b, w + 3, (head[w + 2] >> 1) & 3, pts, out) ? 1 : -1;
        }
        return -1;
    }
};
} // namespace mkv
