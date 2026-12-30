#pragma once
// The Media Engine can initialize an exclusive HDMI renderer before its
// stream-selection API becomes available. Hide audio at source negotiation
// time instead. Forward the original stream descriptors without changing
// any video format attributes, and preserve original indices for Start.
struct VideoOnlySource final : Object<IMFMediaSource> {
    ComPtr<IMFMediaSource> source;
    bool hideAudio;
    std::shared_ptr<vision::Conversion> conversion;
    ComPtr<VisionStream> video;
    VideoOnlySource(IMFMediaSource *s, bool hide, std::shared_ptr<vision::Conversion> state)
        : source(s), hideAudio(hide), conversion(state) {}
    HRESULT wrap(IMFMediaEvent *event, MediaEventType type, IMFMediaEvent **out) {
        PROPVARIANT v{};
        CHECK(event->GetValue(&v));
        ComPtr<IMFMediaStream> original;
        HRESULT hr = v.vt == VT_UNKNOWN && v.punkVal ? v.punkVal->QueryInterface(IID_PPV_ARGS(&original)) : E_UNEXPECTED;
        PropVariantClear(&v);
        CHECK(hr);
        ComPtr<IMFStreamDescriptor> sd;
        ComPtr<IMFMediaTypeHandler> handler;
        GUID major{};
        CHECK(original->GetStreamDescriptor(&sd));
        CHECK(sd->GetMediaTypeHandler(&handler));
        CHECK(handler->GetMajorType(&major));
        if (major != MFMediaType_Video) return S_OK;
        if (!video || video->stream.Get() != original.Get()) {
            video.Attach(new (std::nothrow) VisionStream(original.Get(),conversion));
            if (!video) return E_OUTOFMEMORY;
        }
        GUID ext{};
        HRESULT status;
        CHECK(event->GetStatus(&status));
        CHECK(event->GetExtendedType(&ext));
        v.vt = VT_UNKNOWN;
        v.punkVal = video.Get();
        ComPtr<IMFMediaEvent> replacement;
        CHECK(MFCreateMediaEvent(type,ext,status,&v,&replacement));
        CHECK(event->CopyAllItems(replacement.Get()));
        *out = replacement.Detach();
        event->Release();
        return S_OK;
    }
    HRESULT process(HRESULT hr, IMFMediaEvent **out) {
        if (!conversion || FAILED(hr) || !out || !*out) return hr;
        MediaEventType type;
        if (SUCCEEDED((*out)->GetType(&type)) && (type==MENewStream || type==MEUpdatedStream)) {
            hr = wrap(*out,type,out);
            if (FAILED(hr)) {
                conversion->error = hr;
                (*out)->Release();
                *out = nullptr;
            }
        }
        return hr;
    }
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override {
        if (iid == __uuidof(IMFMediaEventGenerator)) {
            if (!out)
                return E_POINTER;
            *out = static_cast<IMFMediaEventGenerator *>(this);
            AddRef();
            return S_OK;
        }
        return Object<IMFMediaSource>::QueryInterface(iid, out);
    }
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **out) override { return process(source->GetEvent(flags, out), out); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *state) override {
        return source->BeginGetEvent(cb, state);
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **out) override {
        return process(source->EndGetEvent(r, out), out);
    }
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID ext, HRESULT status, const PROPVARIANT *v) override {
        return source->QueueEvent(type, ext, status, v);
    }
    STDMETHODIMP GetCharacteristics(DWORD *flags) override { return source->GetCharacteristics(flags); }
    STDMETHODIMP Pause() override { return source->Pause(); }
    STDMETHODIMP Stop() override { return source->Stop(); }
    STDMETHODIMP Shutdown() override { return source->Shutdown(); }

    static HRESULT filter(IMFPresentationDescriptor *full, IMFPresentationDescriptor **filtered,
                          IMFPresentationDescriptor *selection) {
        DWORD count = 0;
        CHECK(full->GetStreamDescriptorCount(&count));
        if (!count || count > 1024)
            return MF_E_INVALID_FILE_FORMAT;
        std::vector<ComPtr<IMFStreamDescriptor>> keep;
        std::vector<IMFStreamDescriptor *> streams;
        std::vector<BOOL> active;
        for (DWORD i = 0; i < count; ++i) {
            BOOL sel = FALSE;
            ComPtr<IMFStreamDescriptor> stream;
            ComPtr<IMFMediaTypeHandler> handler;
            GUID type = {};
            CHECK(full->GetStreamDescriptorByIndex(i, &sel, &stream));
            CHECK(stream->GetMediaTypeHandler(&handler));
            CHECK(handler->GetMajorType(&type));
            if (type == MFMediaType_Audio) {
                if (selection)
                    CHECK(full->DeselectStream(i));
                continue;
            }
            if (selection) {
                ComPtr<IMFStreamDescriptor> chosen;
                CHECK(selection->GetStreamDescriptorByIndex(DWORD(streams.size()), &sel, &chosen));
                CHECK(sel ? full->SelectStream(i) : full->DeselectStream(i));
            }
            streams.push_back(stream.Get());
            keep.push_back(stream);
            active.push_back(sel);
        }
        if (selection)
            return S_OK;
        if (streams.empty())
            return MF_E_INVALIDMEDIATYPE;
        ComPtr<IMFPresentationDescriptor> result;
        CHECK(MFCreatePresentationDescriptor(DWORD(streams.size()), streams.data(), &result));
        CHECK(full->CopyAllItems(result.Get()));
        for (DWORD i = 0; i < active.size(); ++i)
            if (active[i])
                CHECK(result->SelectStream(i));
        *filtered = result.Detach();
        return S_OK;
    }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **out) override {
        if (!out)
            return E_POINTER;
        if (!hideAudio) return source->CreatePresentationDescriptor(out);
        *out = nullptr;
        ComPtr<IMFPresentationDescriptor> full;
        CHECK(source->CreatePresentationDescriptor(&full));
        try {
            return filter(full.Get(), out, nullptr);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }
    STDMETHODIMP Start(IMFPresentationDescriptor *pd, const GUID *format, const PROPVARIANT *pos) override {
        if (!hideAudio) return source->Start(pd,format,pos);
        if (!pd)
            return E_POINTER;
        ComPtr<IMFPresentationDescriptor> full;
        CHECK(source->CreatePresentationDescriptor(&full));
        try {
            CHECK(filter(full.Get(), nullptr, pd));
        } catch (...) {
            return E_OUTOFMEMORY;
        }
        return source->Start(full.Get(), format, pos);
    }
};
