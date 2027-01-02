#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winhttp.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dcomp.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
extern "C" HRESULT WINAPI MFCreateMFByteStreamOnStream(IStream *, IMFByteStream **);
#include <mfmediaengine.h>
#include <wmcodecdsp.h>
#include <mmdeviceapi.h>
#include <audiosessiontypes.h>
#include <memory>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>
#include <atomic>
#include <cmath>
#include <algorithm>
#include <string>
#include <vector>
#include "Vision.h"

#include "Vision81.h"
#include "PlaybackBuffer.h"
using Microsoft::WRL::ComPtr;

static bool hdr10Display(HWND hwnd) {
    MONITORINFOEXW info = {};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromWindow(GetAncestor(hwnd, GA_ROOT), MONITOR_DEFAULTTONEAREST), &info))
        return false;
    bool found = false;
    DISPLAY_DEVICEW device = {};
    device.cb = sizeof(device);
    for (DWORD i = 0; EnumDisplayDevicesW(info.szDevice, i, &device, EDD_GET_DEVICE_INTERFACE_NAME); ++i) {
        if (!(device.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;
        if (found) return false; // Mirrored outputs may have different capabilities.
        std::wstring id(device.DeviceID);
        auto end = id.find(L"#{");
        if (id.rfind(L"\\\\?\\DISPLAY#", 0) != 0 || end == std::wstring::npos) return false;
        id = id.substr(4, end - 4);
        std::replace(id.begin(), id.end(), L'#', L'\\');
        auto key = L"SYSTEM\\CurrentControlSet\\Enum\\" + id + L"\\Device Parameters";
        uint8_t edid[128 * 256];
        DWORD bytes = sizeof(edid);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"EDID", RRF_RT_REG_BINARY,
                         nullptr, edid, &bytes) != ERROR_SUCCESS ||
            !vision::hdr10WithoutDolby(edid, bytes))
            return false;
        found = true;
    }
    return found;
}
using std::wstring;
#define CHECK(op)                                                                                        \
    do {                                                                                                 \
        HRESULT _hr = (op);                                                                              \
        if (FAILED(_hr))                                                                                 \
            return _hr;                                                                                  \
    } while (false)
#include "Audio.h"
#include "Spatial.h"
#include "AudioTrust.h"
#include "MpvAudio.h"
#define API extern "C" __declspec(dllexport)
#include "CaptionOutput.h"
namespace {
constexpr GUID renderer = {0x8437d4b9, 0xd448, 0x4fcd, {0x9b, 0x6b, 0x83, 0x9b, 0xf9, 0x6c, 0x77, 0x98}};
constexpr GUID forwardNAL = {
    0xed336efd, 0x244f, 0x428d, {0x91, 0x53, 0x28, 0xf3, 0x99, 0x45, 0x88, 0x90}};
constexpr GUID decodeOrder = {
    0xf13bbe3c, 0x36d4, 0x410a, {0xb9, 0x85, 0x7a, 0x95, 0x1a, 0x1e, 0x62, 0x94}};
template <typename Interface> struct Object : Interface {
    std::atomic<ULONG> refs{1};
    virtual ~Object() = default;
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(Interface))
            return E_NOINTERFACE;
        *out = static_cast<Interface *>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG left = --refs;
        if (!left)
            delete this;
        return left;
    }
};

#include "VisionStream.h"
#include "VideoOnlySource.h"
#include "RangeStream.h"
struct Events final : Object<IMFMediaEngineNotify> {
    std::atomic<bool> loaded{false}, ended{false}, waiting{false}, dirty{true};
    std::atomic<HRESULT> error{S_OK};
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR a, DWORD b) override {
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE:
            if (a)
                SetEvent((HANDLE)a);
            break;
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            error = FAILED(HRESULT(b)) ? HRESULT(b) : E_FAIL;
            break;
        case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
            loaded = true;
            break;
        case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:
        case MF_MEDIA_ENGINE_EVENT_TRACKSCHANGE:
            dirty = true;
            break;
        case MF_MEDIA_ENGINE_EVENT_ENDED:
            ended = true;
            break;
        case MF_MEDIA_ENGINE_EVENT_WAITING:
        case MF_MEDIA_ENGINE_EVENT_BUFFERINGSTARTED:
            waiting = true;
            break;
        case MF_MEDIA_ENGINE_EVENT_PLAYING:
        case MF_MEDIA_ENGINE_EVENT_BUFFERINGENDED:
            waiting = false;
            break;
        }
        return S_OK;
    }
};

// Return a real Media Foundation source through the engine extension.
// All reads and descriptor setup happen on the playback MTA before SetSource.
struct Extension final : Object<IMFMediaEngineExtension> {
    ComPtr<IMFMediaSource> src;
    STDMETHODIMP CanPlayType(BOOL, BSTR, MF_MEDIA_ENGINE_CANPLAY *a) override {
        if (!a)
            return E_POINTER;
        *a = MF_MEDIA_ENGINE_CANPLAY_NOT_SUPPORTED;
        return S_OK;
    }
    STDMETHODIMP BeginCreateObject(BSTR, IMFByteStream *, MF_OBJECT_TYPE type, IUnknown **cookie,
                                   IMFAsyncCallback *cb, IUnknown *state) override {
        if (cookie)
            *cookie = nullptr;
        if (!cb || type != MF_OBJECT_MEDIASOURCE || !src)
            return MF_E_UNSUPPORTED_SCHEME;
        ComPtr<IMFAsyncResult> r;
        CHECK(MFCreateAsyncResult(src.Get(), cb, state, &r));
        CHECK(r->SetStatus(S_OK));
        return cb->Invoke(r.Get());
    }
    STDMETHODIMP EndCreateObject(IMFAsyncResult *r, IUnknown **out) override {
        if (!r || !out)
            return E_POINTER;
        *out = nullptr;
        CHECK(r->GetStatus());
        return r->GetObject(out);
    }
    STDMETHODIMP CancelObjectCreation(IUnknown *) override { return E_NOTIMPL; }
};

bool readAt(IMFByteStream *stream, UINT64 position, BYTE *dest, ULONG count) {
    QWORD cursor = 0;
    if ((FAILED(stream->GetCurrentPosition(&cursor)) || cursor != position) &&
        FAILED(stream->SetCurrentPosition(position)))
        return false;
    ULONG got = 0;
    while (got < count) {
        ULONG n = 0;
        if (FAILED(stream->Read(dest + got, count - got, &n)) || !n)
            return false;
        got += n;
    }
    return true;
}
// Skip mdat by offset, never read it in full. Restrict non-local random reads.
vision::Config probe(IMFByteStream *stream, bool &sample) {
    BYTE header[16] = {};
    if (!readAt(stream, 0, header, 16))
        return {};
    QWORD length = 0;
    bool known = SUCCEEDED(stream->GetLength(&length)) && length != 0 && length != ~QWORD(0);
    if (vision::be(header) == 0x1a45dfa3) {
        std::vector<BYTE> data(known ? std::min<QWORD>(length, 262144) : 262144);
        if (!readAt(stream, 0, data.data(), (ULONG)data.size()))
            return {};
        auto config = vision::inspect(data.data(), data.size(), true);
        if (config.eligible())
            sample = vision::rpuSample(data.data(), data.size());
        return config;
    }
    if (memcmp(header + 4, "ftyp", 4) && memcmp(header + 4, "moov", 4))
        return {};
    UINT64 off = 0, mediaPos = 0, mediaBytes = 0;
    vision::Config result;
    for (int i = 0; i < 12; i++) {
        if (i && !readAt(stream, off, header, 16))
            break;
        UINT64 bytes = vision::be(header);
        unsigned prefix = 8;
        if (bytes == 1) {
            prefix = 16;
            bytes = (UINT64(vision::be(header + 8)) << 32) | vision::be(header + 12);
        }
        if (bytes < prefix || off > UINT64_MAX - bytes || (known && off + bytes > length))
            break;
        if (!memcmp(header + 4, "moov", 4)) {
            std::vector<BYTE> data((size_t)std::min<UINT64>(bytes - prefix, 1024 * 1024));
            if (!readAt(stream, off + prefix, data.data(), (ULONG)data.size()))
                return {};
            result = vision::inspect(data.data(), data.size(), false);
            if (!result.eligible())
                return result;
        } else if (!memcmp(header + 4, "mdat", 4) && !mediaPos) {
            mediaPos = off + prefix;
            mediaBytes = bytes - prefix;
        }
        if (mediaBytes && result.eligible()) {
            // Reuse the initial part of mdat. Avoid an extra long HTTP seek
            // to inspect samples in files with the movie index at the end.
            if (mediaPos < 2 * 1024 * 1024) {
                std::vector<BYTE> data((size_t)std::min<UINT64>(mediaBytes, 262144));
                if (readAt(stream, mediaPos, data.data(), (ULONG)data.size()))
                    sample = vision::rpuSample(data.data(), data.size());
            }
            return result;
        }
        if ((!known && bytes > 1048576) || off + bytes > UINT64_C(1099511627776))
            break;
        off += bytes;
    }
    return result;
}

void probeAudio(IMFByteStream *stream, std::vector<mkv::Track> &audio, std::vector<mkv::Chapter> &chapters,
                bool &hdr10, bool rangeCached) {
    QWORD length = 0;
    BYTE signature[4];
    if (!readAt(stream, 0, signature, 4) || memcmp(signature, "\x1a\x45\xdf\xa3", 4))
        return;
    // A streaming HTTP response may not advertise its length. Matroska's
    // Segment declares its own extent. Bound the actual reads to the prefix
    // below, without pretending the media stream can seek to the end.
    if (FAILED(stream->GetLength(&length)) || !length || length == ~QWORD(0))
        length = INT64_MAX;
    sound::Cache cache;
    cache.stream = stream;
    cache.length = length;
    // An MKV can contain large attachments before its first cluster. On the
    // range cache, budget actual cache fills rather than the file offset.
    constexpr uint64_t prefix = 4 * 1024 * 1024;
    uint64_t remaining = prefix;
    mkv::File file(
        [&](uint64_t at, uint8_t *p, size_t n) {
            if (at > length || n > length - at) return false;
            if (!rangeCached && (at > prefix || n > prefix - at)) return false;
            if (rangeCached && (at < cache.start || at + n > cache.start + cache.bytes.size())) {
                auto cost = std::min<uint64_t>(length - at, std::max<size_t>(n, 262144));
                if (cost > remaining) return false;
                remaining -= cost;
            }
            return cache.read(at, p, n);
        }, length);
    if (!file.open())
        return;
    hdr10 = file.hdr10;
    audio = file.audio;
    chapters = std::move(file.chapters);
    // Matroska normally uses A_DTS for both core and HD. Probe actual
    // access units, never infer object audio from the release title.
    unsigned budget = 16;
    for (auto &track : audio) {
        if (!budget || track.codec == sound::Codec::other || track.codec == sound::Codec::ac3)
            continue;
        --budget;
        mkv::Reader r(file, track.number, 0);
        sound::Packer probe(track.codec == sound::Codec::dts ? sound::Codec::hd : track.codec);
        for (int i = 0; i < 3 && r.packet(probe) > 0; ++i) {
            track.features = probe.features;
            if (track.features.hd)
                track.codec = sound::Codec::hd;
            if (track.features.atmos || track.features.x)
                break;
        }
    }
}

struct Track {
    DWORD index = 0;
    int kind = 0;
    bool selected = false;
    wstring name;
    sound::Source source;
    bool primary=false;
    wstring language;
    int aid = 0;
};

constexpr HRESULT trueHdHdmiError = HRESULT(0x8004A701u);
struct Player {
    mpv_handle *videoPlayer = nullptr;
    ComPtr<IPropertyStore> networkConfig;
    bool remote = false;
    static constexpr ULONGLONG audioBufferLimit = 20000;
    ULONGLONG audioResumeAt = 0;
    bool bufferingAudio = false;
    sound::AudioTrust audioTrust;
    wstring pcmEndpoint;
    HWND hwnd = nullptr;
    bool com = false, mf = false, attached = false, started = false;
    int signaled = 0;
    std::shared_ptr<vision::Conversion> conversion;
    bool hdr10 = false, mp4Source = false;
    wstring videoFormat;
    bool sample = false;
    vision::Config cfg;
    int videoCount = 0;
    std::vector<mkv::Track> mkvAudio;
    std::vector<mkv::Chapter> chapters;
    wstring urlPath, mode = L"Sem áudio", detail;
    Track requested;
    bool explicitTrack = false;
    DWORD initialAudio = MAXDWORD;
    bool haveAudio = false, forcePCM = false, verifyingPCM = false;
    DWORD lastPCM = MAXDWORD;
    std::vector<DWORD> badPCM;
    double verifyPosition = 0;
    double gain = 1, speed = 1;
    int manual = 0, actual = 0;
    ULONGLONG lastDevices = 0;
    std::unique_ptr<sound::MpvAudio> mpv;
    bool useSpatial = false, headphones = false;
    bool separateAudio = false;
    bool streamingMKV = false;
    std::vector<DWORD> audioIndices;
    std::vector<int> rejectedTracks;
    bool stereoRetry = false;
    std::unique_ptr<sound::DecodedOutput> decoded;
    bool preferHDMI = false, sharedOnly = false, multichannelPCM = false;
    bool trackFallback = false;
    wstring savedEndpoint, pcmReason;
    int restoreTrack = -1;
    bool selectingAudio = false;
    wstring preferredLanguage, preferredCodec, savedAudio;
    int preferredIndex(int fallback) const {
        int best = 0, choice = fallback;
        for (size_t i = 0; i < tracks.size(); ++i) {
            const auto &t = tracks[i];
            if (t.kind != 2) continue;
            if (!savedAudio.empty() && t.name == savedAudio) return int(i);
            auto lang = t.language.substr(0, t.language.find_first_of(L"-_"));
            for (auto &c : lang) c = towlower(c);
            int score = !lang.empty() && (L"|" + preferredLanguage + L"|").find(L"|" + lang + L"|") != wstring::npos ? 2 : 0;
            auto label = t.name;
            for (auto &c : label) c = towupper(c);
            auto has = [&](LPCWSTR key) { return label.find(key) != wstring::npos; };
            if (!preferredCodec.empty() && has(preferredCodec.c_str()) &&
                !(preferredCodec == L"AC-3" && has(L"E-AC-3")) &&
                !(preferredCodec == L"DTS" && has(L"DTS-HD"))) ++score;
            if (score > best || (score && score == best && int(i) == fallback)) {
                best = score;
                choice = int(i);
            }
        }
        return choice;
    }
    DWORD width = 0, height = 0;
    LONG lastW = 0, lastH = 0;
    double start = 0;
    HANDLE handle = nullptr;
    ULONGLONG begin = 0;
    ComPtr<ID3D11Device> gpu;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<IDCompositionDevice> dc;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IUnknown> content;
    ComPtr<IMFMediaEngineEx> engine;
    ComPtr<IMFTransform> pcmEffect;
    ComPtr<Events> events;
    ComPtr<Extension> ext;
    ComPtr<IMFByteStream> stream;
    std::vector<Track> tracks;
    unsigned audioCount = 0;
    std::vector<sound::Endpoint> devices;
    ~Player() {
        if (videoPlayer)
            sound::MpvApi::api().terminate_destroy(videoPlayer);
        decoded.reset();
        networkConfig.Reset();
        mpv.reset();
        if (engine) {
            engine->Pause();
            engine->Shutdown();
            engine.Reset();
        }
        pcmEffect.Reset();
        if (ext && ext->src)
            ext->src->Shutdown();
        ext.Reset();
        if (stream)
            stream->Close();
        stream.Reset();
        events.Reset();
        if (target) {
            target->SetRoot(nullptr);
            dc->Commit();
        }
        content.Reset();
        visual.Reset();
        target.Reset();
        dc.Reset();
        if (handle && handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
        manager.Reset();
        gpu.Reset();
        if (mf)
            MFShutdown();
        if (com)
            CoUninitialize();
    }
    HRESULT graphics() {
        ComPtr<ID3D11DeviceContext> ctx;
        CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                nullptr, 0, D3D11_SDK_VERSION, &gpu, nullptr, &ctx));
        ComPtr<ID3D10Multithread> mt;
        CHECK(gpu.As(&mt));
        mt->SetMultithreadProtected(TRUE);
        UINT token = 0;
        CHECK(MFCreateDXGIDeviceManager(&token, &manager));
        CHECK(manager->ResetDevice(gpu.Get(), token));
        ComPtr<IDXGIDevice> dx;
        CHECK(gpu.As(&dx));
        CHECK(DCompositionCreateDevice(dx.Get(), IID_PPV_ARGS(&dc)));
        CHECK(dc->CreateTargetForHwnd(hwnd, TRUE, &target));
        CHECK(dc->CreateVisual(&visual));
        return target->SetRoot(visual.Get());
    }
    HRESULT custom(LPCWSTR url, bool automatic) {
        ComPtr<IMFSourceResolver> resolver;
        CHECK(MFCreateSourceResolver(&resolver));
        MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
        ComPtr<IUnknown> obj;
        if (RangeStream::local(url)) {
            ComPtr<RangeStream> view;
            view.Attach(new RangeStream);
            CHECK(view->init(url));
            CHECK(MFCreateMFByteStreamOnStream(view.Get(), &stream));
        } else {
            CHECK(resolver->CreateObjectFromURL(url, MF_RESOLUTION_BYTESTREAM | MF_RESOLUTION_READ, networkConfig.Get(),
                                                &type, &obj));
            CHECK(obj.As(&stream));
            obj.Reset();
        }
        DWORD flags = 0;
        CHECK(stream->GetCapabilities(&flags));
        if (!(flags & MFBYTESTREAM_IS_SEEKABLE))
            return MF_E_BYTESTREAM_NOT_SEEKABLE;
        BYTE box[8]{};
        mp4Source = readAt(stream.Get(), 0, box, sizeof(box)) &&
                    (!memcmp(box + 4, "ftyp", 4) || !memcmp(box + 4, "moov", 4));
        if(!automatic) cfg = probe(stream.Get(), sample);
        probeAudio(stream.Get(), mkvAudio, chapters, hdr10, RangeStream::local(url));
        QWORD streamSize = 0;
        streamingMKV = remote && !mkvAudio.empty() &&
                       (FAILED(stream->GetLength(&streamSize)) || !streamSize || streamSize == ~QWORD(0));
        CHECK(stream->SetCurrentPosition(0));
        CHECK(resolver->CreateObjectFromByteStream(
            stream.Get(), url,
            MF_RESOLUTION_MEDIASOURCE | MF_RESOLUTION_CONTENT_DOES_NOT_HAVE_TO_MATCH_EXTENSION_OR_MIME_TYPE,
            networkConfig.Get(), &type, &obj));
        ext.Attach(new Extension);
        CHECK(obj.As(&ext->src));
        ComPtr<IMFPresentationDescriptor> pd;
        CHECK(ext->src->CreatePresentationDescriptor(&pd));
        DWORD count = 0;
        CHECK(pd->GetStreamDescriptorCount(&count));
        if (remote)
            playback::tuneStream(stream.Get(), pd.Get());
        audioIndices.assign(mkvAudio.size(), MAXDWORD);
        ComPtr<IMFMediaTypeHandler> handler;
        for (DWORD i = 0; i < count; i++) {
            BOOL selected = FALSE;
            ComPtr<IMFStreamDescriptor> sd;
            ComPtr<IMFMediaTypeHandler> h;
            GUID major = {};
            CHECK(pd->GetStreamDescriptorByIndex(i, &selected, &sd));
            CHECK(sd->GetMediaTypeHandler(&h));
            if (SUCCEEDED(h->GetMajorType(&major)) && major == MFMediaType_Video) {
                ++videoCount;
                handler = h;
            } else if (major == MFMediaType_Audio) {
                // The source reader can enumerate streams by TrackNumber
                // instead of TrackEntry order. Several tracks can share a codec.
                DWORD id = 0;
                if (SUCCEEDED(sd->GetStreamIdentifier(&id))) {
                    for (size_t j = 0; j < mkvAudio.size(); ++j)
                        if (mkvAudio[j].number == id) {
                            audioIndices[j] = i;
                            break;
                        }
                }
            }
        }
        // A global record cannot be safely attributed to a particular track
        // when several videos are present. Leave those descriptors unchanged.
        if (videoCount != 1 || (!cfg.eligible() && !cfg.dualLayer7()))
            return S_OK;
        const bool hdrBase = cfg.useHdr10Base(cfg.profile != 5 && hdr10Display(hwnd));
        const bool request7 = cfg.dualLayer7() && !hdrBase;
        ComPtr<IMFMediaType> media;
        CHECK(handler->GetCurrentMediaType(&media));
        GUID sub = {};
        CHECK(media->GetGUID(MF_MT_SUBTYPE, &sub));
        if (sub != MFVideoFormat_HEVC && sub != MFVideoFormat_HEVC_ES && sub != MFVideoFormat_H265 &&
            sub.Data1 != 0x31687664 && sub.Data1 != 0x65687664)
            return S_OK;
        if (hdrBase) {
            // Profiles 7 (compatibility 6) and 8.1 carry an HDR10 base.
            CHECK(media->DeleteItem(renderer));
            CHECK(media->DeleteItem(forwardNAL));
            CHECK(media->DeleteItem(decodeOrder));
            CHECK(media->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_2084));
            CHECK(media->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020));
            CHECK(media->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT2020_10));
            CHECK(handler->SetCurrentMediaType(media.Get()));
            signaled = -10;
            return S_OK;
        }
        const wchar_t *tag = request7 || cfg.profile == 8 ? L"dvhe.08" : L"dvhe.05";
        CHECK(media->SetString(renderer, tag));
        CHECK(media->SetUINT32(forwardNAL, 62));
        CHECK(media->SetUINT32(decodeOrder, TRUE));
        CHECK(handler->SetCurrentMediaType(media.Get()));
        // Confirm the descriptor that a new client of this source will see.
        pd.Reset();
        CHECK(ext->src->CreatePresentationDescriptor(&pd));
        for (DWORD i = 0; i < count; i++) {
            BOOL sel;
            ComPtr<IMFStreamDescriptor> sd;
            ComPtr<IMFMediaTypeHandler> h;
            GUID major = {};
            CHECK(pd->GetStreamDescriptorByIndex(i, &sel, &sd));
            CHECK(sd->GetMediaTypeHandler(&h));
            if (FAILED(h->GetMajorType(&major)) || major != MFMediaType_Video)
                continue;
            ComPtr<IMFMediaType> m;
            CHECK(h->GetCurrentMediaType(&m));
            WCHAR label[32] = {};
            UINT32 nal = 0, order = 0;
            if (SUCCEEDED(m->GetString(renderer, label, 32, nullptr)) && !wcscmp(label, tag) &&
                SUCCEEDED(m->GetUINT32(forwardNAL, &nal)) && nal == 62 &&
                SUCCEEDED(m->GetUINT32(decodeOrder, &order)) && order)
                signaled = request7 ? 8 : cfg.profile;
        }
        if (request7 && signaled != 8)
            return MF_E_INVALIDMEDIATYPE;
        return S_OK;
    }
    HRESULT open(HWND window, LPCWSTR url, double seconds, double volume, bool automatic) {
        hwnd = window;
        urlPath = url;
        gain = volume;
        start = seconds;
        CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        com = true;
        CHECK(MFStartup(MF_VERSION));
        mf = true;
        remote = !_wcsnicmp(url, L"https://", 8) || !_wcsnicmp(url, L"http://", 7);
        if (remote)
            networkConfig = playback::networkOptions();
        if (!automatic) {
            CHECK(custom(url, false));
        } else if (sound::MpvApi::api().ready) {
            if (FAILED(custom(url, true)) || mkvAudio.empty()) {
                if (ext && ext->src)
                    ext->src->Shutdown();
                ext.Reset();
                if (stream)
                    stream->Close();
                stream.Reset();
                mkvAudio.clear();
            }
        }
        separateAudio = ext && !mkvAudio.empty() && sound::MpvApi::api().ready;
        if (ext && cfg.dualLayer7() && signaled == 8)
            conversion = std::make_shared<vision::Conversion>();
        if (separateAudio || conversion) {
            auto filtered = new VideoOnlySource(ext->src.Get(), separateAudio, conversion);
            ext->src.Attach(filtered);

        }
        CHECK(graphics());
        events.Attach(new Events);
        ComPtr<IMFAttributes> a;
        CHECK(MFCreateAttributes(&a, 5));
        CHECK(a->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, events.Get()));
        if (networkConfig && !ext)
            a->SetUnknown(MF_MEDIA_ENGINE_SOURCE_RESOLVER_CONFIG_STORE, networkConfig.Get());
        CHECK(a->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, manager.Get()));
        CHECK(a->SetUINT32(MF_MEDIA_ENGINE_AUDIO_CATEGORY, AudioCategory_Movie)); // AudioCategory_Movie
        if (ext)
            CHECK(a->SetUnknown(MF_MEDIA_ENGINE_EXTENSION, ext.Get()));
        ComPtr<IMFMediaEngineClassFactory> f;
        CHECK(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&f)));
        ComPtr<IMFMediaEngine> base;
        CHECK(f->CreateInstance(0, a.Get(), &base));
        CHECK(base.As(&engine));
        // This system MFT accepts PCM/float only. Its negotiated type lets
        // diagnostics distinguish decoded audio from a requested fallback.
        if(SUCCEEDED(CoCreateInstance(__uuidof(CResamplerMediaObject),nullptr,CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&pcmEffect))) &&
           FAILED(engine->InsertAudioEffect(pcmEffect.Get(),TRUE)))
            pcmEffect.Reset();
        CHECK(engine->SetMuted(FALSE));
        CHECK(engine->SetVolume(volume));
        engine->SetPreload(MF_MEDIA_ENGINE_PRELOAD_AUTOMATIC);
        BSTR path = SysAllocString(ext ? L"PrismaSource" : url);
        if (!path)
            return E_OUTOFMEMORY;
        auto hr = engine->SetSource(path);
        SysFreeString(path);
        CHECK(hr);
        begin = GetTickCount64();
        return S_OK;
    }
    HRESULT resize() {
        RECT r = {};
        if (!GetClientRect(hwnd, &r) || r.right < 2 || r.bottom < 2)
            return S_OK;
        DWORD w = 0, h = 0;
        engine->GetNativeVideoSize(&w, &h);
        if (w == width && h == height && r.right == lastW && r.bottom == lastH)
            return S_OK;
        width = w;
        height = h;
        DWORD ax = 0, ay = 0;
        engine->GetVideoAspectRatio(&ax, &ay);
        if (!ax || !ay) {
            ax = w;
            ay = h;
        }
        LONG dw = r.right, dh = r.bottom;
        if (ax && ay) {
            double scale = std::min(double(dw) / ax, double(dh) / ay);
            dw = std::max(1L, std::lround(ax * scale));
            dh = std::max(1L, std::lround(ay * scale));
        }
        RECT dst = {0, 0, dw, dh};
        CHECK(engine->UpdateVideoStream(nullptr, &dst, nullptr));
        CHECK(visual->SetOffsetX((r.right - dw) / 2.f));
        CHECK(visual->SetOffsetY((r.bottom - dh) / 2.f));
        CHECK(dc->Commit());
        lastW = r.right;
        lastH = r.bottom;
        return S_OK;
    }
    HRESULT attach() {
        CHECK(engine->EnableWindowlessSwapchainMode(TRUE));
        CHECK(resize());
        CHECK(engine->GetVideoSwapchainHandle(&handle));
        CHECK(dc->CreateSurfaceFromHandle(handle, &content));
        CHECK(visual->SetContent(content.Get()));
        CHECK(dc->Commit());
        attached = true;
        return S_OK;
    }
    GUID guid(DWORD index, REFGUID key) {
        PROPVARIANT v = {};
        GUID id = {};
        if (SUCCEEDED(engine->GetStreamAttribute(index, key, &v)) && v.vt == VT_CLSID && v.puuid)
            id = *v.puuid;
        PropVariantClear(&v);
        return id;
    }
    wstring str(DWORD index, REFGUID key) {
        PROPVARIANT v = {};
        wstring text;
        if (SUCCEEDED(engine->GetStreamAttribute(index, key, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            text = v.pwszVal;
        PropVariantClear(&v);
        return text;
    }
    DWORD number(DWORD index, REFGUID key, DWORD fallback = 0) {
        PROPVARIANT v = {};
        DWORD value = fallback;
        if (SUCCEEDED(engine->GetStreamAttribute(index, key, &v)) && v.vt == VT_UI4)
            value = v.ulVal;
        PropVariantClear(&v);
        return value;
    }
    static wstring mkvName(const mkv::Track &track) {
        wstring label = track.features.ma ? L"DTS-HD MA" : sound::name(track.codec);
        if (track.codec == sound::Codec::other) {
            label = sound::wide(track.codecId);
            if (label.rfind(L"A_", 0) == 0)
                label.erase(0, 2);
        }
        if (track.features.x)
            label += L" · DTS:X";
        if (track.features.atmos)
            label += L" · Dolby Atmos";
        return label;
    }
    Track mpvTrack(const sound::MpvTrack &a) const {
        Track t;
        t.kind = 2;
        t.index = t.source.index = MAXDWORD;
        t.aid = a.id;
        auto match = std::find_if(mkvAudio.begin(), mkvAudio.end(), [&](const mkv::Track &track) {
            return a.number > 0 && track.number == uint64_t(a.number);
        });
        if (a.number <= 0 && a.id > 0 && size_t(a.id) <= mkvAudio.size())
            match = mkvAudio.begin() + (a.id - 1);
        if (match != mkvAudio.end()) {
            t.source = {match->codec, MAXDWORD, match->channels, match->rate, match->number};
            t.primary = match->primary;
            t.language = sound::wide(match->language);
            t.name = mkvName(*match);
        } else {
            t.language = sound::wide(a.lang);
            if (a.codec == "truehd") t.source.codec = sound::Codec::truehd;
            if (a.codec == "eac3") t.source.codec = sound::Codec::eac3;
            if (a.codec == "ac3") t.source.codec = sound::Codec::ac3;
            if (a.codec == "dts")
                t.source.codec = a.profile.find("DTS-HD") == 0 ? sound::Codec::hd : sound::Codec::dts;
            t.name = t.source.codec == sound::Codec::other ? sound::wide(a.codec) : sound::name(t.source.codec);
            if (a.profile.find("DTS-HD MA") == 0) t.name = L"DTS-HD MA";
        }
        if (a.atmos() && t.name.find(L"Dolby Atmos") == wstring::npos)
            t.name += L" · Dolby Atmos";
        if (!t.language.empty()) t.name = t.language + L" " + t.name;
        return t;
    }
    void addTrack(Track t) {
        // Display numbers count only audio rows. They never select streams.
        if (t.kind == 2)
            t.name = std::to_wstring(++audioCount) + L" · " + t.name;
        tracks.push_back(std::move(t));
    }
    void listTracks() {
        DWORD count = 0;
        if (FAILED(engine->GetNumberOfStreams(&count)))
            return;
        tracks.clear();
        audioCount = 0;
        videoFormat = hdr10 ? L"HDR10" : L"";
        std::vector<bool> mapped(mkvAudio.size());
        for (DWORD i = 0; i < count && i < 256; ++i) {
            auto type = guid(i, MF_MT_MAJOR_TYPE);
            int kind = type == MFMediaType_Video ? 1 : type == MFMediaType_Audio ? 2 : 0;
            if (!kind)
                continue;
            BOOL sel = FALSE;
            engine->GetStreamSelection(i, &sel);
            auto sub = guid(i, MF_MT_SUBTYPE);
            auto language = str(i, MF_SD_LANGUAGE);
            if (language.size() > 12)
                language.clear();
            sound::Source source{sound::classify(sub), i, number(i, MF_MT_AUDIO_NUM_CHANNELS),
                                 number(i, MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000)};
            wstring codec = sound::name(source.codec);
            if (sub == MFAudioFormat_DTS_XLL)
                codec = L"DTS-HD MA";
            if (sub == MFAudioFormat_AAC)
                codec = L"AAC";
            if (sub == MFAudioFormat_MP3)
                codec = L"MP3";
            if (sub == MFAudioFormat_PCM || sub == MFAudioFormat_Float)
                codec = L"PCM";
            if (codec.empty()) {
                for (int j = 0; j < 4; ++j) {
                    unsigned c = (sub.Data1 >> (8 * j)) & 255;
                    if (c >= 32 && c < 127)
                        codec += (wchar_t)c;
                }
            }
            bool primary = false;
            if (kind == 1) {
                auto profile = str(i, renderer);
                if (sel && number(i, MF_MT_TRANSFER_FUNCTION) == MFVideoTransFunc_2084 &&
                    number(i, MF_MT_VIDEO_PRIMARIES) == MFVideoPrimaries_BT2020)
                    videoFormat = L"HDR10";
                if (sel && profile.find(L"dvhe.") == 0)
                    videoFormat = L"Dolby Vision";
                if (!profile.empty())
                    codec += L" " + profile;
            } else {
                for (size_t j = 0; j < mkvAudio.size(); ++j) {
                    auto &t = mkvAudio[j];
                    // MF can enumerate tracks by number while mpv follows
                    // TrackEntry order, even for PCM, AAC and MP3.
                    if (source.codec == sound::Codec::other &&
                        ((codec == L"AAC" && t.codecId.rfind("A_AAC", 0) != 0) ||
                         (codec == L"PCM" && t.codecId.rfind("A_PCM/", 0) != 0) ||
                         (codec == L"MP3" && t.codecId != "A_MPEG/L3")))
                        continue;
                    if (mapped[j] || (source.codec != t.codec &&
                                      !(source.codec == sound::Codec::hd && t.codec == sound::Codec::dts) &&
                                      !(source.codec == sound::Codec::dts && t.codec == sound::Codec::hd)))
                        continue;
                    mapped[j] = true;
                    source.number = t.number;
                    source.codec = t.codec;
                    if (!t.language.empty()) language = sound::wide(t.language);
                    if (t.codec != sound::Codec::other) codec = mkvName(t);
                    primary = t.primary;
                    break;
                }
            }
            auto label = (language.empty() ? L"" : language + L" ") + codec;
            if (kind == 1)
                label = std::to_wstring(i + 1) + L" · " + label;
            addTrack({i, kind, !!sel, label, source, primary, language});
        }
        // Media Foundation can omit TrueHD and DTS entirely. Expose these
        // tracks separately, without inventing Media Engine stream indices.
        for (size_t j = 0; j < mkvAudio.size(); ++j) {
            auto &t = mkvAudio[j];
            if (mapped[j] || (!separateAudio && t.codec == sound::Codec::other))
                continue;
            wstring language(t.language.begin(), t.language.end());
            wstring label = (language.empty() ? L"" : language + L" ") + mkvName(t);
            addTrack({MAXDWORD,
                      2,
                      false,
                      label,
                      {t.codec, j < audioIndices.size() ? audioIndices[j] : MAXDWORD, t.channels, t.rate,
                       t.number},
                      t.primary,
                      language});
        }
        syncAudioTracks();
        if (decoded || (mpv && !mpv->loaded && haveAudio) || (!actual && haveAudio && keepTrack()))
            for (auto &t : tracks)
                if (t.kind == 2)
                    t.selected = sameAudio(t, requested);
    }
    HRESULT selectMF(int kind, DWORD index) {
        bool change = false;
        for (auto &t : tracks)
            if (t.kind == kind && t.index != MAXDWORD) {
                BOOL was = FALSE;
                CHECK(engine->GetStreamSelection(t.index, &was));
                if (!!was != (t.index == index)) {
                    CHECK(engine->SetStreamSelection(t.index, t.index == index));
                    change = true;
                }
            }
        if (change)
            CHECK(engine->ApplyStreamSelections());
        events->dirty = true;
        return S_OK;
    }
    bool canDecode(const Track &t) {
        if (t.index == MAXDWORD || std::find(badPCM.begin(), badPCM.end(), t.index) != badPCM.end() ||
            t.source.codec == sound::Codec::truehd)
            return false;
        if (t.source.codec == sound::Codec::other)
            return true;
        MFT_REGISTER_TYPE_INFO in = {MFMediaType_Audio, guid(t.index, MF_MT_SUBTYPE)};
        IMFActivate **decoders = nullptr;
        UINT32 count = 0;
        HRESULT hr = MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER,
                               &in, nullptr, &decoders, &count);
        for (UINT32 i = 0; i < count; ++i)
            decoders[i]->Release();
        CoTaskMemFree(decoders);
        // OEM decoders may be available to Media Engine only. Keep its
        // original selection eligible unless the PCM probe ruled it out.
        return (SUCCEEDED(hr) && count > 0) || t.index == initialAudio;
    }
    static bool sameAudio(const Track &a, const Track &b) {
        if (a.source.number || b.source.number)
            return a.source.number == b.source.number;
        if (a.index != MAXDWORD || b.index != MAXDWORD)
            return a.index == b.index;
        return a.aid > 0 && a.aid == b.aid;
    }
    bool keepTrack() const { return explicitTrack || audioCount == 1; }
    HRESULT unavailable(const wstring &reason) {
        selectMF(2, MAXDWORD);
        actual = 0;
        verifyingPCM = false;
        mode = keepTrack() ? L"Faixa selecionada indisponível" : L"Sem faixa PCM disponível";
        detail = reason + L" · decodificador ou saída indisponível";
        return S_OK;
    }
    HRESULT pcm(wstring reason, bool alternative = false) {
        mpv.reset();
        decoded.reset();
        verifyPosition = engine->GetCurrentTime();
        verifyingPCM = true;
        mode = L"PCM solicitado · Media Foundation";
        detail = reason;
        int index = manual;
        ComPtr<IMFMediaEngineAudioEndpointId> out;
        // Reopening the same endpoint also restarts the audio clock.
        const wstring wanted = index ? devices[index].id : L"";
        if (wanted != pcmEndpoint) {
            if (SUCCEEDED(engine.As(&out)) &&
                SUCCEEDED(out->SetAudioEndpointId(index ? wanted.c_str() : nullptr))) {
                pcmEndpoint = wanted;
            } else {
                if (out)
                    out->SetAudioEndpointId(nullptr);
                pcmEndpoint.clear();
                index = 0;
                detail += L" · saída padrão do Windows";
            }
        }
        actual = index ? index : (devices.size() > 1 && devices[1].preferred ? 1 : 0);
        DWORD target = requested.index;
        // Keep the renderer's playable default on automatic fallback. A
        // splitter may list an additional compressed track it cannot decode.
        if (alternative || (!keepTrack() && initialAudio != MAXDWORD && target != initialAudio) ||
            !canDecode(requested) || FAILED(selectMF(2, target))) {
            if (keepTrack())
                return unavailable(detail);
            target = MAXDWORD;
            int best = -1;
            for (const auto &t : tracks) {
                if (t.kind != 2 || t.index == requested.index || !canDecode(t))
                    continue;
                int score = (!requested.language.empty() && t.language == requested.language ? 100 : 0) +
                            (t.index == lastPCM ? 8 : 0) + (t.index == initialAudio ? 4 : 0) +
                            (t.source.codec == sound::Codec::ac3 ? 2 : 0);
                if (score > best) {
                    target = t.index;
                    best = score;
                }
            }
            if (target == MAXDWORD || FAILED(selectMF(2, target)))
                return unavailable(detail);
            detail += L" · faixa alternativa";
        }
        lastPCM = target;
        CHECK(engine->SetMuted(FALSE));
        return engine->SetVolume(gain);
    }
    int defaultDevice() const {
        if (manual)
            return manual;
        for (size_t i = 1; i < devices.size(); ++i)
            if (devices[i].preferred)
                return int(i);
        return 0;
    }
    HRESULT startDecoded(double target, unsigned presentation, wstring reason) {
        mpv.reset();
        decoded.reset();
        int ep = defaultDevice();
        if (!ep || speed != 1 || (!presentation && requested.source.codec != sound::Codec::truehd))
            return pcm(reason);
        // Deselect the embedded stream without muting the process audio session.
        if (FAILED(selectMF(2, MAXDWORD)) || FAILED(engine->SetMuted(FALSE)))
            return pcm(L"Não foi possível separar a faixa de áudio");
        actual = ep;
        verifyingPCM = false;
        mode = presentation ? L"Preparando áudio espacial" : L"Decodificando TrueHD";
        detail = reason;
        try {
            decoded = std::make_unique<sound::DecodedOutput>(presentation);
            auto src = requested.source;
            decoded->bufferSpatial = remote && (src.codec == sound::Codec::truehd || src.codec == sound::Codec::ac3) &&
                                     (headphones || autoSpatial(ep, requested));
            if ((decoded->bufferSpatial || src.codec == sound::Codec::eac3) &&
                src.number && RangeStream::local(urlPath.c_str())) {
                decoded->openCached = [](LPCWSTR url, IMFByteStream **out) -> HRESULT {
                    ComPtr<RangeStream> view;
                    view.Attach(new RangeStream);
                    CHECK(view->init(url));
                    return MFCreateMFByteStreamOnStream(view.Get(), out);
                };
            }
            // Media Engine and the source resolver can order MP4 streams differently.
            if (presentation == 4) {
                src.index = audioId(requested);
                decoded->language = requested.language;
                decoded->primeMp4 = remote && mp4Source && !src.number;
            }
            decoded->start(engine, urlPath, src, target, devices[ep], float(gain));
        } catch (...) {
            return pcm(L"Falha ao iniciar o decodificador");
        }
        return started ? bufferAudio() : S_OK;
    }
    HRESULT shared(double target, wstring reason) {
        mpv.reset();
        int ep = defaultDevice();
        bool thd = requested.source.codec == sound::Codec::truehd;
        if (speed == 1 && !forcePCM && ep && sound::hasSpatial(devices[ep]))
            return startDecoded(target, thd ? 3 : 2, reason);
        if (thd && speed == 1 && ep)
            return startDecoded(target, 0, reason);
        return pcm(reason);
    }
    // Map MKV track numbers (not Media Foundation stream indices) to
    // libmpv's one-based audio IDs. The two demuxers can omit different tracks.
    int audioId(const Track &track) const {
        if (track.aid)
            return track.aid;
        if (track.source.number) {
            for (size_t j = 0; j < mkvAudio.size(); ++j)
                if (mkvAudio[j].number == track.source.number)
                    return int(j) + 1;
        }
        int ordinal = 0;
        for (auto &t : tracks)
            if (t.kind == 2) {
                ++ordinal;
                if (t.index == track.index && t.source.number == track.source.number)
                    return ordinal;
            }
        return 0;
    }
    void syncAudioTracks() {
        if (!mpv || !mpv->loaded)
            return;
        for (auto &t : tracks)
            if (t.kind == 2) {
                t.aid = mpv->idForSource(t.source.number, audioId(t));
                t.selected = false;
            }
        for (auto &a : mpv->tracks) {
            if (a.id <= 0)
                continue;
            auto it = std::find_if(tracks.begin(), tracks.end(),
                                   [&](const Track &t) { return t.kind == 2 && t.aid == a.id; });
            if (it == tracks.end()) {
                addTrack(mpvTrack(a));
                it = tracks.end() - 1;
            }
            if (a.atmos() && it->name.find(L"Dolby Atmos") == wstring::npos)
                it->name += L" · Dolby Atmos";
            it->selected = a.id == mpv->selected && (!explicitTrack || sameAudio(*it, requested));
            if (it->selected) {
                if (!explicitTrack)
                    requested = *it;
                haveAudio = true;
            }
        }
    }
    void releaseExclusiveEndpoint(int ep) {
        // A deselected Media Engine renderer can still hold the shared
        // device. Move that silent renderer, never the Windows default.
        if (!devices[ep].preferred && devices[ep].id != pcmEndpoint)
            return;
        ComPtr<IMFMediaEngineAudioEndpointId> out;
        if (FAILED(engine.As(&out)))
            return;
        for (size_t i = 1; i < devices.size(); ++i) {
            if (int(i) == ep)
                continue;
            if (SUCCEEDED(out->SetAudioEndpointId(devices[i].id.c_str()))) {
                pcmEndpoint = devices[i].id;
                break;
            }
        }
    }
    void setMode(int mode) {
        forcePCM = mode == 1;
        preferHDMI = mode == 2;
        useSpatial = mode == 3;
        headphones = mode == 5;
        multichannelPCM = mode == 4;
    }
    bool autoSpatial(int ep, const Track &track) const {
        if (ep <= 0 || devices[ep].display || forcePCM || multichannelPCM || preferHDMI ||
            useSpatial || headphones || speed != 1)
            return false;
        auto codec = track.source.codec;
        return (codec == sound::Codec::truehd || codec == sound::Codec::eac3 ||
                (codec == sound::Codec::ac3 && track.source.index != MAXDWORD)) &&
               sound::hasSpatial(devices[ep]);
    }
    bool wantsHDMI(int ep) const {
        return ep > 0 && !forcePCM && !multichannelPCM && !useSpatial && !headphones &&
               (preferHDMI || devices[ep].display);
    }
    bool wantBitstream() {
        pcmReason.clear();
        const int ep = defaultDevice();
        if (!wantsHDMI(ep))
            return false;
        const auto &src = requested.source;
        if (!haveAudio || src.codec == sound::Codec::other) {
            if (preferHDMI)
                pcmReason = L"Formato sem passthrough";
        } else if (gain != 1)
            pcmReason = L"Passthrough requer volume do Prisma em 100%";
        else if (speed != 1)
            pcmReason = L"Passthrough requer velocidade 1×";
        else if (sharedOnly || trackFallback)
            pcmReason = L"Não foi possível iniciar a saída exclusiva";
        else if (preferHDMI || !sound::routes(devices, ep, src.codec, src.channels, src.rate).empty())
            return true;
        else
            pcmReason = L"Formato não anunciado pela saída HDMI";
        return false;
    }
    // A remote audio reader opens its own connection. Keep the master
    // clock at the requested position until that reader can start there.
    HRESULT bufferAudio() {
        if ((!remote && !(mpv && mpv->trueHdHdmi)) || (!mpv && !decoded) || !std::isfinite(engine->GetDuration()) ||
            engine->GetDuration() <= 0 || (!bufferingAudio && (audioResumeAt || engine->IsPaused())))
            return S_OK;
        if (!engine->IsPaused())
            CHECK(engine->Pause());
        bufferingAudio = true;
        audioResumeAt = GetTickCount64() + audioBufferLimit;
        return S_OK;
    }
    bool audioBuffered() const {
        if (mpv)
            return GetTickCount64() >= mpv->switchingUntil && mpv->primed &&
                   (!mpv->trueHdHdmi || (!mpv->sync.videoWait &&
                    mpv->get("audio-out-params/format") == "spdif-truehd")) &&
                   mpv->get("seeking") != "yes" && mpv->get("paused-for-cache") != "yes";
        if (decoded)
            return decoded->prepared && !decoded->syncing;
        return true;
    }
    HRESULT route(double target, bool skipSpatial = false) {
        mpv.reset();
        decoded.reset();
        pcmReason.clear();
        verifyingPCM = false;
        events->dirty = true;
        int ep = defaultDevice();
        const bool hdmiCandidate = haveAudio && requested.source.codec == sound::Codec::truehd &&
                                   wantsHDMI(ep) && gain == 1 && speed == 1;
        if (hdmiCandidate && sharedOnly) return trueHdHdmiError;
        if (!started && ep && haveAudio && devices[ep].display && sound::occupied(devices[ep]))
            return hdmiCandidate ? trueHdHdmiError : AUDCLNT_E_DEVICE_IN_USE;
        if (haveAudio && ep && (headphones || autoSpatial(ep, requested))) {
            const auto codec = requested.source.codec;
            if (skipSpatial)
                pcmReason = L"Fones · falha espacial, sem objetos";
            else if (speed != 1)
                pcmReason = L"Fones · objetos exigem velocidade 1×";
            else if (!sound::hasSpatial(devices[ep]))
                pcmReason = L"Fones · ative Dolby Atmos for Headphones na saída do Windows";
            else if (codec == sound::Codec::eac3 && audioId(requested) > 0)
                return startDecoded(target, 4, L"Fones · verificando objetos Dolby Digital Plus");
            else if (codec == sound::Codec::truehd || (codec == sound::Codec::ac3 && requested.source.index != MAXDWORD))
                return shared(target, L"Fones · áudio espacial do Windows");
            else
                pcmReason = L"Fones · sem rota de objetos para esta faixa";
        }
        if (useSpatial && haveAudio && speed == 1 && ep && sound::hasSpatial(devices[ep]) &&
            requested.source.codec != sound::Codec::other)
            return shared(target, L"Áudio espacial do Windows");
        if (!ep)
            return haveAudio ? pcm(L"Sem saída WASAPI") : S_OK;
        // No parallel Media Foundation sound. Avoid muting the entire
        // process mixer session, which can also silence shared WASAPI.
        const bool strict = hdmiCandidate && !skipSpatial && wantBitstream();
        if (FAILED(selectMF(2, MAXDWORD)))
            return strict ? trueHdHdmiError : pcm(L"Falha ao separar a faixa");
        if (FAILED(engine->SetMuted(FALSE)))
            return strict ? trueHdHdmiError : pcm(L"Falha no controle de áudio");
        bool bitstream = false;
        if (!headphones && !skipSpatial) bitstream = hdmiCandidate ? strict : wantBitstream();
        if (bitstream && !separateAudio)
            releaseExclusiveEndpoint(ep);
        int aid = haveAudio ? audioId(requested) : 0;
        actual = ep;
        mpv = std::make_unique<sound::MpvAudio>();
        if (!mpv->open(urlPath, devices[ep], aid, target, gain, speed, bitstream, forcePCM || stereoRetry,
                       requested.source.number, audioCount == 1, remote ? audioTrust.file() : L"", streamingMKV,
                       strict)) {
            auto why = mpv->detail.empty() ? L"libmpv indisponível" : mpv->detail;
            mpv.reset();
            if (strict) return trueHdHdmiError;
            if (bitstream) {
                trackFallback = true;
                return route(target);
            }
            if (!haveAudio) {
                mode = L"Sem áudio";
                return S_OK;
            }
            if (skipSpatial) return pcm(why);
            return shared(target, why);
        }
        mode = bitstream ? L"Negociando HDMI · libmpv" : L"Abrindo áudio · libmpv";
        detail = L"";
        return started ? bufferAudio() : S_OK;
    }
    HRESULT updateMpv() {
        const bool hold = engine->IsPaused() || engine->IsSeeking() ||
                          engine->GetReadyState() < MF_MEDIA_ENGINE_READY_HAVE_FUTURE_DATA;
        bool loaded = mpv->loaded;
        const auto previousSeek = mpv->seekSerial;
        const bool catchingUp = mpv->trueHdHdmi && bufferingAudio && mpv->sync.videoWait && !engine->IsSeeking();
        HRESULT hr = mpv->tick(engine->GetCurrentTime(), hold, engine->GetDuration(), catchingUp);
        if (mpv->trueHdHdmi) {
            if (FAILED(hr)) return trueHdHdmiError;
            if (!hold && !bufferingAudio && mpv->sync.videoWait)
                CHECK(bufferAudio());
        }
        if (!loaded && mpv->loaded)
            syncAudioTracks();
        if (FAILED(hr)) {
            bool retry = mpv->exclusive;
            mpv.reset();
            if (retry) {
                // Clear audio-spdif by rebuilding in shared mode once.
                trackFallback = true;
                return route(engine->GetCurrentTime());
            }
            // A failed output can make libmpv drop the entire track list.
            // Changing languages or decoders cannot free an occupied device.
            int ep = defaultDevice();
            if (ep && sound::occupied(devices[ep]))
                return AUDCLNT_E_DEVICE_IN_USE;
            if (!haveAudio) {
                mode = L"Sem faixa de áudio";
                actual = 0;
                return S_OK;
            }
            if (!stereoRetry && (keepTrack() || (!forcePCM && hr != MF_E_INVALIDMEDIATYPE &&
                                                 hr != MF_E_INVALID_FILE_FORMAT))) {
                stereoRetry = true;
                return route(engine->GetCurrentTime());
            }
            if (!keepTrack() && separateAudio && rejectedTracks.size() < 3) {
                rejectedTracks.push_back(audioId(requested));
                const Track *next = nullptr;
                for (const auto &t : tracks) {
                    if (t.kind != 2 || std::find(rejectedTracks.begin(), rejectedTracks.end(), audioId(t)) !=
                                           rejectedTracks.end())
                        continue;
                    if (!next)
                        next = &t;
                    if (!requested.language.empty() && t.language == requested.language) {
                        next = &t;
                        break;
                    }
                }
                if (next) {
                    requested = *next;
                    stereoRetry = false;
                    return route(engine->GetCurrentTime());
                }
            }
            wchar_t reason[96];
            swprintf(reason, 96, L"Falha libmpv · %08X", unsigned(hr));
            return shared(engine->GetCurrentTime(), reason);
        }
        // A clock correction can also incur a network round trip. Otherwise
        // the video keeps moving and every completed seek is already late.
        if (remote && !hold && previousSeek != mpv->seekSerial)
            CHECK(bufferAudio());
        if (mpv->ready) {
            mode = mpv->status;
            detail = mpv->detail;
            if (!mpv->encoded && !pcmReason.empty())
                detail += L" · " + pcmReason;
            if (stereoRetry)
                detail += L" · mix estéreo";
            if (!rejectedTracks.empty())
                detail += L" · faixa alternativa";
        }
        return S_OK;
    }
    HRESULT choose(int idx) {
        if (idx < 0 || size_t(idx) >= tracks.size())
            return E_INVALIDARG;
        auto t = tracks[idx];
        if (t.kind == 1)
            return selectMF(1, t.index);
        // Clicking an already playing default track makes that choice
        // explicit too. A later output failure may only change the decoder.
        explicitTrack = true;
        rejectedTracks.clear();
        if (t.selected && sameAudio(t, requested) && (mpv || decoded || actual))
            return S_OK;
        // A manual pause belongs to the user. For remote media use the same
        // readiness gate as initial playback instead of a fixed five seconds.
        const bool resume = audioResumeAt || (started && !engine->IsPaused());
        if (resume) {
            bufferingAudio = remote;
            if (!engine->IsPaused())
                CHECK(engine->Pause());
            audioResumeAt = GetTickCount64() + (remote ? audioBufferLimit : 5000);
        }
        const bool reuse = !headphones && !autoSpatial(defaultDevice(), t) && remote && mpv && mpv->ready && !stereoRetry;
        // A failed carrier belongs to the previous track. Keep device-wide
        // recovery (sharedOnly) separate from per-track PCM fallback.
        trackFallback = false;
        requested = t;
        stereoRetry = false;
        haveAudio = true;
        const double targetTime = engine->GetCurrentTime();
        events->dirty = true;
        if (reuse && !mpv->trueHdHdmi && !(mpv->exclusive && t.source.codec == sound::Codec::truehd) &&
            mpv->exclusive == wantBitstream() &&
            mpv->switchTrack(audioId(requested), requested.source.number, targetTime)) {
            mode = L"Preparando faixa de áudio";
            detail.clear();
            return S_OK;
        }
        HRESULT hr = route(targetTime);
        if (FAILED(hr) && resume)
            audioResumeAt = GetTickCount64();
        return hr;
    }
    HRESULT device(int i) {
        if (i < 0 || size_t(i) >= devices.size())
            return E_INVALIDARG;
        manual = i;
        savedEndpoint = devices[i].id;
        stereoRetry = false;
        trackFallback = false;
        sharedOnly = false;
        return route(engine->GetCurrentTime());
    }
    HRESULT updateAudio() {
        if (mpv)
            CHECK(updateMpv());
        if (verifyingPCM && pcmEffect && engine->HasAudio()) {
            ComPtr<IMFMediaType> type;
            GUID id = {};
            if (SUCCEEDED(pcmEffect->GetOutputCurrentType(0, &type)) &&
                SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &id)) &&
                (id == MFAudioFormat_PCM || id == MFAudioFormat_Float)) {
                mode = L"PCM · " +
                       sound::waveLayout(MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0),
                                         MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_CHANNEL_MASK, 0)) +
                       L" · " + std::to_wstring(MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0)) +
                       L" Hz";
                verifyingPCM = false;
            }
        }
        if (decoded) {
            HRESULT hr = decoded->result;
            unsigned level = decoded->presentation;
            if (level == 4 && decoded->syncing && !bufferingAudio && !engine->IsSeeking())
                CHECK(bufferAudio());
            decoded->syncPause = bufferingAudio && decoded->openCached && level == 4;
            const auto timeout = remote && !decoded->channels ? 15000 : 5000;
            if (hr == S_OK && GetTickCount64() > decoded->progress.load() + timeout)
                hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            if (FAILED(hr)) {
                wchar_t code[16] = {};
                swprintf(code, 16, L"%08X", unsigned(hr));
                std::wstring why =
                    L"Falha em " + wstring(sound::name(requested.source.codec)) + L" · " + code;
                decoded.reset();
                if (requested.source.codec == sound::Codec::truehd) {
                    if (level == 3)
                        return startDecoded(engine->GetCurrentTime(), 2, why + L" · mix multicanal");
                    if (level == 2)
                        return startDecoded(engine->GetCurrentTime(), 0, why + L" · mix estéreo");
                }
                if (headphones || autoSpatial(defaultDevice(), requested)) {
                    if (level == 4 && requested.source.index != MAXDWORD)
                        return startDecoded(engine->GetCurrentTime(), 2, why + L" · sem objetos nativos");
                    return route(engine->GetCurrentTime(), true);
                }
                if (useSpatial) {
                    useSpatial = false;
                    return route(engine->GetCurrentTime());
                }
                return pcm(why, requested.source.codec == sound::Codec::truehd);
            }
            if (hr == S_FALSE)
                mode = L"Fim da faixa de áudio";
            else if (decoded->nativeObjects) {
                mode = L"Fones · Dolby Digital Plus · objetos espaciais";
                detail = L"Windows Media Foundation · Float_SpatialObjects";
            } else if (decoded->channels) {
                unsigned objects = decoded->objects;
                mode = level ? L"Espacial Windows · " : L"PCM 2.0 · ";
                mode += sound::name(requested.source.codec);
                if (objects)
                    mode += L" · " + std::to_wstring(objects) + L" objetos";
                else if (level)
                    mode += L" · " + decoded->layout;
            }
        }
        if (verifyingPCM && pcmEffect && !engine->IsPaused() && !engine->IsSeeking() &&
            engine->GetCurrentTime() > verifyPosition + 2 && lastPCM != MAXDWORD) {
            auto failed = lastPCM;
            for (auto &t : tracks)
                if (t.kind == 2 && t.index == failed && t.source.codec != sound::Codec::other) {
                    badPCM.push_back(failed);
                    return pcm(L"Sem confirmação de PCM", true);
                }
            verifyingPCM = false;
        }
        if (GetTickCount64() - lastDevices >= 3000) {
            lastDevices = GetTickCount64();
            auto fresh = sound::endpoints();
            if (fresh.size() != devices.size() ||
                !std::equal(fresh.begin(), fresh.end(), devices.begin(),
                            [](auto &a, auto &b) { return a.id == b.id && a.preferred == b.preferred; })) {
                auto id = devices[defaultDevice()].id;
                devices = std::move(fresh);
                manual = 0;
                for (size_t i = 1; i < devices.size(); ++i)
                    if (devices[i].id == savedEndpoint)
                        manual = int(i);
                if (id == devices[defaultDevice()].id) {
                    if (actual)
                        actual = defaultDevice();
                    return S_OK;
                }
                sharedOnly = false;
                trackFallback = false;
                stereoRetry = false;
                return route(engine->GetCurrentTime());
            }
        }
        return S_OK;
    }
    HRESULT poll() {
        if (conversion) CHECK(conversion->error.load());
        CHECK(events->error.load());
        if (!started && GetTickCount64() - begin > 30000)
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (!events->loaded && engine->GetReadyState() < MF_MEDIA_ENGINE_READY_HAVE_METADATA)
            return S_FALSE;
        if (!attached) {
            HRESULT hr = attach();
            if (FAILED(hr))
                return hr;
        }
        if (events->dirty.exchange(false))
            listTracks();
        // Network sources may publish audio after the video metadata.
        if (started && !haveAudio && audioCount > 0) {
            int fallback = -1;
            for (size_t i = 0; i < tracks.size(); ++i)
                if (tracks[i].kind == 2 && (fallback < 0 || tracks[i].selected)) fallback = int(i);
            if (fallback >= 0) {
                requested = tracks[preferredIndex(fallback)];
                explicitTrack = !savedAudio.empty() && requested.name == savedAudio;
                haveAudio = true;
                CHECK(route(engine->GetCurrentTime()));
            }
        }
        if (!started) {
            devices = sound::endpoints();
            lastDevices = GetTickCount64();
            if (!savedEndpoint.empty())
                for (size_t i = 1; i < devices.size(); ++i)
                    if (devices[i].id == savedEndpoint)
                        manual = int(i);
            int dv = -1, first = -1, primary = -1;
            bool onlyPrimary =
                std::count_if(mkvAudio.begin(), mkvAudio.end(), [](const auto &t) { return t.primary; }) == 1;
            for (size_t j = 0; j < tracks.size(); ++j) {
                auto &t = tracks[j];
                if (t.kind == 1 &&
                    (t.name.find(L"dvhe.") != wstring::npos || t.name.find(L"dvh1.") != wstring::npos))
                    dv = int(j);
                if (t.kind == 2) {
                    if (first < 0 || t.selected)
                        first = int(j);
                    if (t.selected)
                        initialAudio = lastPCM = t.index;
                    if (onlyPrimary && t.primary && primary < 0)
                        primary = int(j);
                }
            }
            if (dv >= 0 && !tracks[dv].selected)
                choose(dv);
            if (first >= 0) {
                haveAudio = true;
                int choice = preferredIndex(primary >= 0 ? primary : first);
                requested = tracks[choice];
                explicitTrack = !savedAudio.empty() && requested.name == savedAudio;
                if (restoreTrack >= 0 && size_t(restoreTrack) < tracks.size() && tracks[restoreTrack].kind == 2) {
                    requested = tracks[restoreTrack];
                    explicitTrack = true;
                }
            }
            double duration = engine->GetDuration();
            double target = 0;
            if (!streamingMKV && start > 0 && std::isfinite(duration) && start < duration - 1 &&
                SUCCEEDED(engine->SetCurrentTime(start)))
                target = start;
            CHECK(route(target));
            CHECK(engine->Play());
            started = true;
            CHECK(bufferAudio());
        }
        CHECK(updateAudio());
        if (bufferingAudio && mpv && mpv->trueHdHdmi && GetTickCount64() >= audioResumeAt && !audioBuffered())
            return trueHdHdmiError;
        if (audioResumeAt && (GetTickCount64() >= audioResumeAt || (bufferingAudio && audioBuffered()))) {
            audioResumeAt = 0;
            bufferingAudio = false;
            if (!events->ended && engine->IsPaused())
                CHECK(engine->Play());
        }
        CHECK(resize());
        return S_OK;
    }
};
} // namespace
// Calls for a given instance are serialized on its own MTA thread.
struct Snapshot {
    double position, duration;
    int width, height, areaW, areaH, paused, ended, waiting, profile, compat, rpu, signaled, tracks, devices,
        audio, sample;
};
static_assert(sizeof(Snapshot) == 80, "Snapshot layout");
#include "MpvVideo.h"
API HRESULT PR_Open(void **result, HWND win, LPCWSTR url, double start, double volume, int automatic) {
    *result = nullptr;
    try {
        std::unique_ptr<Player> p(new Player);
        p->forcePCM = (automatic & 2) != 0;
        p->sharedOnly = (automatic & 4) != 0;
        p->restoreTrack = (automatic >> 8) - 1;
        if (automatic & 8) {
            CHECK(openVideo(*p, win, url, start, volume));
        } else {
            CHECK(p->open(win, url, start, volume, (automatic & 1) != 0));
        }
        *result = p.release();
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}
API void PR_Close(Player *p) { delete p; }
API int PR_Sequential(Player *p) {
    return p->remote && (p->streamingMKV || (p->mpv && p->mpv->sequential));
}
API HRESULT PR_TrackPreferences(Player *p, LPCWSTR language, LPCWSTR codec, LPCWSTR saved) {
    try {
        p->preferredLanguage = language ? language : L"";
        p->preferredCodec = codec ? codec : L"";
        p->savedAudio = saved ? saved : L"";
        if (p->videoPlayer && p->restoreTrack < 0 &&
            (!p->preferredLanguage.empty() || !p->preferredCodec.empty() || !p->savedAudio.empty()))
            p->selectingAudio = sound::MpvApi::api().set_property_string(p->videoPlayer, "pause", "yes") >= 0;
        return S_OK;
    } catch (...) { return E_OUTOFMEMORY; }
}
API HRESULT PR_AudioPreferences(Player *p, int mode, LPCWSTR endpoint) {
    if (p->started || mode < 0 || mode > 5)
        return E_INVALIDARG;
    try {
        p->setMode(mode);
        p->savedEndpoint = endpoint ? endpoint : L"";
        if (p->videoPlayer) {
            for (size_t i = 1; i < p->devices.size(); ++i)
                if (p->devices[i].id == p->savedEndpoint)
                    p->manual = int(i);
            return videoCommand(*p, 7, mode);
        }
        return S_OK;
    } catch (...) {
        return E_OUTOFMEMORY;
    }
}
API int PR_AudioHoldSeconds(Player *p) {
    if (p->bufferingAudio)
        return -1; // automatic start as soon as the reader is ready
    const auto now = GetTickCount64();
    return p->audioResumeAt > now ? int((p->audioResumeAt - now + 999) / 1000) : 0;
}
API HRESULT PR_Poll(Player *p, Snapshot *s) {
    try {
        if (p->videoPlayer)
            return pollVideo(*p, *s);
        HRESULT hr = p->poll();
        if (hr != S_OK)
            return hr;
        auto e = p->engine.Get();
        *s = {e->GetCurrentTime(),
              e->GetDuration(),
              int(p->width),
              int(p->height),
              int(p->lastW),
              int(p->lastH),
              !!e->IsPaused(),
              int(p->events->ended.load()),
              int(p->events->waiting.load()),
              p->cfg.profile,
              p->cfg.compat,
              int(p->cfg.rpu),
              p->signaled,
              int(p->tracks.size()),
              int(p->devices.size()),
              int((p->mpv && p->mpv->ready) || p->decoded || e->HasAudio()),
              int(p->sample)};
        return S_OK;
    } catch (...) {
        return E_FAIL;
    }
}
API int PR_Chapter(Player *p, int index, double *start, wchar_t *title, int size) {
    if (size_t(index) >= p->chapters.size() || size <= 0)
        return 0;
    const auto &chapter = p->chapters[index];
    *start = chapter.start;
    lstrcpynW(title, sound::wide(chapter.title).c_str(), size);
    return 1;
}
API int PR_Label(Player *p, int index, int device, wchar_t *text, int size) {
    if (index < 0 || size <= 0)
        return 0;
    if (device == 2) {
        if (index == 4) {
            text[0] = 0;
            if (p->conversion) {
                WCHAR message[128] = {};
                swprintf(message, 128, L"DV 7 → 8.1 · %u RPU convertidas · %u NAL de melhoria removidas",
                         p->conversion->converted.load(), p->conversion->removed.load());
                lstrcpynW(text, message, size);
            }
            return 1;
        }
        const auto &status = index == 0 ? p->mode : index == 2 ? p->pcmReason :
                             index == 3 ? p->videoFormat : p->detail;
        // Report the source layout separately from dynamic objects and the HDMI carrier.
        if (index == 0 && p->haveAudio &&
            (status.find(L"objetos") != wstring::npos || status.rfind(L"Passthrough", 0) == 0)) {
            const auto &src = p->requested.source;
            unsigned count = src.channels;
            if (src.number)
                for (const auto &track : p->mkvAudio)
                    if (track.number == src.number && track.channels) {
                        count = track.channels;
                        break;
                    }
            if (count) {
                try {
                    auto label = status + L" · " + sound::waveLayout(count);
                    lstrcpynW(text, label.c_str(), size);
                    return 1;
                } catch (...) {
                    // Preserve the original status if formatting fails.
                }
            }
        }
        lstrcpynW(text, status.c_str(), size);
        return 1;
    }
    if (device) {
        if (size_t(index) >= p->devices.size())
            return 0;
        lstrcpynW(text, device == 3 ? p->devices[index].id.c_str() : p->devices[index].label.c_str(), size);
        return 3 | (index == p->manual ? 16 : 0) | (index == p->actual ? 32 : 0) | (p->forcePCM ? 64 : 0) |
               (p->preferHDMI ? 128 : 0) | (p->useSpatial ? 256 : 0) | (p->multichannelPCM ? 512 : 0) |
               (p->headphones ? 1024 : 0);
    }
    if (size_t(index) >= p->tracks.size())
        return 0;
    auto &t = p->tracks[index];
    lstrcpynW(text, t.name.c_str(), size);
    return t.kind + (t.selected ? 16 : 0);
}
#include <audiopolicy.h>
// Only on explicit request. Never touch the endpoint, mute flag or another application.
static HRESULT restoreMixer(Player *p) {
    int ep = p->defaultDevice();
    if (!ep) return E_FAIL;
    auto en = sound::enumerator();
    if (!en) return E_FAIL;
    ComPtr<IMMDevice> device;
    CHECK(en->GetDevice(p->devices[ep].id.c_str(), &device));
    ComPtr<IAudioSessionManager> manager;
    CHECK(device->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr,
                           reinterpret_cast<void **>(manager.GetAddressOf())));
    ComPtr<ISimpleAudioVolume> mixer;
    CHECK(manager->GetSimpleAudioVolume(nullptr, 0, &mixer));
    BOOL muted = FALSE;
    float level = 0;
    CHECK(mixer->GetMute(&muted));
    CHECK(mixer->GetMasterVolume(&level));
    if (muted || level != 0) return S_FALSE;
    return mixer->SetMasterVolume(.25f, nullptr);
}
API HRESULT PR_Command(Player *p, int op, double value) {
    if (op == 9 && !p->videoPlayer) return restoreMixer(p);
    if (p->videoPlayer) {
        try { return videoCommand(*p, op, value); }
        catch (...) { return E_FAIL; }
    }
    auto e = p->engine.Get();
    if (!std::isfinite(value) || value < 0 || value > INT_MAX)
        return E_INVALIDARG;
    try {
        switch (op) {
        case 8: // Preserve a manual pause after switching to a seekable source.
            p->audioResumeAt = 0;
            p->bufferingAudio = false;
            return e->IsPaused() ? S_OK : e->Pause();
        case 1:
            p->audioResumeAt = 0;
            p->bufferingAudio = false;
            return e->IsPaused() ? e->Play() : e->Pause();
        case 2:
            // Do not move only the video clock. The launcher can reopen the
            // same URL with byte ranges once the provider has enabled them.
            if (PR_Sequential(p))
                return MF_E_BYTESTREAM_NOT_SEEKABLE;
            CHECK(e->SetCurrentTime(value));
            p->stereoRetry = false;
            if (p->mpv) {
                if (p->mpv->done || !p->mpv->seek(value))
                    CHECK(p->route(value));
            } else if (p->decoded || (p->haveAudio && (p->separateAudio || !p->actual || !e->HasAudio()))) {
                CHECK(p->route(value));
            }
            return p->bufferAudio();
        case 3:
            if (value < 0 || value > 1)
                return E_INVALIDARG;
            if (p->mpv) {
                bool boundary = (p->gain == 1) != (value == 1);
                p->gain = value;
                if (boundary && p->wantsHDMI(p->defaultDevice()))
                    return p->route(e->GetCurrentTime());
                return p->mpv->volume(value) ? S_OK : E_FAIL;
            }
            if (p->decoded && !(p->wantsHDMI(p->defaultDevice()) && value == 1 && !p->sharedOnly)) {
                p->gain = value;
                p->decoded->gain = float(value);
                return S_OK;
            }
            if (p->gain != 1 && value != 1) {
                p->gain = value;
                return e->SetVolume(value);
            }
            p->gain = value;
            return p->route(e->GetCurrentTime());
        case 4:
            CHECK(e->SetPlaybackRate(value));
            p->speed = value;
            return p->route(e->GetCurrentTime());
        case 5:
            return p->choose((int)value);
        case 6:
            return p->device((int)value);
        case 7:
            if (value > 5)
                return E_INVALIDARG;
            p->setMode(int(value));
            p->stereoRetry = false;
            p->trackFallback = false;
            p->sharedOnly = false;
            return p->route(e->GetCurrentTime());
        }
    } catch (...) {
        return E_FAIL;
    }
    return E_INVALIDARG;
}
