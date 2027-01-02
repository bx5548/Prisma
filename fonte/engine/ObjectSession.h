#pragma once
// Keep the Dolby decoder and the audio renderer connected directly.
// Requesting Float on a Source Reader discards the spatial metadata.
namespace sound {
struct ObjectSession {
    ComPtr<IMFMediaSource> source;
    ComPtr<IMFMediaSession> session;
    // Priming and seeking must not persist silence in the Windows mixer.
    ComPtr<IMFAudioStreamVolume> volume;
    HRESULT streamGain(float value) {
        UINT32 count = 0;
        CHECK(volume->GetChannelCount(&count));
        if (!count || count > 128) return MF_E_INVALIDMEDIATYPE;
        std::vector<float> levels(count, value);
        return volume->SetAllVolumes(count, levels.data());
    }
    ComPtr<IMFClock> clock;
    bool mp4 = false, prime = false, primed = false;
    ULONGLONG verifyUntil = 0;
    bool ready = false, running = false, pending = false, advancing = false;
    MFTIME prior = -1;
    double videoPoint = -1, resumePoint = -1, correctedAt = -1;
    ULONGLONG movedAt = 0;
    bool waitingForVideo = false, catchingUp = false;
    float lastGain = -1;
    ~ObjectSession() {
        if (session)
            session->Shutdown();
        if (source)
            source->Shutdown();
    }
    // A remote MP4 topology may announce READY before choosing the output type.
    // Select the decoder by its actual object output, never by its display name.
    static HRESULT connectMp4(IMFTopology *topology, IMFTopologyNode *input,
                              IMFTopologyNode *output, IMFMediaType *mt, GUID sub) {
        MFT_REGISTER_TYPE_INFO in{MFMediaType_Audio, sub};
        IMFActivate **list = nullptr;
        UINT32 count = 0;
        CHECK(MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
                        MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &list, &count));
        ComPtr<IMFTransform> decoder;
        ComPtr<IMFMediaType> spatial;
        for (UINT32 i = 0; i < count; ++i) {
            ComPtr<IMFTransform> candidate;
            if (!decoder && SUCCEEDED(list[i]->ActivateObject(IID_PPV_ARGS(&candidate))) &&
                SUCCEEDED(candidate->SetInputType(0, mt, 0))) {
                for (DWORD j = 0; j < 64; ++j) {
                    ComPtr<IMFMediaType> type;
                    GUID fmt{};
                    if (FAILED(candidate->GetOutputAvailableType(0,j,&type))) break;
                    if (SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE,&fmt)) && fmt == MFAudioFormat_Float_SpatialObjects &&
                        SUCCEEDED(candidate->SetOutputType(0, type.Get(), 0))) {
                        decoder = candidate;
                        spatial = type;
                        break;
                    }
                }
            }
            list[i]->Release();
        }
        CoTaskMemFree(list);
        if (!decoder) return MF_E_TOPO_CODEC_NOT_FOUND;
        ComPtr<IMFTopologyNode> transform;
        CHECK(MFCreateTopologyNode(MF_TOPOLOGY_TRANSFORM_NODE, &transform));
        CHECK(transform->SetObject(decoder.Get()));
        CHECK(transform->SetOutputPrefType(0, spatial.Get()));
        CHECK(output->SetInputPrefType(0, spatial.Get()));
        CHECK(topology->AddNode(transform.Get()));
        CHECK(input->ConnectOutput(0, transform.Get(), 0));
        return transform->ConnectOutput(0, output, 0);
    }
    HRESULT open(const std::wstring &url, DWORD ordinal, uint64_t trackNumber, const Endpoint &ep,
                 const std::wstring &language, IMFByteStream *cached) {
        ComPtr<IMFSourceResolver> resolver;
        CHECK(MFCreateSourceResolver(&resolver));
        ComPtr<IUnknown> obj;
        MF_OBJECT_TYPE kind;
        if (cached) {
            CHECK(resolver->CreateObjectFromByteStream(cached, url.c_str(), MF_RESOLUTION_MEDIASOURCE,
                                                       nullptr, &kind, &obj));
        } else if (mp4) {
            // This reader only needs audio. Avoid prebuffering a second copy
            // of the high-bitrate video before the spatial session can start.
            CHECK(resolver->CreateObjectFromURL(url.c_str(), MF_RESOLUTION_BYTESTREAM | MF_RESOLUTION_READ,
                                                nullptr, &kind, &obj));
            ComPtr<IMFByteStream> bytes;
            CHECK(obj.As(&bytes));
            obj.Reset();
            ComPtr<IMFByteStreamBuffering> buffering;
            if (SUCCEEDED(bytes.As(&buffering)))
                buffering->EnableBuffering(FALSE);
            CHECK(resolver->CreateObjectFromByteStream(bytes.Get(), url.c_str(), MF_RESOLUTION_MEDIASOURCE,
                                                       nullptr, &kind, &obj));
        } else {
            CHECK(resolver->CreateObjectFromURL(url.c_str(), MF_RESOLUTION_MEDIASOURCE, nullptr, &kind, &obj));
        }
        CHECK(obj.As(&source));
        ComPtr<IMFPresentationDescriptor> pd;
        CHECK(source->CreatePresentationDescriptor(&pd));
        DWORD n = 0;
        CHECK(pd->GetStreamDescriptorCount(&n));
        DWORD index = MAXDWORD, audio = 0;
        for (DWORD i = 0; i < n; ++i) {
            BOOL active;
            ComPtr<IMFStreamDescriptor> stream;
            ComPtr<IMFMediaTypeHandler> h;
            GUID major{};
            CHECK(pd->GetStreamDescriptorByIndex(i, &active, &stream));
            CHECK(stream->GetMediaTypeHandler(&h));
            CHECK(h->GetMajorType(&major));
            if (major != MFMediaType_Audio)
                continue;
            ++audio;
            DWORD id = 0;
            if (trackNumber)
                CHECK(stream->GetStreamIdentifier(&id));
            if (!trackNumber && !language.empty()) {
                // Media Engine and the independent resolver may reverse MP4 audio order.
                WCHAR lang[64] = {};
                ComPtr<IMFMediaType> candidate;
                GUID codec{};
                if (FAILED(stream->GetString(MF_SD_LANGUAGE, lang, 64, nullptr)) ||
                    _wcsicmp(language.c_str(), lang) ||
                    FAILED(h->GetCurrentMediaType(&candidate)) ||
                    FAILED(candidate->GetGUID(MF_MT_SUBTYPE, &codec)) || classify(codec) != Codec::eac3)
                    continue;
                if (index == MAXDWORD) index = i;
                if (audio == ordinal) { index = i; break; }
            } else if (trackNumber ? id == trackNumber : audio == ordinal) {
                index = i;
                break;
            }
        }
        if (index >= n)
            return MF_E_INVALIDSTREAMNUMBER;
        for (DWORD i = 0; i < n; ++i) {
            if (i == index)
                CHECK(pd->SelectStream(i));
            else
                CHECK(pd->DeselectStream(i));
        }
        BOOL selected;
        ComPtr<IMFStreamDescriptor> sd;
        CHECK(pd->GetStreamDescriptorByIndex(index, &selected, &sd));
        ComPtr<IMFMediaTypeHandler> handler;
        ComPtr<IMFMediaType> mt;
        GUID sub{};
        CHECK(sd->GetMediaTypeHandler(&handler));
        CHECK(handler->GetCurrentMediaType(&mt));
        CHECK(mt->GetGUID(MF_MT_SUBTYPE, &sub));
        if (classify(sub) != Codec::eac3)
            return MF_E_INVALIDMEDIATYPE;
        ComPtr<IMFTopology> topology;
        ComPtr<IMFTopologyNode> input, output;
        CHECK(MFCreateTopology(&topology));
        CHECK(MFCreateTopologyNode(MF_TOPOLOGY_SOURCESTREAM_NODE, &input));
        CHECK(input->SetUnknown(MF_TOPONODE_SOURCE, source.Get()));
        CHECK(input->SetUnknown(MF_TOPONODE_PRESENTATION_DESCRIPTOR, pd.Get()));
        CHECK(input->SetUnknown(MF_TOPONODE_STREAM_DESCRIPTOR, sd.Get()));
        ComPtr<IMFActivate> sink;
        CHECK(MFCreateAudioRendererActivate(&sink));
        GUID id{};
        CHECK(CoCreateGuid(&id));
        CHECK(sink->SetGUID(MF_AUDIO_RENDERER_ATTRIBUTE_SESSION_ID, id));
        CHECK(sink->SetString(MF_AUDIO_RENDERER_ATTRIBUTE_ENDPOINT_ID, ep.id.c_str()));
        CHECK(MFCreateTopologyNode(MF_TOPOLOGY_OUTPUT_NODE, &output));
        CHECK(output->SetObject(sink.Get()));
        CHECK(topology->AddNode(input.Get()));
        CHECK(topology->AddNode(output.Get()));
        if (mp4) {
            CHECK(connectMp4(topology.Get(), input.Get(), output.Get(), mt.Get(), sub));
        } else {
            CHECK(input->ConnectOutput(0, output.Get(), 0));
        }
        CHECK(MFCreateMediaSession(nullptr, &session));
        return session->SetTopology(0, topology.Get());
    }
    HRESULT verify() {
        ComPtr<IMFTopology> topology;
        CHECK(session->GetFullTopology(MFSESSION_GETFULLTOPOLOGY_CURRENT, 0, &topology));
        ComPtr<IMFCollection> outputs;
        CHECK(topology->GetOutputNodeCollection(&outputs));
        ComPtr<IUnknown> item;
        CHECK(outputs->GetElement(0, &item));
        ComPtr<IMFTopologyNode> node;
        CHECK(item.As(&node));
        ComPtr<IMFMediaType> type;
        CHECK(MFGetTopoNodeCurrentType(node.Get(), 0, FALSE, &type));
        GUID sub{};
        CHECK(type->GetGUID(MF_MT_SUBTYPE, &sub));
        if (sub != MFAudioFormat_Float_SpatialObjects)
            return MF_E_INVALIDMEDIATYPE;
        CHECK(MFGetService(session.Get(), MR_STREAM_VOLUME_SERVICE, IID_PPV_ARGS(volume.ReleaseAndGetAddressOf())));
        CHECK(session->GetClock(clock.ReleaseAndGetAddressOf()));
        ready = true;
        return S_OK;
    }
    HRESULT tick(double position, bool hold, float gain) {
        for (;;) {
            ComPtr<IMFMediaEvent> event;
            HRESULT hr = session->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event);
            if (hr == MF_E_NO_EVENTS_AVAILABLE)
                break;
            CHECK(hr);
            MediaEventType type;
            CHECK(event->GetType(&type));
            CHECK(event->GetStatus(&hr));
            CHECK(hr);
            if (type == MEError)
                return E_FAIL;
            if (type == MESessionEnded)
                return S_FALSE;
            if (type == MESessionTopologyStatus &&
                MFGetAttributeUINT32(event.Get(), MF_EVENT_TOPOLOGY_STATUS, 0) == MF_TOPOSTATUS_READY) {
                if (prime) verifyUntil = GetTickCount64() + 2000;
                else CHECK(verify());
            }
            if (type == MESessionStarted || type == MESessionPaused) {
                running = type == MESessionStarted;
                pending = false;
            }
        }
        if (verifyUntil) {
            HRESULT hr = verify();
            if (hr == MF_E_NOT_INITIALIZED && GetTickCount64() < verifyUntil)
                return S_OK;
            CHECK(hr);
            verifyUntil = 0;
        }
        if (!ready)
            return S_OK;
        // Prime remote spatial audio silently while the video clock is held.
        // Resuming with VT_EMPTY avoids a second network seek at the same time.
        if (prime && !primed) {
            if (pending) return S_OK;
            if (!running) {
                CHECK(streamGain(0));
                lastGain = 0;
                PROPVARIANT pos{};
                pos.vt = VT_I8;
                pos.hVal.QuadPart = LONGLONG(position * 1e7);
                CHECK(session->Start(&GUID_NULL, &pos));
                pending = true;
                return S_OK;
            }
            if (!mp4) {
                // MKV may report Started before the renderer clock begins moving.
                MFTIME sample = 0, system = 0;
                CHECK(clock->GetCorrelatedTime(0, &sample, &system));
                bool moving = prior >= 0 && sample > prior;
                prior = sample;
                if (!moving || sample / 1e7 < position - .035)
                    return S_OK;
            }
            primed = true;
        }
        if (prime) {
            // Media Engine can report HAVE_FUTURE_DATA while its clock is frozen.
            // Pause once and let video catch up to the last audio sample.
            const auto ticks = GetTickCount64();
            if (videoPoint < 0 || std::abs(position - videoPoint) > .001) {
                if (position < videoPoint - .1 || position > videoPoint + .5) {
                    correctedAt = -1;
                    resumePoint = -1;
                }
                videoPoint = position;
                movedAt = ticks;
                waitingForVideo = false;
            } else if (mp4 && !hold && running && !pending && ticks - movedAt >= 100) {
                waitingForVideo = true;
                resumePoint = std::clamp(prior / 1e7, position, position + .2);
            }
            hold = hold || waitingForVideo || position < resumePoint;
            if (hold) gain = 0;
        }
        if (gain != lastGain) {
            CHECK(streamGain(gain));
            lastGain = gain;
        }
        if (pending)
            return S_OK;
        if (hold) {
            if (running) {
                CHECK(session->Pause());
                pending = true;
            }
            return S_OK;
        }
        MFTIME now = 0, system = 0;
        if (running) {
            CHECK(clock->GetCorrelatedTime(0, &now, &system));
            if (prime && !mp4 && now / 1e7 < position - (catchingUp ? .035 : .15)) {
                // Let the existing reader catch up. Restarting here discards buffered packets.
                catchingUp = true;
                if (now > prior) advancing = true;
                prior = now;
                return S_OK;
            }
            catchingUp = false;
            if (prime && (GetTickCount64() - movedAt >= 50 || position < correctedAt + .75)) {
                prior = now;
                return S_OK;
            }
            if (std::abs(now / 1e7 - position) < .25) {
                if (prior >= 0 && now > prior)
                    advancing = true;
                prior = now;
                return S_OK;
            }
        }
        PROPVARIANT start{};
        start.vt = prime && !running ? VT_EMPTY : VT_I8;
        if (start.vt == VT_I8) start.hVal.QuadPart = LONGLONG(position * 1e7);
        if (prime && running) correctedAt = position;
        prior = -1;
        CHECK(session->Start(&GUID_NULL, &start));
        pending = true;
        return S_OK;
    }
};
} // namespace sound
