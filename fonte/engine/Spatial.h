#pragma once
#include "Audio.h"
#include "ChannelLayout.h"
#include "ObjectSession.h"
#include <spatialaudioclient.h>
#include <array>

namespace sound {
struct Location {
    uint32_t kind;
    float x, y, z;
};
using Row = std::array<float, 16>;
struct Decoded {
    uint32_t samples, channels, rate;
    Location locations[16];
    Row pcm[160];
};
static_assert(sizeof(Decoded) == 10508);
extern "C" void *prisma_thd_new(uint32_t);
extern "C" int prisma_thd_decode(void *, const uint8_t *, size_t, Decoded *);
extern "C" void prisma_thd_free(void *);

inline HRESULT spatialClient(const Endpoint &ep, ComPtr<ISpatialAudioClient> &client, UINT32 &max) {
    auto en = enumerator();
    ComPtr<IMMDevice> dev;
    if (!en || FAILED(en->GetDevice(ep.id.c_str(), &dev)))
        return AUDCLNT_E_DEVICE_INVALIDATED;
    CHECK(dev->Activate(__uuidof(ISpatialAudioClient), CLSCTX_ALL, nullptr, (void **)client.GetAddressOf()));
    CHECK(client->GetMaxDynamicObjectCount(&max));
    return max ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
}
inline bool hasSpatial(const Endpoint &ep) {
    ComPtr<ISpatialAudioClient> client;
    UINT32 max = 0;
    return SUCCEEDED(spatialClient(ep, client, max));
}

// The producer can block in the network reader. Only the consumer touches
// the render stream, including during an endpoint change or a seek.
struct Block {
    double pts = 0;
    unsigned channels = 0;
    std::array<Location, 16> layout{};
    std::vector<Row> pcm;
};
struct Queue {
    std::mutex guard;
    std::deque<Block> chunks;
    size_t available = 0, offset = 0;
    std::atomic<HRESULT> status{S_OK};
    void put(Block b) {
        if (b.pcm.empty())
            return;
        std::lock_guard<std::mutex> lock(guard);
        available += b.pcm.size();
        chunks.push_back(std::move(b));
    }
    size_t size() {
        std::lock_guard<std::mutex> lock(guard);
        return available;
    }
    void consume(size_t frames) {
        available -= frames;
        offset += frames;
        if (offset == chunks.front().pcm.size()) {
            chunks.pop_front();
            offset = 0;
        }
    }
    // Use the video clock as reference. Correct drift only outside a small
    // tolerance so 1 ms MKV timestamps cannot introduce a gap in every AU.
    unsigned read(Row *out, unsigned count, double pts, const Block &format, Location *positions,
                  float gain) {
        std::lock_guard<std::mutex> lock(guard);
        unsigned filled = 0;
        while (!chunks.empty() && filled < count) {
            const auto &b = chunks.front();
            if (b.channels != format.channels)
                return UINT_MAX;
            for (unsigned c = 0; c < b.channels; c++)
                if (b.layout[c].kind != format.layout[c].kind)
                    return UINT_MAX;
            double delay = b.pts + offset / 48000. - pts - filled / 48000.;
            auto left = b.pcm.size() - offset;
            if (delay < -.055) {
                consume(std::min<size_t>(left, size_t(std::min(-delay, 1.) * 48000)));
                continue;
            }
            if (delay > .035)
                break;
            auto take = std::min<unsigned>(count - filled, unsigned(left));
            if (!filled || (filled <= count / 2 && filled + take > count / 2))
                std::copy_n(b.layout.begin(), b.channels, positions);
            for (unsigned j = 0; j < take; ++j)
                for (unsigned c = 0; c < b.channels; ++c)
                    out[filled + j][c] = std::clamp(b.pcm[offset + j][c] * gain, -1.f, 1.f);
            filled += take;
            consume(take);
        }
        return filled;
    }
};
struct Decoder {
    Codec codec;
    Queue &queue;
    std::unique_ptr<void, decltype(&prisma_thd_free)> decoder;
    bool synced = false;
    double nextPts = -1, discardBefore = 0;
    Decoded decoded{};
    Block format;
    Decoder(Codec c, Queue &q, unsigned presentation)
        : codec(c), queue(q),
          decoder(c == Codec::truehd ? prisma_thd_new(presentation) : nullptr, prisma_thd_free) {}
    HRESULT mediaType(Input &in) {
        ComPtr<IMFMediaType> mt;
        CHECK(in.reader->GetCurrentMediaType(in.source.index, &mt));
        GUID sub = {};
        CHECK(mt->GetGUID(MF_MT_SUBTYPE, &sub));
        if (sub != MFAudioFormat_Float ||
            MFGetAttributeUINT32(mt.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) != 48000)
            return MF_E_INVALIDMEDIATYPE;
        unsigned n = MFGetAttributeUINT32(mt.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0);
        unsigned mask = MFGetAttributeUINT32(mt.Get(), MF_MT_AUDIO_CHANNEL_MASK, 0);
        if (!mask)
            mask = n == 1 ? 4 : n == 2 ? 3 : n == 6 ? 0x60f : n == 8 ? 0x63f : 0;
        const unsigned types[] = {2,  4,  8, 16,  128, 256,  0,    0, 0x20000,
                                  32, 64, 0, 512, 0,   1024, 2048, 0, 4096};
        unsigned i = 0;
        for (unsigned bit = 0; bit < std::size(types); ++bit)
            if (mask & (1u << bit)) {
                if (!types[bit] || i >= 16)
                    return MF_E_INVALIDMEDIATYPE;
                format.layout[i++].kind = types[bit];
            }
        if (n != i || !n)
            return MF_E_INVALIDMEDIATYPE;
        format.channels = n;
        return S_OK;
    }
    bool push(const uint8_t *data, size_t len, double pts) {
        if (!std::isfinite(pts) || len > 1048576)
            return false;
        if (codec != Codec::truehd) {
            Block b = format;
            size_t stride = b.channels * sizeof(float);
            if (!stride || len % stride || len / stride > 48000)
                return false;
            // Discard only complete buffers preceding the seek point.
            if (discardBefore > 0 && pts + (len / stride) / 48000. <= discardBefore)
                return true;
            b.pts = pts;
            b.pcm.resize(len / stride);
            for (size_t i = 0; i < b.pcm.size(); ++i)
                memcpy(b.pcm[i].data(), data + i * stride, stride);
            queue.put(std::move(b));
            return true;
        }
        if (!decoder)
            return false;
        if (nextPts < 0 || std::abs(pts - nextPts) > .1)
            nextPts = pts;
        while (len) {
            if (len < 8)
                return false;
            size_t bytes = (word(data) & 4095) * 2;
            if (bytes < 8 || bytes > len)
                return false;
            if (!synced && !memcmp(data + 4, "\xf8\x72\x6f\xba", 4)) {
                synced = true;
                nextPts = pts;
            }
            if (synced) {
                int r = prisma_thd_decode(decoder.get(), data, bytes, &decoded);
                if (r < 0)
                    return false;
                if (r > 0) {
                    if (!decoded.channels || decoded.channels > 16 || decoded.samples > 160 ||
                        (decoded.rate != 48000 && decoded.rate != 96000 && decoded.rate != 192000))
                        return false;
                    Block b;
                    b.pts = nextPts;
                    b.channels = decoded.channels;
                    std::copy_n(decoded.locations, b.channels, b.layout.begin());
                    unsigned ratio = decoded.rate / 48000;
                    b.pcm.resize(decoded.samples / ratio);
                    for (unsigned i = 0; i < b.pcm.size(); ++i)
                        for (unsigned k = 0; k < ratio; ++k)
                            for (unsigned c = 0; c < b.channels; ++c)
                                b.pcm[i][c] += decoded.pcm[ratio * i + k][c] / ratio;
                    nextPts += b.pcm.size() / 48000.;
                    // Decode pre-roll for metadata without priming playback with stale frames.
                    if (nextPts >= discardBefore)
                        queue.put(std::move(b));
                }
            }
            data += bytes;
            len -= bytes;
        }
        return true;
    }
};
struct SpatialSink {
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ComPtr<ISpatialAudioClient> client;
    ComPtr<ISpatialAudioObjectRenderStream> stream;
    ComPtr<ISpatialAudioObject> objects[16];
    unsigned dynamic = 0;
    bool started = false;
    ~SpatialSink() {
        if (started)
            stream->Stop();
        for (auto &o : objects)
            o.Reset();
        stream.Reset();
        if (event)
            CloseHandle(event);
    }
    HRESULT open(const Endpoint &ep, const Block &format) {
        if (!event)
            return E_FAIL;
        UINT32 max = 0;
        CHECK(spatialClient(ep, client, max));
        AudioObjectType mask = {};
        CHECK(client->GetNativeStaticObjectTypeMask(&mask));
        unsigned wanted = 0;
        for (unsigned i = 0; i < format.channels; ++i) {
            unsigned kind = format.layout[i].kind;
            if (kind == 1)
                ++dynamic;
            else if (!(unsigned(mask) & kind) || (wanted & kind))
                return AUDCLNT_E_UNSUPPORTED_FORMAT;
            else
                wanted |= kind;
        }
        if (dynamic > max)
            return AUDCLNT_E_UNSUPPORTED_FORMAT;
        WAVEFORMATEX mono = {WAVE_FORMAT_IEEE_FLOAT, 1, 48000, 192000, 4, 32, 0};
        if (client->IsAudioObjectFormatSupported(&mono) != S_OK)
            return AUDCLNT_E_UNSUPPORTED_FORMAT;
        SpatialAudioObjectRenderStreamActivationParams params = {
            &mono, AudioObjectType(wanted), dynamic, dynamic, AudioCategory_Movie, event, nullptr};
        PROPVARIANT prop = {};
        prop.vt = VT_BLOB;
        prop.blob = {sizeof(params), reinterpret_cast<BYTE *>(&params)};
        return client->ActivateSpatialAudioStream(&prop, IID_PPV_ARGS(&stream));
    }
    HRESULT submit(const Block &format, const Location *positions, const Row *rows, unsigned n) {
        for (unsigned c = 0; c < format.channels; ++c) {
            auto &o = objects[c];
            auto type = AudioObjectType(format.layout[c].kind);
            if (!o)
                CHECK(stream->ActivateSpatialAudioObject(type, &o));
            BYTE *buf = nullptr;
            UINT32 bytes = 0;
            CHECK(o->GetBuffer(&buf, &bytes));
            if (bytes != n * sizeof(float) || !buf)
                return E_UNEXPECTED;
            float *dst = reinterpret_cast<float *>(buf);
            for (unsigned i = 0; i < n; ++i)
                dst[i] = rows[i][c];
            if (type == AudioObjectType_Dynamic) {
                const auto &p = positions[c];
                CHECK(o->SetPosition(p.x, p.y, p.z));
            }
        }
        return S_OK;
    }
};
// Stereo presentation of the original TrueHD track when spatial audio is
// disabled. Windows converts it to the shared endpoint's mix format.
struct StereoSink {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 capacity = 0;
    bool started = false;
    ~StereoSink() {
        if (started)
            client->Stop();
    }
    HRESULT open(const Endpoint &ep) {
        CHECK(clientFor(ep, client));
        WAVEFORMATEX fmt = {WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 384000, 8, 32, 0};
        CHECK(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                 500000, 0, &fmt, nullptr));
        CHECK(client->GetBufferSize(&capacity));
        return client->GetService(IID_PPV_ARGS(&render));
    }
    HRESULT submit(unsigned channels, const Row *rows, unsigned n) {
        BYTE *buf = nullptr;
        CHECK(render->GetBuffer(n, &buf));
        auto dst = reinterpret_cast<float *>(buf);
        for (unsigned i = 0; i < n; ++i) {
            *dst++ = rows[i][0];
            *dst++ = rows[i][channels > 1 ? 1 : 0];
        }
        return render->ReleaseBuffer(n, 0);
    }
};
struct DecodedOutput : Connection {
    std::atomic<float> gain{1};
    std::atomic<unsigned> channels{0}, objects{0};
    std::wstring layout; // Published once before the first nonzero channels store.
    std::atomic<HRESULT> result{S_OK};
    std::atomic<ULONGLONG> progress{GetTickCount64()};
    std::atomic<bool> prepared{false}, syncing{false}, syncPause{false};
    std::atomic<bool> nativeObjects{false};
    std::thread worker, producer;
    Queue queue;
    unsigned presentation;
    bool bufferSpatial = false, primeMp4 = false;
    std::wstring language;
    HRESULT (*openCached)(const wchar_t *, IMFByteStream **) = nullptr;
    explicit DecodedOutput(unsigned mode) : presentation(mode) {}
    ~DecodedOutput() {
        cancel();
        if (worker.joinable())
            worker.join();
        if (producer.joinable())
            producer.join();
    }
    HRESULT decode(const std::wstring &url, Source src, double target) {
        Input input;
        bool mf = src.codec != Codec::truehd;
        ComPtr<IMFByteStream> cached;
        if (openCached) CHECK(openCached(url.c_str(), cached.GetAddressOf()));
        CHECK(input.open(url, src, target, *this, mf, cached.Get()));
        Decoder sink(src.codec, queue, presentation);
        if (bufferSpatial) sink.discardBefore = target;
        if (mf)
            CHECK(sink.mediaType(input));
        while (!quit) {
            if (queue.size() >= (bufferSpatial ? 96000u : 24000u)) {
                Sleep(4);
                continue;
            }
            HRESULT hr = input.next(sink);
            if (hr != S_OK)
                return hr;
        }
        return S_FALSE;
    }
    HRESULT play(IMFMediaEngineEx *engine, const Endpoint &ep) {
        while (!quit && queue.size() < (bufferSpatial ? 36000u : 4800u) && queue.status == S_OK)
            Sleep(4);
        if (quit)
            return S_FALSE;
        Block format;
        {
            std::lock_guard<std::mutex> lock(queue.guard);
            if (queue.chunks.empty())
                return FAILED(queue.status.load()) ? queue.status.load() : MF_E_INVALID_FILE_FORMAT;
            format = queue.chunks.front();
        }
        SpatialSink spatial;
        StereoSink stereo;
        if (presentation)
            CHECK(spatial.open(ep, format));
        else {
            if (format.channels > 2)
                return MF_E_INVALIDMEDIATYPE;
            CHECK(stereo.open(ep));
        }
        prepared = true;
        std::vector<Row> rows;
        auto positions = format.layout;
        unsigned lfe = 0, height = 0;
        for (unsigned c = 0; c < format.channels; ++c) {
            auto kind = format.layout[c].kind;
            lfe += kind == AudioObjectType_LowFrequency;
            height += kind == AudioObjectType_TopFrontLeft || kind == AudioObjectType_TopFrontRight ||
                      kind == AudioObjectType_TopBackLeft || kind == AudioObjectType_TopBackRight;
        }
        if (!spatial.dynamic) layout = layoutName(format.channels, lfe, height);
        while (!quit && !engine->IsEnded()) {
            if (FAILED(queue.status.load()))
                return queue.status.load();
            if (engine->IsPaused() || engine->IsSeeking() ||
                engine->GetReadyState() < MF_MEDIA_ENGINE_READY_HAVE_FUTURE_DATA) {
                if (spatial.started) {
                    CHECK(spatial.stream->Stop());
                    spatial.started = false;
                }
                if (stereo.started) {
                    CHECK(stereo.client->Stop());
                    stereo.started = false;
                }
                progress = GetTickCount64();
                Sleep(8);
                continue;
            }
            if (queue.status == S_FALSE && !queue.size()) {
                double end = engine->GetDuration();
                if (std::isfinite(end) && end > engine->GetCurrentTime() + 1)
                    return MF_E_END_OF_STREAM;
                Sleep(55);
                return S_FALSE;
            }
            UINT32 n = 0, padding = 0;
            if (presentation) {
                if (!spatial.started) {
                    CHECK(spatial.stream->Start());
                    spatial.started = true;
                }
                DWORD wait = WaitForSingleObject(spatial.event, 100);
                if (wait == WAIT_TIMEOUT)
                    continue;
                if (wait != WAIT_OBJECT_0)
                    return E_FAIL;
                UINT32 free = 0;
                CHECK(spatial.stream->BeginUpdatingAudioObjects(&free, &n));
            } else {
                CHECK(stereo.client->GetCurrentPadding(&padding));
                if (padding >= stereo.capacity || padding > 960) {
                    Sleep(3);
                    continue;
                }
                n = std::min(480u, stereo.capacity - padding);
            }
            if (!n || n > 8192) {
                if (presentation)
                    spatial.stream->EndUpdatingAudioObjects();
                return E_UNEXPECTED;
            }
            rows.assign(n, Row{});
            unsigned got = queue.read(rows.data(), n, engine->GetCurrentTime() + padding / 48000., format,
                                      positions.data(), gain.load());
            HRESULT hr = got == UINT_MAX ? MF_E_INVALIDMEDIATYPE
                         : presentation  ? spatial.submit(format, positions.data(), rows.data(), n)
                                         : stereo.submit(format.channels, rows.data(), n);
            if (presentation)
                CHECK(spatial.stream->EndUpdatingAudioObjects());
            CHECK(hr);
            if (!presentation && !stereo.started) {
                CHECK(stereo.client->Start());
                stereo.started = true;
            }
            if (got) {
                channels = format.channels;
                objects = spatial.dynamic;
                progress = GetTickCount64();
            }
        }
        return S_FALSE;
    }
    void start(ComPtr<IMFMediaEngineEx> engine, std::wstring url, Source src, double target, Endpoint ep,
               float volume) {
        gain = volume;
        if (presentation == 4) {
            worker = std::thread([this, engine, url, src, ep]() mutable {
                HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (SUCCEEDED(hr)) {
                    try {
                        ObjectSession session;
                        session.mp4 = primeMp4;
                        session.prime = primeMp4 || openCached != nullptr;
                        ComPtr<IMFByteStream> cached;
                        if (openCached) hr = openCached(url.c_str(), cached.GetAddressOf());
                        if (SUCCEEDED(hr))
                            hr = session.open(url, src.index, src.number, ep, language, cached.Get());
                        if (session.prime && SUCCEEDED(hr)) progress = GetTickCount64();
                        while (hr == S_OK && !quit && !engine->IsEnded()) {
                            bool hold = engine->IsPaused() || engine->IsSeeking() ||
                                        engine->GetReadyState() < MF_MEDIA_ENGINE_READY_HAVE_FUTURE_DATA;
                            const bool wasReady = session.ready;
                            const auto prior = session.prior;
                            if (syncPause && !engine->IsSeeking()) hold = false;
                            hr = session.tick(engine->GetCurrentTime(), hold, gain.load());
                            syncing = session.catchingUp;
                            if (session.prime && !wasReady && session.ready) progress = GetTickCount64();
                            prepared = session.prime ? session.primed : session.ready;
                            if (session.advancing) nativeObjects = true;
                            if (session.ready && !session.pending &&
                                (hold || (session.advancing && (!session.catchingUp || session.prior > prior))))
                                progress = GetTickCount64();
                            Sleep(10);
                        }
                    } catch (...) { hr = E_FAIL; }
                    engine.Reset();
                    CoUninitialize();
                }
                result = hr;
            });
            return;
        }
        producer = std::thread([this, url, src, target] {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hr)) {
                try {
                    hr = decode(url, src, target);
                } catch (...) {
                    hr = E_FAIL;
                }
                CoUninitialize();
            }
            queue.status = hr;
        });
        worker = std::thread([this, engine, ep]() mutable {
            HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (SUCCEEDED(hr)) {
                try {
                    hr = play(engine.Get(), ep);
                } catch (...) {
                    hr = E_FAIL;
                }
                engine.Reset();
                CoUninitialize();
            }
            result = hr;
        });
    }
};
} // namespace sound
