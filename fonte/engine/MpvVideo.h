#pragma once
// Separate from MpvAudio: one clock and one demuxer for both streams.
static HRESULT openVideo(Player &p, HWND win, LPCWSTR url, double start, double volume) {
    const auto &api = sound::MpvApi::api();
    if (!api.ready || !(p.videoPlayer = api.create()))
        return E_FAIL;
    auto h = p.videoPlayer;
    p.hwnd = win;
    CHECK(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    p.com = true;
    p.devices = sound::endpoints();
    auto option = [&](const char *key, std::string value) {
        return api.set_option_string(h, key, value.c_str()) >= 0;
    };
    if (!option("wid", std::to_string(reinterpret_cast<uintptr_t>(win))) ||
        !option("config", "no") || !option("load-scripts", "no") ||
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
    auto source = sound::utf8(url);
    const char *args[] = {"loadfile", source.c_str(), "replace", nullptr};
    p.begin = GetTickCount64();
    p.mode = L"libmpv · PCM";
    return api.command_async(h, 1, args) < 0 ? E_FAIL : S_OK;
}

static HRESULT pollVideo(Player &p, Snapshot &s) {
    const auto &api = sound::MpvApi::api();
    auto h = p.videoPlayer;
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
    if (p.tracks.empty()) {
        auto read = [&](std::string key) {
            char *v = api.get_property_string(h, key.c_str());
            if (!v) return wstring();
            auto result = sound::wide(v);
            api.free(v);
            return result;
        };
        int count = int(number("track-list/count"));
        for (int i = 0; i < count; ++i) {
            auto key = "track-list/" + std::to_string(i) + "/";
            auto type = read(key + "type");
            if (type != L"audio" && type != L"video") continue;
            Track t;
            t.kind = type == L"audio" ? 2 : 1;
            t.aid = int(number((key + "id").c_str()));
            t.name = read(key + "codec") + L" " + read(key + "lang") + L" " + read(key + "title");
            p.tracks.push_back(t);
        }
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
    case 1: {
        int paused = 0;
        if (api.get_property(h, "pause", MPV_FORMAT_FLAG, &paused) < 0) return E_FAIL;
        return set("pause", paused ? "no" : "yes");
    }
    case 2: return set("time-pos", std::to_string(value));
    case 3: return set("volume", std::to_string(100 * std::cbrt(value)));
    case 4: return set("speed", std::to_string(value));
    case 5:
        if (size_t(value) < p.tracks.size()) {
            auto &t = p.tracks[size_t(value)];
            return set(t.kind == 2 ? "aid" : "vid", std::to_string(t.aid));
        }
        break;
    case 6:
        if (size_t(value) >= p.devices.size()) return E_INVALIDARG;
        CHECK(set("audio-device", value == 0 ? "auto" : "wasapi/" + sound::utf8(p.devices[int(value)].id)));
        p.manual = int(value);
        p.actual = p.defaultDevice();
        return S_OK;
    case 7:
        if (value > 4) return E_INVALIDARG;
        CHECK(set("audio-channels", value == 1 ? "stereo" : "auto-safe"));
        p.setMode(int(value));
        p.pcmReason = value == 2 || value == 3 ? L"Modo de compatibilidade · PCM" : L"";
        return S_OK;
    }
    return E_INVALIDARG;
}
