#pragma once
#include "mpv/client.h"
#include "Endpoint.h"
#include "ChannelLayout.h"
#include <mferror.h>
#include <algorithm>
#include <cmath>
#include <shlwapi.h>
#include <string>

namespace sound {
inline std::string utf8(const std::wstring &s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, 0);
    if (n)
        WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}
inline std::wstring wide(const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring out(n, 0);
    if (n)
        MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

// Resolve only the packaged library beside Prisma.UI.exe. Never search the
// media directory or PATH. Keep the module loaded across playback sessions.
struct MpvApi {
#define PR_MPV_LIST(X)                                                                                       \
    X(client_api_version)                                                                                    \
    X(create)                                                                                                \
    X(initialize)                                                                                            \
    X(terminate_destroy)                                                                                     \
    X(set_option_string) X(set_property) X(set_property_string) X(get_property) X(get_property_string)       \
        X(command_async) X(wait_event) X(request_log_messages) X(free)
#define PR_DECLARE(f) decltype(&mpv_##f) f = nullptr;
    PR_MPV_LIST(PR_DECLARE)
#undef PR_DECLARE
    bool ready = false;
    MpvApi() {
        wchar_t path[32768];
        DWORD n = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
        if (!n || n >= std::size(path))
            return;
        std::wstring file(path, n);
        file.resize(file.find_last_of(L"\\/") + 1);
        file += L"libmpv-2.dll";
        auto dll = LoadLibraryExW(file.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
            return;
#define PR_LOAD(f)                                                                                           \
    f = reinterpret_cast<decltype(f)>(GetProcAddress(dll, "mpv_" #f));                                       \
    if (!f)                                                                                                  \
        return;
        PR_MPV_LIST(PR_LOAD)
#undef PR_LOAD
#undef PR_MPV_LIST
        ready = (client_api_version() >> 16) == 2;
    }
    static const MpvApi &api() {
        static MpvApi instance;
        return instance;
    }
};
inline std::string wasapiID(const std::wstring &id) {
    auto device = utf8(id);
    const std::string prefix = "{0.0.0.00000000}.";
    if (device.rfind(prefix, 0) == 0)
        device.erase(0, prefix.size());
    return device;
}
struct MpvTrack {
    int id;
    int64_t number;
    std::string codec, lang, profile;
    bool atmos() const {
        return (codec == "truehd" || codec == "eac3") && profile.find("Dolby Atmos") != std::string::npos;
    }
};
// Keep compressed frames intact. Only the clock that is ahead waits.
struct TrueHdClock {
    bool videoWait = false, audioWait = false;
    void update(double delta, bool buffering) {
        videoWait = buffering || delta < (videoWait ? -.035 : -.150);
        audioWait = !videoWait && delta > (audioWait ? .035 : .150);
    }
};
struct MpvAudio {
    bool trueHdHdmi = false;
    TrueHdClock sync;
    const MpvApi &api = MpvApi::api();
    mpv_handle *handle = nullptr;
    bool exclusive = false, loaded = false, paused = true, ready = false, encoded = false, done = false;
    int selected = 0, requestedAid = 0;
    bool single = false, pendingSeek = false, primed = false;
    bool sequential = false;
    ULONGLONG switchingUntil = 0;
    uint64_t seekSerial = 1, acknowledgedSeek = 1;
    ULONGLONG checkStateAt = 0;
    uint64_t sourceNumber = 0;
    std::vector<MpvTrack> tracks;
    double baseSpeed = 1, clockSpeed = 1, previous = -1, position = 0;
    ULONGLONG progress = GetTickCount64(), lastSeek = 0, lastTune = 0;
    std::wstring status, detail;
    ~MpvAudio() {
        if (handle)
            api.terminate_destroy(handle);
    }

    std::string get(const std::string &key) const {
        char *p = api.get_property_string(handle, key.c_str());
        if (!p)
            return {};
        std::string value(p);
        api.free(p);
        return value;
    }
    int64_t integer(const std::string &key) const {
        int64_t v = 0;
        api.get_property(handle, key.c_str(), MPV_FORMAT_INT64, &v);
        return v;
    }
    bool set(const char *name, double value) {
        return api.set_property(handle, name, MPV_FORMAT_DOUBLE, &value) >= 0;
    }
    bool volume(double gain) {
        // mpv uses a cubic volume taper. Prisma's volume is linear.
        return set("volume", 100.0 * std::cbrt(gain));
    }
    bool pause(bool yes) {
        if (paused == yes)
            return true;
        int flag = yes;
        if (api.set_property(handle, "pause", MPV_FORMAT_FLAG, &flag) < 0)
            return false;
        paused = yes;
        return true;
    }
    bool seek(double pos, bool correction = false) {
        if (trueHdHdmi && correction) return false;
        sync = {};
        primed = false;
        position = std::max(0., pos);
        if (!loaded) {
            pendingSeek = true;
            return true;
        }
        pendingSeek = false;
        // keep-open pauses automatically at EOF. Read back the actual
        // state so the next clock update can resume after a seek.
        paused = get("pause") == "yes";
        std::string seconds = std::to_string(position);
        const char *args[] = {"seek", seconds.c_str(), "absolute+exact", nullptr};
        lastSeek = GetTickCount64();
        if (!correction) {
            progress = lastSeek;
            previous = -1;
        }
        checkStateAt = 0;
        done = false;
        return api.command_async(handle, ++seekSerial, args) >= 0;
    }
    bool open(const std::wstring &url, const Endpoint &ep, int aid, double target, double gain, double speed,
              bool bitstream, bool stereo, uint64_t number = 0, bool onlyTrack = false,
              const std::wstring &tlsRoots = {}, bool streaming = false, bool trueHd = false) {
        trueHdHdmi = bitstream && trueHd;
        sourceNumber = number;
        requestedAid = aid;
        single = onlyTrack;
        if (!api.ready || !(handle = api.create()))
            return false;
        auto option = [&](const char *k, const std::string &v) {
            return api.set_option_string(handle, k, v.c_str()) >= 0;
        };
        std::wstring file = url;
        if (!_wcsnicmp(url.c_str(), L"file:", 5)) {
            wchar_t path[32768];
            DWORD n = DWORD(std::size(path));
            if (FAILED(PathCreateFromUrlW(url.c_str(), path, &n, 0)))
                return false;
            file = path;
        }
        std::string device = wasapiID(ep.id);
        exclusive = bitstream;
        position = target;
        baseSpeed = clockSpeed = speed;
        // Disable config, external tracks, scripts and playlist references for
        // untrusted URLs. Only the Media Engine is allowed to render video.
        for (auto [k, v] : std::initializer_list<std::pair<const char *, const char *>>{
                 {"config", "no"},
                 {"load-scripts", "no"},
                 {"ytdl", "no"},
                 {"access-references", "no"},
                 {"audio-file-auto", "no"},
                 {"sub-auto", "no"},
                 {"vid", "no"},
                 {"sid", "no"},
                 {"audio-display", "no"},
                 {"pause", "yes"},
                 {"keep-open", "yes"},
                 {"idle", "yes"},
                 {"terminal", "no"},
                 {"audio-fallback-to-null", "no"},
                 {"network-timeout", "10"},
                 {"ao", "wasapi"},
                 {"audio-exclusive", bitstream ? "yes" : "no"},
                 {"audio-spdif", bitstream ? "ac3,eac3,truehd,dts,dts-hd" : ""},
                 {"audio-channels", stereo ? "stereo" : "auto-safe"}}) {
            if (!option(k, v)) {
                detail = L"Opção libmpv indisponível · " + wide(k);
                return false;
            }
        }
        if (trueHdHdmi) {
            // SPDIF is selected independently of the normal decoder list.
            // Do not let libmpv reopen the track with a PCM decoder on AO failure.
            if (!option("audio-spdif", "truehd") || !option("ad", "-") ||
                !option("audio-buffer", "0.5") || !option("cache", "yes") ||
                !option("cache-secs", "8") || !option("demuxer-readahead-secs", "8") ||
                !option("cache-pause", "yes") || !option("cache-pause-initial", "yes") ||
                !option("cache-pause-wait", "2"))
                return false;
        } else if (streaming) {
            // When a server ignores Range we cannot rewind the next track
            // to the video clock. Keep the demuxer close to that clock.
            option("cache", "no");
            option("demuxer-readahead-secs", "0");
            option("audio-buffer", "0.08");
        } else if (url.rfind(L"http://127.0.0.1:", 0) == 0 && url.find(L"/media/") != std::wstring::npos) {
            // Bound audio read-ahead so it stays within the shared video window.
            option("cache-secs", "5");
            option("demuxer-readahead-secs", "5");
        }
        if (!device.empty() && !option("audio-device", "wasapi/" + device))
            return false;
        if (aid > 0 && !option("aid", std::to_string(aid)))
            return false;
        if (target > 0 && !option("start", std::to_string(target)))
            return false;
        if (!option("tls-verify", "yes") ||
            (!tlsRoots.empty() && !option("tls-ca-file", utf8(tlsRoots))))
            return false;
        if (api.initialize(handle) < 0)
            return false;
        if (!volume(gain) || !set("speed", speed))
            return false;
        api.request_log_messages(handle, trueHdHdmi ? "v" : "warn");
        auto source = utf8(file);
        const char *args[] = {"loadfile", source.c_str(), "replace", nullptr};
        return api.command_async(handle, 1, args) >= 0;
    }
    int idForSource(uint64_t number, int fallback) const {
        if (single && tracks.size() == 1)
            return tracks.front().id;
        if (!number)
            return fallback;
        for (const auto &track : tracks) {
            if (track.number > 0 && uint64_t(track.number) == number)
                return track.id;
        }
        // Some demuxers don't publish src-id. Only use an ordinal when
        // it doesn't refer to a different known source track.
        for (const auto &track : tracks)
            if (track.id == fallback && track.number > 0)
                return 0;
        return fallback;
    }
    int wantedId() const {
        // Never substitute a different language just because the demuxer
        // selected its own default. A lone track may have a non-1 ID.
        if (!requestedAid && !sourceNumber && tracks.size() == 1)
            return tracks.front().id;
        int wanted = idForSource(sourceNumber, requestedAid ? requestedAid : selected);
        for (const auto &track : tracks)
            if (wanted > 0 && track.id == wanted)
                return wanted;
        return 0;
    }
    bool ensureTrack(int wanted) {
        if (wanted <= 0)
            return false;
        if (integer("aid") != wanted &&
            api.set_property_string(handle, "aid", std::to_string(wanted).c_str()) < 0)
            return false;
        return integer("aid") == wanted;
    }
    // Reuse the open demuxer. The audio device may still need to change
    // carrier (for example DTS-HD -> AC-3), so invalidate its old status.
    bool switchTrack(int aid, uint64_t number, double target) {
        if (!loaded || done || !pause(true))
            return false;
        requestedAid = aid;
        sourceNumber = number;
        const int wanted = wantedId();
        if (!ensureTrack(wanted))
            return false;
        selected = wanted;
        return resumeTrack(target);
    }
    bool resumeTrack(double target) {
        ready = encoded = false;
        status.clear();
        detail.clear();
        if (sequential) {
            // Changing aid is sufficient on a linear stream. A seek command
            // would never receive a corresponding PLAYBACK_RESTART here.
            previous = -1;
            position = target;
            progress = GetTickCount64();
            switchingUntil = progress + 160;
            checkStateAt = 0;
            return true;
        }
        return seek(target);
    }
    void playbackRestarted() {
        primed = loaded && !pendingSeek && acknowledgedSeek == seekSerial;
        checkStateAt = 0;
    }
    void readTracks() {
        tracks.clear();
        int count = int(std::min<int64_t>(integer("track-list/count"), 512));
        for (int i = 0; i < count; i++) {
            auto base = "track-list/" + std::to_string(i) + "/";
            if (get(base + "type") != "audio")
                continue;
            tracks.push_back({int(integer(base + "id")), integer(base + "src-id"), get(base + "codec"),
                              get(base + "lang"), get(base + "codec-profile")});
        }
        selected = int(integer("aid"));
    }
    // Media Engine is the master clock. Correct small drift gradually and
    // seek after discontinuities. Bitstreams must always run at exactly 1x.
    HRESULT tick(double video, bool hold, double duration, bool waitingForAudio = false) {
        const auto now = GetTickCount64();
        for (int i = 0; i < 128; i++) {
            auto *ev = api.wait_event(handle, 0);
            if (!ev || ev->event_id == MPV_EVENT_NONE)
                break;
            if (ev->event_id == MPV_EVENT_LOG_MESSAGE && exclusive) {
                auto *msg = static_cast<mpv_event_log_message *>(ev->data);
                if (msg && msg->text && strstr(msg->text, "Falling back to PCM output"))
                    return AUDCLNT_E_UNSUPPORTED_FORMAT;
            }
            if (ev->event_id == MPV_EVENT_SHUTDOWN || ev->event_id == MPV_EVENT_QUEUE_OVERFLOW ||
                (ev->event_id == MPV_EVENT_COMMAND_REPLY && ev->error < 0 &&
                 (ev->reply_userdata == 1 || ev->reply_userdata == seekSerial)))
                return E_FAIL;
            if (ev->event_id == MPV_EVENT_COMMAND_REPLY && ev->reply_userdata == seekSerial)
                acknowledgedSeek = seekSerial;
            if (ev->event_id == MPV_EVENT_PLAYBACK_RESTART)
                playbackRestarted();
            if (ev->event_id == MPV_EVENT_END_FILE) {
                auto *end = static_cast<mpv_event_end_file *>(ev->data);
                if (!end || end->reason != MPV_END_FILE_REASON_EOF)
                    return MF_E_INVALID_FILE_FORMAT;
                done = true;
            }
            if (ev->event_id == MPV_EVENT_FILE_LOADED) {
                progress = now;
                readTracks();
                const int wanted = wantedId();
                if (trueHdHdmi && std::none_of(tracks.begin(), tracks.end(), [wanted](const MpvTrack &t) {
                        return t.id == wanted && t.codec == "truehd";
                    }))
                    return MF_E_INVALIDMEDIATYPE;
                if (!ensureTrack(wanted))
                    return MF_E_INVALIDMEDIATYPE;
                selected = wanted;
                loaded = true;
                sequential = get("seekable") == "no";
                const double desired = pendingSeek || hold || trueHdHdmi ? position : video;
                if (sequential)
                    pendingSeek = false;
                else if ((pendingSeek || std::abs(desired - position) > .12) && !seek(desired))
                    return E_FAIL;
            }
        }
        if (!loaded)
            return now - progress > 12000 ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : S_OK;
        if (now >= checkStateAt) {
            // keep-open can pause internally at EOF. Re-read the actual
            // state on restart instead of trusting the last command.
            paused = get("pause") == "yes";
            if (!ensureTrack(selected))
                return MF_E_INVALIDMEDIATYPE;
            checkStateAt = now + 750;
        }
        if (done || get("eof-reached") == "yes") {
            if (!hold && std::isfinite(duration) && duration > video + 1 && now > lastSeek + 800)
                return MF_E_END_OF_STREAM;
            return S_OK;
        }
        // A new track may already be a few packets ahead. Let the picture
        // catch up without seeking or time-stretching compressed audio.
        bool ahead = sequential && previous > video + .10;
        if (trueHdHdmi) {
            const auto format = get("audio-out-params/format");
            if (!format.empty() && format != "spdif-truehd")
                return AUDCLNT_E_UNSUPPORTED_FORMAT;
            if (waitingForAudio) hold = false;
            if (!hold && primed) {
                double audio = 0;
                const bool valid = api.get_property(handle, "audio-pts", MPV_FORMAT_DOUBLE, &audio) >= 0 &&
                                   std::isfinite(audio);
                sync.update(valid ? audio - video : 0., get("paused-for-cache") == "yes" ||
                            format.empty() || (ready && !valid));
            }
            ahead = sync.audioWait || format.empty() || !primed;
        }
        if (!pause(hold || ahead))
            return E_FAIL;
        if (hold || (ahead && (!trueHdHdmi || sync.audioWait)))
            progress = now;
        if (now < switchingUntil)
            return S_OK;
        auto driver = get("current-ao");
        if (driver == "null")
            return AUDCLNT_E_DEVICE_INVALIDATED;
        double pts = 0;
        if (primed && driver == "wasapi" && api.get_property(handle, "audio-pts", MPV_FORMAT_DOUBLE, &pts) >= 0 &&
            std::isfinite(pts)) {
            if (!ready) {
                auto fmt = get("audio-out-params/format");
                if (!fmt.empty()) {
                    encoded = fmt.find("spdif") != std::string::npos;
                    if (exclusive && !encoded)
                        return AUDCLNT_E_UNSUPPORTED_FORMAT;
                    status = encoded ? L"Passthrough HDMI · libmpv" : L"PCM · libmpv";
                    auto channels = integer("audio-out-params/channel-count");
                    auto hz = integer("audio-out-params/samplerate");
                    if (!encoded && channels > 0)
                        status += L" · " + mpvLayout(get("audio-out-params/channels"), channels);
                    if (hz > 0)
                        status += L" · " + std::to_wstring(hz) + L" Hz";
                    detail = exclusive ? L"WASAPI exclusivo" : L"WASAPI compartilhado";
                    auto track =
                        std::find_if(tracks.begin(), tracks.end(), [&](auto &t) { return t.id == selected; });
                    if (track != tracks.end()) {
                        detail += L" · " + wide(track->profile.empty() ? track->codec : track->profile);
                        if (track->atmos()) {
                            if (encoded)
                                status += L" · Dolby Atmos";
                            else
                                detail += L" · mix PCM sem objetos";
                        }
                    }
                    if (encoded)
                        detail += L" · " + wide(fmt);
                    else {
                        auto input = get("audio-params/channels");
                        auto output = get("audio-out-params/channels");
                        if (!input.empty() && !output.empty())
                            {
                                auto from = mpvLayout(input), to = mpvLayout(output, channels);
                                detail += L" · PCM " + (from.empty() ? wide(input) : from) +
                                          L" → " + (to.empty() ? wide(output) : to);
                            }
                    }
                    ready = true;
                }
            }
            if (ready && std::abs(pts - previous) > .002)
                progress = now;
            previous = pts;
            if (!trueHdHdmi && !hold && now > lastSeek + 900 && now > lastTune + 250 && get("seeking") != "yes") {
                double drift = pts - video;
                lastTune = now;
                if (!sequential && std::abs(drift) > .20) {
                    if (!seek(video, true))
                        return E_FAIL;
                } else if (!exclusive) {
                    double desired =
                        baseSpeed *
                        (1. + (std::abs(drift) < .025 ? 0. : std::clamp(-drift * .25, -.025, .025)));
                    if (std::abs(clockSpeed - desired) > .002 && set("speed", desired))
                        clockSpeed = desired;
                }
            }
        }
        return now > progress + (trueHdHdmi ? 20000 : 5000) ? HRESULT_FROM_WIN32(ERROR_TIMEOUT) : S_OK;
    }
};
} // namespace sound
