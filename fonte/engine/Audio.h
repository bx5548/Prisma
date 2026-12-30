#pragma once
#include "Endpoint.h"
#include "Matroska.h"
#include <mfreadwrite.h>
#include <thread>
#include <atomic>
#include <memory>
#include <mutex>

namespace sound {
inline Codec classify(GUID sub) {
    constexpr GUID mlp = {0xeb27cec4, 0x163e, 0x4ca3, {0x8b, 0x74, 0x8e, 0x25, 0xf9, 0x1b, 0x51, 0x7e}};
    if (sub == MFAudioFormat_Dolby_AC3 || sub.Data1 == 0x332d6361)
        return Codec::ac3;
    if (sub == MFAudioFormat_Dolby_DDPlus || sub.Data1 == 0x332d6365)
        return Codec::eac3;
    if (sub == mlp || sub.Data1 == 0x61706c6d)
        return Codec::truehd;
    if (sub == MFAudioFormat_DTS_HD || sub == MFAudioFormat_DTS_XLL || sub.Data1 == 0x6c737464 ||
        sub.Data1 == 0x68737464)
        return Codec::hd;
    if (sub == MFAudioFormat_DTS || sub == MFAudioFormat_DTS_RAW || sub.Data1 == 0x63737464)
        return Codec::dts;
    return Codec::other;
}
struct Source {
    Codec codec = Codec::other;
    DWORD index = 0, channels = 0, rate = 48000;
    uint64_t number = 0;
};
// The audio connection is independent of the player's source. Cancel a
// pending network read on seek, mute, track change and shutdown.
struct Connection {
    std::mutex mutex;
    ComPtr<IMFByteStream> pending;
    std::atomic<bool> quit{false};
    void cancel() {
        quit = true;
        ComPtr<IMFByteStream> stream;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stream = pending;
        }
        if (stream)
            stream->Close();
    }
};
struct Cache {
    ComPtr<IMFByteStream> stream;
    uint64_t length = 0, start = 0;
    Bytes bytes;
    bool read(uint64_t at, uint8_t *p, size_t n) {
        if (at > length || n > length - at)
            return false;
        if (at < start || at + n > start + bytes.size()) {
            start = at;
            bytes.resize(std::min<uint64_t>(length - at, std::max<size_t>(n, 262144)));
            QWORD current = 0;
            if ((FAILED(stream->GetCurrentPosition(&current)) || current != at) &&
                FAILED(stream->SetCurrentPosition(at))) {
                bytes.clear();
                return false;
            }
            ULONG got = 0;
            while (got < bytes.size()) {
                ULONG amount = 0;
                if (FAILED(stream->Read(bytes.data() + got, ULONG(bytes.size() - got), &amount)) || !amount) {
                    bytes.clear();
                    return false;
                }
                got += amount;
            }
        }
        if (n)
            memcpy(p, bytes.data() + (at - start), n);
        return true;
    }
};
struct Input {
    Cache cache;
    std::unique_ptr<mkv::File> file;
    std::unique_ptr<mkv::Reader> blocks;
    ComPtr<IMFSourceReader> reader;
    Source source;
    HRESULT open(const std::wstring &url, Source track, double target, Connection &connection,
                 bool decoded = false, IMFByteStream *cached = nullptr) {
        if (cached) cache.stream = cached;
        source = track;
        ComPtr<IMFSourceResolver> resolver;
        CHECK(MFCreateSourceResolver(&resolver));
        ComPtr<IUnknown> obj;
        MF_OBJECT_TYPE kind;
        if (!cached) {
            CHECK(resolver->CreateObjectFromURL(url.c_str(), MF_RESOLUTION_BYTESTREAM | MF_RESOLUTION_READ,
                                            nullptr, &kind, &obj));
            CHECK(obj.As(&cache.stream));
        }
        {
            std::lock_guard<std::mutex> lock(connection.mutex);
            if (connection.quit)
                return E_ABORT;
            connection.pending = cache.stream;
        }
        if (track.number && !decoded) {
            CHECK(cache.stream->GetLength(&cache.length));
            file = std::make_unique<mkv::File>(
                [this, &connection](auto a, auto p, auto n) {
                    return !connection.quit && cache.read(a, p, n);
                },
                cache.length);
            if (!file->open())
                return MF_E_INVALID_FILE_FORMAT;
            if (target > 15 && !file->cues)
                return MF_E_BYTESTREAM_NOT_SEEKABLE;
            blocks = std::make_unique<mkv::Reader>(*file, track.number, target);
            return S_OK;
        }
        ComPtr<IMFAttributes> attr;
        CHECK(MFCreateAttributes(&attr, 1));
        if (!decoded)
            CHECK(attr->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE));
        CHECK(MFCreateSourceReaderFromByteStream(cache.stream.Get(), attr.Get(), &reader));
        CHECK(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE));
        ComPtr<IMFMediaType> type;
        CHECK(reader->GetNativeMediaType(track.index, 0, &type));
        GUID sub = {};
        CHECK(type->GetGUID(MF_MT_SUBTYPE, &sub));
        if (classify(sub) != track.codec)
            return MF_E_INVALIDMEDIATYPE;
        CHECK(reader->SetStreamSelection(track.index, TRUE));
        if (decoded) {
            type.Reset();
            CHECK(MFCreateMediaType(&type));
            CHECK(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio));
            CHECK(type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float));
            CHECK(type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000));
        }
        CHECK(reader->SetCurrentMediaType(track.index, nullptr, type.Get()));
        if (target > .2) {
            PROPVARIANT pos = {};
            pos.vt = VT_I8;
            pos.hVal.QuadPart = LONGLONG((target - .2) * 1e7);
            CHECK(reader->SetCurrentPosition(GUID_NULL, pos));
        }
        return S_OK;
    }
    template <class Receiver> HRESULT next(Receiver &pack) {
        if (blocks) {
            int status = blocks->packet(pack);
            return status < 0 ? MF_E_INVALID_FILE_FORMAT : status ? S_OK : S_FALSE;
        }
        DWORD flags = 0;
        LONGLONG t = 0;
        ComPtr<IMFSample> sample;
        CHECK(reader->ReadSample(source.index, 0, nullptr, &flags, &t, &sample));
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED |
                     MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED))
            return MF_E_INVALIDMEDIATYPE;
        if (sample) {
            ComPtr<IMFMediaBuffer> buf;
            CHECK(sample->ConvertToContiguousBuffer(&buf));
            BYTE *p = nullptr;
            DWORD n = 0;
            CHECK(buf->Lock(&p, nullptr, &n));
            struct Unlock {
                IMFMediaBuffer *buffer;
                ~Unlock() { buffer->Unlock(); }
            } unlock{buf.Get()};
            bool ok = pack.push(p, n, t / 1e7);
            if (!ok)
                return MF_E_INVALID_FILE_FORMAT;
        }
        return flags & MF_SOURCE_READERF_ENDOFSTREAM ? S_FALSE : S_OK;
    }
};
struct Output {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 frames = 0;
    DWORD rate = 0, align = 0;
    bool running = false;
    ~Output() {
        if (client && running)
            client->Stop();
    }
    HRESULT open(const Endpoint &device, Route route) {
        auto &f = route.wave.FormatExt.Format;
        rate = f.nSamplesPerSec;
        align = f.nBlockAlign;
        CHECK(clientFor(device, client));
        REFERENCE_TIME period = 0;
        CHECK(client->GetDevicePeriod(&period, nullptr));
        REFERENCE_TIME duration = std::max<REFERENCE_TIME>(period * 4, 1000000);
        HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, duration, period, &f, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            CHECK(client->GetBufferSize(&frames));
            client.Reset();
            CHECK(clientFor(device, client));
            duration = (10000000LL * frames + rate / 2) / rate;
            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, duration, duration, &f, nullptr);
        }
        CHECK(hr);
        CHECK(client->GetBufferSize(&frames));
        return client->GetService(IID_PPV_ARGS(&render));
    }
};
// Playback thread owns track selection. The worker owns its own byte stream,
// COM session and exclusive client. A stopped worker never touches a new title.
struct Passthrough : Connection {
    std::atomic<bool> active{false};
    std::atomic<ULONGLONG> progress{GetTickCount64()};
    std::atomic<HRESULT> result{S_OK};
    std::atomic<int> endpoint{0};
    std::atomic<unsigned> features{0};
    std::thread worker;
    ~Passthrough() {
        cancel();
        if (worker.joinable())
            worker.join();
    }
    HRESULT run(IMFMediaEngineEx *engine, const std::wstring &url, Source source,
                const std::vector<Endpoint> &devices, const std::vector<Route> &options, double target) {
        Input input;
        CHECK(input.open(url, source, target, *this));
        Packer pack(source.codec);
        bool eof = false;
        std::unique_ptr<Output> sink;
        size_t sent = 0;
        while (!quit) {
            if (engine->IsEnded())
                return S_OK;
            // During a track change, prepare the first compressed burst while
            // paused, but never start the output until video is playing.
            const bool prime = !sink && !eof && pack.ready.empty();
            if (!prime && (engine->IsPaused() || engine->IsSeeking() ||
                           engine->GetReadyState() < MF_MEDIA_ENGINE_READY_HAVE_FUTURE_DATA)) {
                if (sink && sink->running) {
                    CHECK(sink->client->Stop());
                    sink->running = false;
                }
                progress = GetTickCount64();
                Sleep(10);
                continue;
            }
            if (pack.ready.empty()) {
                if (eof) {
                    if (!sink)
                        return MF_E_INVALID_FILE_FORMAT;
                    UINT32 padding = 0;
                    CHECK(sink->client->GetCurrentPadding(&padding));
                    if (!padding) {
                        double end = engine->GetDuration();
                        return std::isfinite(end) && end > engine->GetCurrentTime() + 1 ? MF_E_END_OF_STREAM
                                                                                        : S_OK;
                    }
                    if (!sink->running) {
                        CHECK(sink->client->Start());
                        sink->running = true;
                    }
                    Sleep(4);
                    continue;
                }
                HRESULT hr = input.next(pack);
                CHECK(hr);
                features = (pack.features.atmos ? 1u : 0u) | (pack.features.ma ? 2u : 0u) |
                           (pack.features.x ? 4u : 0u);
                if (hr == S_FALSE) {
                    eof = true;
                    if (!pack.flush())
                        return MF_E_INVALID_FILE_FORMAT;
                }
                continue;
            }
            auto &burst = pack.ready.front();
            double now = engine->GetCurrentTime();
            if (!sent && burst.pts < now - .065) {
                pack.ready.pop_front();
                continue;
            }
            if (!sink) {
                HRESULT reason = AUDCLNT_E_UNSUPPORTED_FORMAT;
                for (auto route : options) {
                    auto attempt = std::make_unique<Output>();
                    reason = attempt->open(devices[route.index], route);
                    if (SUCCEEDED(reason)) {
                        sink = std::move(attempt);
                        endpoint = route.index;
                        break;
                    }
                }
                if (!sink)
                    return reason;
            }
            UINT32 padding = 0;
            CHECK(sink->client->GetCurrentPadding(&padding));
            if (padding > sink->frames)
                return E_FAIL;
            if (!sink->running && padding) {
                CHECK(sink->client->Start());
                sink->running = true;
            }
            double lead =
                burst.pts + double(sent) / (sink->rate * sink->align) - now - double(padding) / sink->rate;
            if (lead > 2 || lead < -.5)
                return MF_E_INVALID_TIMESTAMP;
            if ((!sent && lead > .025) || padding == sink->frames) {
                Sleep(3);
                continue;
            }
            UINT32 count = std::min(UINT32((burst.data.size() - sent) / sink->align), sink->frames - padding);
            if (quit)
                break;
            BYTE *out = nullptr;
            CHECK(sink->render->GetBuffer(count, &out));
            memcpy(out, burst.data.data() + sent, count * sink->align);
            CHECK(sink->render->ReleaseBuffer(count, 0));
            sent += count * sink->align;
            if (sent == burst.data.size()) {
                sent = 0;
                pack.ready.pop_front();
            }
            if (!sink->running) {
                CHECK(sink->client->Start());
                sink->running = true;
            }
            active = true;
            progress = GetTickCount64();
        }
        return S_OK;
    }
    void start(ComPtr<IMFMediaEngineEx> engine, std::wstring url, Source source,
               std::vector<Endpoint> devices, std::vector<Route> options, double target) {
        worker = std::thread([this, engine, url, source, devices, options, target]() mutable {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hr)) {
                try {
                    hr = run(engine.Get(), url, source, devices, options, target);
                } catch (...) {
                    hr = E_FAIL;
                }
                engine.Reset();
                CoUninitialize();
            }
            active = false;
            result = hr == S_OK ? S_FALSE : hr;
        });
    }
};
} // namespace sound
