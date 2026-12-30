#pragma once
// Intercept compressed video samples before the Media Foundation HEVC decoder.
// Keep the IMFSample, timestamps, token and side attributes intact.
struct VisionStream final : Object<IMFMediaStream> {
    ComPtr<IMFMediaStream> stream;
    std::shared_ptr<vision::Conversion> stats;
    VisionStream(IMFMediaStream *s, std::shared_ptr<vision::Conversion> state) : stream(s), stats(state) {}
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
        return Object<IMFMediaStream>::QueryInterface(
            iid == __uuidof(IMFMediaEventGenerator) ? __uuidof(IMFMediaStream) : iid, out);
    }
    HRESULT convert(IMFSample *sample) {
        ComPtr<IMFMediaBuffer> src;
        CHECK(sample->ConvertToContiguousBuffer(&src));
        vision::AccessUnit unit;
        BYTE *data = nullptr;
        DWORD n = 0;
        CHECK(src->Lock(&data, nullptr, &n));
        bool valid = false;
        try { valid = unit.convert(data, n); }
        catch (...) { src->Unlock(); return E_OUTOFMEMORY; }
        CHECK(src->Unlock());
        if (!valid) return MF_E_INVALID_FILE_FORMAT;
        if (!unit.bytes.empty()) {
            ComPtr<IMFMediaBuffer> dst;
            CHECK(MFCreateMemoryBuffer(DWORD(unit.bytes.size()), &dst));
            CHECK(dst->Lock(&data,nullptr,nullptr));
            memcpy(data,unit.bytes.data(),unit.bytes.size());
            CHECK(dst->Unlock());
            CHECK(dst->SetCurrentLength(DWORD(unit.bytes.size())));
            // MF_NALU_LENGTH_INFORMATION describes the new access unit, including start codes.
            constexpr GUID lengths = {0x19124e7c,0xad4b,0x465f,{0xbb,0x18,0x20,0x18,0x62,0x87,0xb6,0xaf}};
            UINT32 oldSize = 0;
            if (SUCCEEDED(sample->GetBlobSize(lengths, &oldSize)))
                CHECK(sample->SetBlob(lengths, reinterpret_cast<const BYTE *>(unit.sizes.data()),
                                      UINT32(unit.sizes.size() * sizeof(DWORD))));
            CHECK(sample->RemoveAllBuffers());
            CHECK(sample->AddBuffer(dst.Get()));
        }
        stats->converted += unit.rpu;
        stats->removed += unit.el;
        if (unit.picture && ++stats->frames >= 48 && !stats->converted)
            return MF_E_INVALIDMEDIATYPE;
        return S_OK;
    }
    HRESULT process(HRESULT hr, IMFMediaEvent **out) {
        if (FAILED(hr) || !out || !*out) return hr;
        MediaEventType type;
        if (FAILED((*out)->GetType(&type)) || type != MEMediaSample) return hr;
        PROPVARIANT v{};
        hr = (*out)->GetValue(&v);
        ComPtr<IMFSample> sample;
        if (SUCCEEDED(hr))
            hr = v.vt == VT_UNKNOWN && v.punkVal ? v.punkVal->QueryInterface(IID_PPV_ARGS(&sample)) : E_UNEXPECTED;
        PropVariantClear(&v);
        if (SUCCEEDED(hr)) hr = convert(sample.Get());
        if (FAILED(hr)) {
            stats->error = hr;
            (*out)->Release();
            *out = nullptr;
        }
        return hr;
    }
    STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent **out) override { return process(stream->GetEvent(f,out),out); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *s) override { return stream->BeginGetEvent(cb,s); }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **out) override { return process(stream->EndGetEvent(r,out),out); }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT h, const PROPVARIANT *v) override { return stream->QueueEvent(t,g,h,v); }
    STDMETHODIMP GetMediaSource(IMFMediaSource **s) override { return stream->GetMediaSource(s); }
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **s) override { return stream->GetStreamDescriptor(s); }
    STDMETHODIMP RequestSample(IUnknown *token) override { return stream->RequestSample(token); }
};
