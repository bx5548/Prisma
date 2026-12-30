#pragma once
// Separate from MpvAudio: one clock and one demuxer for both streams.
static HRESULT openVideo(Player &p, HWND win, LPCWSTR url, double start, double volume) {
    const auto &api = sound::MpvApi::api();
    if (!api.ready || !(p.videoPlayer = api.create()))
        return E_FAIL;
    auto h = p.videoPlayer;
    p.hwnd = win;
    p.gain = volume;
    p.urlPath = url;
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    p.com = true;
    if (RangeStream::local(url) && SUCCEEDED(MFStartup(MF_VERSION))) {
        p.mf = true;
        ComPtr<RangeStream> view;
        view.Attach(new RangeStream);
        ComPtr<IMFByteStream> stream;
        if (SUCCEEDED(view->init(url)) && SUCCEEDED(MFCreateMFByteStreamOnStream(view.Get(), &stream)))
            probeAudio(stream.Get(), p.mkvAudio, p.chapters, p.hdr10, true);
    }
    p.devices = sound::endpoints();
    auto option = [&](const char *key, std::string value) {
        return api.set_option_string(h, key, value.c_str()) >= 0;
    };
    if (!p.mkvAudio.empty()) {
        // Use the same policy as Player::poll. Do not let mpv's language
        // preference silently select another track on a compatibility retry.
        int aid = 1;
        if (std::count_if(p.mkvAudio.begin(), p.mkvAudio.end(), [](auto &t) { return t.primary; }) == 1)
            for (size_t i = 0; i < p.mkvAudio.size(); ++i)
                if (p.mkvAudio[i].primary) aid = int(i + 1);
        if (p.restoreTrack >= 0 && size_t(p.restoreTrack) < p.mkvAudio.size())
            aid = p.restoreTrack + 1;
        if (!option("aid", std::to_string(aid))) return E_FAIL;
    }
    if (!option("wid", std::to_string(reinterpret_cast<uintptr_t>(win))) ||
        !option("config", "no") || !option("load-scripts", "no") ||
        !option("ao", "wasapi") || !option("access-references", "no") ||
        !option("audio-file-auto", "no") || !option("ytdl", "no") ||
        !option("input-default-bindings", "no") || !option("osc", "no") ||
        !option("sub-auto", "no") || !option("sid", "no") ||
        !option("hwdec", "auto-safe") || !option("keep-open", "yes") ||
        !option("volume", std::to_string(100 * std::cbrt(volume))) ||
        (start > 0 && !option("start", std::to_string(start))) ||
        !option("tls-verify", "yes"))
        return E_FAIL;
    if (!_wcsnicmp(url, L"https://", 8) || !_wcsnicmp(url, L"http://", 7)) {
        auto roots = sound::utf8(p.audioTrust.file());
        if (roots.empty() || !option("tls-ca-file", roots))
            return E_FAIL;
    }
    if (api.initialize(h) < 0)
        return E_FAIL;
    p.mode = L"Preparando áudio · libmpv";
    return S_OK;
}

static HRESULT videoAudio(Player &p) {
    auto set = [&](const char *name, const std::string &v) {
        return sound::MpvApi::api().set_property_string(p.videoPlayer, name, v.c_str()) < 0 ? E_FAIL : S_OK;
    };
    int ep = p.defaultDevice();
    if (!p.begin && ep && !p.mkvAudio.empty() && p.devices[ep].display && sound::occupied(p.devices[ep]))
        return AUDCLNT_E_DEVICE_IN_USE;
    std::string formats;
    p.pcmReason.clear();
    if (p.wantsHDMI(ep)) {
        if (p.sharedOnly)
            p.pcmReason = L"Saída exclusiva indisponível";
        else if (p.gain != 1)
            p.pcmReason = L"Passthrough requer volume do Prisma em 100%";
        else if (p.speed != 1)
            p.pcmReason = L"Passthrough requer velocidade 1×";
        else {
            auto add = [&](sound::Codec codec, const char *name) {
                if (p.preferHDMI || !sound::routes(p.devices, ep, codec, 0, 48000).empty()) {
                    if (!formats.empty()) formats += ',';
                    formats += name;
                }
            };
            add(sound::Codec::ac3, "ac3");
            add(sound::Codec::eac3, "eac3");
            add(sound::Codec::truehd, "truehd");
            add(sound::Codec::dts, "dts");
            add(sound::Codec::hd, "dts-hd");
        }
    }
    CHECK(set("audio-device", p.manual ? "wasapi/" + sound::wasapiID(p.devices[ep].id) : "auto"));
    CHECK(set("audio-channels", p.forcePCM ? "stereo" : "auto-safe"));
    CHECK(set("audio-spdif", formats));
    p.actual = ep;
    return S_OK;
}

static HRESULT pollVideo(Player &p, Snapshot &s) {
    const auto &api = sound::MpvApi::api();
    auto h = p.videoPlayer;
    // Apply the user's device and mode before opening the first audio track.
    if (!p.begin) {
        auto source = sound::utf8(p.urlPath);
        const char *args[] = {"loadfile", source.c_str(), "replace", nullptr};
        p.begin = GetTickCount64();
        if (api.command_async(h, 1, args) < 0) return E_FAIL;
    }
    for (;;) {
        auto ev = api.wait_event(h, 0);
        if (!ev || ev->event_id == MPV_EVENT_NONE)
            break;
        if (ev->event_id == MPV_EVENT_SHUTDOWN ||
            (ev->event_id == MPV_EVENT_COMMAND_REPLY && ev->error < 0))
            return E_FAIL;
        if (ev->event_id == MPV_EVENT_END_FILE) {
            auto end = static_cast<mpv_event_end_file *>(ev->data);
            if (!end || end->reason == MPV_END_FILE_REASON_ERROR)
                return MF_E_INVALID_FILE_FORMAT;
        }
        if (ev->event_id == MPV_EVENT_FILE_LOADED)
            p.started = true;
    }
    auto number = [&](const char *key) {
        double v = 0;
        return api.get_property(h, key, MPV_FORMAT_DOUBLE, &v) >= 0 && std::isfinite(v) ? v : 0.;
    };
    auto flag = [&](const char *key) {
        int v = 0;
        return api.get_property(h, key, MPV_FORMAT_FLAG, &v) >= 0 && v;
    };
    s = {};
    s.width = int(number("width"));
    s.height = int(number("height"));
    if (!p.started || !s.width)
        return GetTickCount64() - p.begin > 45000 ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : S_FALSE;
    RECT r{};
    GetClientRect(p.hwnd, &r);
    s.areaW = r.right;
    s.areaH = r.bottom;
    s.position = number("time-pos");
    s.duration = number("duration");
    s.paused = flag("pause");
    s.ended = flag("eof-reached");
    s.waiting = flag("paused-for-cache");
    auto read = [&](std::string key) {
        char *v = api.get_property_string(h, key.c_str());
        if (!v) return std::string();
        std::string result(v);
        api.free(v);
        return result;
    };
    if (p.videoFormat.empty() && (p.hdr10 ||
        (read("video-params/gamma") == "pq" && read("video-params/primaries") == "bt.2020")))
        p.videoFormat = L"HDR10";
    auto format = read("audio-out-params/format");
    if (!format.empty()) {
        p.mode = format.find("spdif") != std::string::npos ? L"Passthrough HDMI · libmpv" : L"PCM · libmpv";
        if (format.find("spdif") == std::string::npos) {
            auto layout = sound::mpvLayout(read("audio-out-params/channels"),
                                           unsigned(number("audio-out-params/channel-count")));
            if (!layout.empty()) p.mode += L" · " + layout;
        }
        p.detail = sound::wide(read("current-ao") + " · " + format);
        if (p.headphones) p.detail += L" · vídeo libmpv, sem objetos nativos";
    }
    if (p.tracks.empty()) {
        p.chapters.clear();
        int chapters = int(std::min(1024., number("chapter-list/count")));
        for (int i = 0; i < chapters; ++i) {
            auto key = "chapter-list/" + std::to_string(i) + "/";
            double start;
            if (api.get_property(h, (key + "time").c_str(), MPV_FORMAT_DOUBLE, &start) >= 0)
                p.chapters.push_back({start, read(key + "title")});
        }
        int count = int(number("track-list/count"));
        for (int i = 0; i < count; ++i) {
            auto key = "track-list/" + std::to_string(i) + "/";
            auto type = read(key + "type");
            if (type != "audio" && type != "video") continue;
            Track t;
            t.kind = type == "audio" ? 2 : 1;
            t.aid = int(number((key + "id").c_str()));
            if (t.kind == 2)
                t = p.mpvTrack({t.aid, int64_t(number((key + "src-id").c_str())), read(key + "codec"),
                                read(key + "lang"), read(key + "codec-profile")});
            else
                t.name = sound::wide(read(key + "codec") + " " + read(key + "title"));
            p.addTrack(std::move(t));
        }
        if (p.restoreTrack < 0) {
            int choice = p.preferredIndex(-1);
            if (choice >= 0 && p.tracks[choice].aid != int(number("aid")))
                api.set_property_string(h, "aid", std::to_string(p.tracks[choice].aid).c_str());
        }
    }
    if (p.selectingAudio) {
        if (api.set_property_string(h, "pause", "no") < 0) return E_FAIL;
        p.selectingAudio = false;
        s.paused = 0;
    }
    int aid = int(number("aid")), vid = int(number("vid"));
    for (auto &t : p.tracks)
        t.selected = t.aid == (t.kind == 2 ? aid : vid);
    s.audio = aid > 0;
    s.devices = int(p.devices.size());
    s.tracks = int(p.tracks.size());
    return S_OK;
}

static HRESULT videoCommand(Player &p, int op, double value) {
    if (!std::isfinite(value) || value < 0 || value > INT_MAX) return E_INVALIDARG;
    const auto &api = sound::MpvApi::api();
    auto h = p.videoPlayer;
    auto set = [&](const char *name, std::string v) {
        return api.set_property_string(h, name, v.c_str()) < 0 ? E_FAIL : S_OK;
    };
    switch (op) {
    case 8: return set("pause", "yes");
    case 1: {
        int paused = 0;
        if (api.get_property(h, "pause", MPV_FORMAT_FLAG, &paused) < 0) return E_FAIL;
        return set("pause", paused ? "no" : "yes");
    }
    case 2: return set("time-pos", std::to_string(value));
    case 3:
    case 4: {
        double &setting = op == 3 ? p.gain : p.speed;
        if ((op == 3 && value > 1) || (op == 4 && !value)) return E_INVALIDARG;
        bool boundary = (setting == 1) != (value == 1);
        setting = value;
        if (boundary) CHECK(videoAudio(p));
        return op == 3 ? set("volume", std::to_string(100 * std::cbrt(value)))
                       : set("speed", std::to_string(value));
    }
    case 5:
        if (size_t(value) < p.tracks.size()) {
            auto &t = p.tracks[size_t(value)];
            return set(t.kind == 2 ? "aid" : "vid", std::to_string(t.aid));
        }
        break;
    case 6:
        if (size_t(value) >= p.devices.size()) return E_INVALIDARG;
        p.manual = int(value);
        return videoAudio(p);
    case 7:
        if (value > 5) return E_INVALIDARG;
        p.setMode(int(value));
        return videoAudio(p);
    }
    return E_INVALIDARG;
}
