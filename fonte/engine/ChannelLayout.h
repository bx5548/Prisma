#pragma once
#include <string>
#include <string_view>

namespace sound {
inline std::wstring layoutName(unsigned total, unsigned lfe, unsigned height) {
    if (!total || total < lfe + height) return L"";
    auto name = std::to_wstring(total - lfe - height) + L"." + std::to_wstring(lfe);
    if (height) name += L"." + std::to_wstring(height);
    return name;
}

inline unsigned speakerCount(unsigned mask) {
    unsigned n = 0;
    for (; mask; mask &= mask - 1) ++n;
    return n;
}

inline std::wstring waveLayout(unsigned channels, unsigned mask = 0) {
    // WAVEFORMATEXTENSIBLE: LFE is bit 3 and top speakers occupy bits 11–17.
    if (mask && !(mask & ~0x3ffffu) && speakerCount(mask) == channels)
        return layoutName(channels, (mask >> 3) & 1, speakerCount(mask & 0x3f800));
    switch (channels) {
    case 0: return L"";
    case 1: return L"1.0";
    case 2: return L"2.0";
    case 6: return L"5.1";
    case 8: return L"7.1";
    case 10: return L"7.1.2";
    case 12: return L"7.1.4";
    case 14: return L"9.1.4";
    case 16: return L"11.1.4";
    default: return std::to_wstring(channels) + L" canais";
    }
}

inline std::wstring mpvLayout(std::string_view map, unsigned count = 0) {
    auto base = map.substr(0, map.find('('));
    if (base == "mono") return L"1.0";
    if (base == "stereo") return L"2.0";
    if (base == "quad") return L"4.0";
    if (base == "hexagonal") return L"6.0";
    if (base == "octagonal") return L"8.0";
    if (base == "downmix") return L"2.0";
    if (base.size() >= 3 && base.find('.') != base.npos &&
        base.find_first_not_of("0123456789.") == base.npos)
        return std::wstring(base.begin(), base.end());

    // libmpv can report explicit speaker positions instead of a preset.
    unsigned total = 0, lfe = 0, top = 0;
    while (!map.empty()) {
        auto end = map.find('+');
        auto ch = map.substr(0, end);
        if (ch == "lfe" || ch == "lfe2") ++lfe;
        else if (ch == "tfl" || ch == "tfr" || ch == "tfc" || ch == "tc" ||
                 ch == "tbl" || ch == "tbr" || ch == "tbc" || ch == "tsl" || ch == "tsr") ++top;
        else if (ch != "fl" && ch != "fr" && ch != "fc" && ch != "bl" && ch != "br" &&
                 ch != "sl" && ch != "sr" && ch != "bc" && ch != "flc" && ch != "frc" &&
                 ch != "wl" && ch != "wr" && ch != "sdl" && ch != "sdr")
            return waveLayout(count);
        ++total;
        if (end == map.npos) break;
        map.remove_prefix(end + 1);
    }
    return total && (!count || total == count) ? layoutName(total, lfe, top) : waveLayout(count);
}
}
