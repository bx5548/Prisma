#pragma once
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <string>
#include "Burst.h"

namespace sound {
using Microsoft::WRL::ComPtr;
struct Endpoint {
    std::wstring label, id;
    bool preferred = false;
    bool display = false;
};
inline std::wstring idOf(IMMDevice *dev) {
    LPWSTR id = nullptr;
    if (!dev || FAILED(dev->GetId(&id)))
        return {};
    std::wstring result(id);
    CoTaskMemFree(id);
    return result;
}
inline ComPtr<IMMDeviceEnumerator> enumerator() {
    ComPtr<IMMDeviceEnumerator> en;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&en));
    return en;
}
inline std::vector<Endpoint> endpoints() {
    std::vector<Endpoint> result = {{L"Automática", L""}};
    auto en = enumerator();
    ComPtr<IMMDeviceCollection> col;
    if (!en || FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col)))
        return result;
    ComPtr<IMMDevice> current;
    en->GetDefaultAudioEndpoint(eRender, eMultimedia, &current);
    auto preferred = idOf(current.Get());
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {
        ComPtr<IMMDevice> dev;
        ComPtr<IPropertyStore> store;
        if (FAILED(col->Item(i, &dev)) || FAILED(dev->OpenPropertyStore(STGM_READ, &store)))
            continue;
        auto id = idOf(dev.Get());
        PROPVARIANT value = {};
        // PKEY_AudioEndpoint_FormFactor (not exported by all MinGW import libraries).
        constexpr PROPERTYKEY formKey = {
            {0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 0};
        bool display = SUCCEEDED(store->GetValue(formKey, &value)) && value.vt == VT_UI4 &&
                       value.ulVal == DigitalAudioDisplayDevice;
        PropVariantClear(&value);
        if (!id.empty() && SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) &&
            value.vt == VT_LPWSTR && value.pwszVal)
            result.push_back({value.pwszVal, id, id == preferred, display});
        PropVariantClear(&value);
    }
    std::stable_partition(result.begin() + 1, result.end(), [](auto &e) { return e.preferred; });
    return result;
}
inline WAVEFORMATEXTENSIBLE_IEC61937 carrier(Codec c, unsigned channels, unsigned rate) {
    WAVEFORMATEXTENSIBLE_IEC61937 wave = {};
    auto &ex = wave.FormatExt;
    bool hbr = c == Codec::truehd || c == Codec::hd;
    auto &f = ex.Format;
    f.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.nChannels = hbr ? 8 : 2;
    f.nSamplesPerSec = hbr || c == Codec::eac3 ? 192000 : 48000;
    f.nBlockAlign = 2 * f.nChannels;
    f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    f.wBitsPerSample = ex.Samples.wValidBitsPerSample = 16;
    f.cbSize = sizeof(wave) - sizeof(f);
    ex.dwChannelMask = channels == 8   ? KSAUDIO_SPEAKER_7POINT1
                       : channels == 6 ? KSAUDIO_SPEAKER_5POINT1
                                       : KSAUDIO_SPEAKER_STEREO;
    // KS subtypes for AC-3 and DTS use the wave GUID, the HDMI formats
    // use the CEA-861 namespace.
    DWORD type = c == Codec::ac3    ? 0x92
                 : c == Codec::dts  ? 8
                 : c == Codec::eac3 ? 10
                 : c == Codec::hd   ? 11
                                    : 12;
    ex.SubFormat = GUID{type,
                        WORD(c == Codec::ac3 || c == Codec::dts ? 0 : 0x0cea),
                        0x10,
                        {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
    wave.dwEncodedSamplesPerSec = rate;
    wave.dwEncodedChannelCount = channels;
    return wave;
}
inline HRESULT clientFor(const Endpoint &e, ComPtr<IAudioClient> &client) {
    auto en = enumerator();
    ComPtr<IMMDevice> dev;
    if (!en || FAILED(en->GetDevice(e.id.c_str(), &dev)))
        return AUDCLNT_E_DEVICE_INVALIDATED;
    return dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                         (void **)client.ReleaseAndGetAddressOf());
}
// IsFormatSupported can succeed even when another app owns the device.
// A shared client in the mix format detects this particular case
// without starting playback. Release it before negotiating passthrough.
inline bool occupied(const Endpoint &device) {
    ComPtr<IAudioClient> client;
    WAVEFORMATEX *mix = nullptr;
    if (FAILED(clientFor(device, client)) || FAILED(client->GetMixFormat(&mix)))
        return false;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 0, 0, mix, nullptr);
    CoTaskMemFree(mix);
    return hr == AUDCLNT_E_DEVICE_IN_USE;
}
inline bool supports(IAudioClient *client, WAVEFORMATEXTENSIBLE_IEC61937 &wave) {
    auto &ex = wave.FormatExt;
    if (client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &ex.Format, nullptr) == S_OK)
        return true;
    // Some drivers accept only the shorter WAVEFORMATEXTENSIBLE with
    // a carrier speaker mask. Keep the compressed subtype in both cases.
    ex.Format.cbSize = sizeof(ex) - sizeof(ex.Format);
    ex.dwChannelMask = ex.Format.nChannels == 8 ? KSAUDIO_SPEAKER_7POINT1_SURROUND : KSAUDIO_SPEAKER_STEREO;
    return client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &ex.Format, nullptr) == S_OK;
}
struct Route {
    int index;
    WAVEFORMATEXTENSIBLE_IEC61937 wave;
};
inline std::vector<Route> routes(const std::vector<Endpoint> &devices, int manual, Codec c, unsigned channels,
                                 unsigned rate) {
    std::vector<Route> list;
    bool hbr = c == Codec::truehd || c == Codec::hd;
    if (c == Codec::other || (rate != 48000 && !(hbr && (rate == 96000 || rate == 192000))))
        return list;
    for (int i = 1; i < int(devices.size()); ++i) {
        if (manual && i != manual)
            continue;
        ComPtr<IAudioClient> client;
        auto wave = carrier(c, channels ? channels : hbr ? 8 : 6, rate);
        if (SUCCEEDED(clientFor(devices[i], client)) && supports(client.Get(), wave))
            list.push_back({i, wave});
    }
    return list;
}
} // namespace sound
