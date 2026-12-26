#pragma once
// The Media Engine can initialize an exclusive HDMI renderer before its
// stream-selection API becomes available. Hide audio at source negotiation
// time instead. Forward the original stream descriptors without changing
// any video format attributes, and preserve original indices for Start.
struct VideoOnlySource final : Object<IMFMediaSource> {
    ComPtr<IMFMediaSource> source;
    explicit VideoOnlySource(IMFMediaSource *s) : source(s) {}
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
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent **out) override { return source->GetEvent(flags, out); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *cb, IUnknown *state) override {
        return source->BeginGetEvent(cb, state);
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *r, IMFMediaEvent **out) override {
        return source->EndGetEvent(r, out);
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
