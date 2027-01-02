// Hardware-independent smoke test of the packaged audio runtime.
#define NOMINMAX
#include <windows.h>
#include <mferror.h>
#include <cassert>
#include <cstdio>
#include "Endpoint.h"
#include "AudioTrust.h"
#include "MpvAudio.h"

int main() {
    using namespace sound;
    assert(utf8(wide("Prisma · áudio")) == "Prisma · áudio");
    assert(wasapiID(L"{0.0.0.00000000}.{endpoint}") == "{endpoint}");
    assert(wasapiID(L"{endpoint}") == "{endpoint}");
    MpvTrack joc{1, 2, "eac3", "eng", "Dolby Digital Plus + Dolby Atmos"};
    MpvTrack thd{2, 3, "truehd", "eng", "Dolby TrueHD + Dolby Atmos"};
    assert(joc.atmos() && thd.atmos());
    thd.profile.clear();
    joc.codec = "aac";
    assert(!joc.atmos() && !thd.atmos());
    MpvAudio player;
    TrueHdClock clock;
    clock.update(-.22, false);
    assert(clock.videoWait && !clock.audioWait);
    clock.update(-.08, false);
    assert(clock.videoWait);
    clock.update(-.02, false);
    assert(!clock.videoWait);
    clock.update(.22, false);
    assert(clock.audioWait && !clock.videoWait);
    clock.update(.08, false);
    assert(clock.audioWait);
    clock.update(.02, false);
    assert(!clock.audioWait);
    clock.update(0, true);
    assert(clock.videoWait && !clock.audioWait);
    player.trueHdHdmi = true;
    assert(!player.seek(30, true) && !player.pendingSeek);
    player.trueHdHdmi = false;
    // Same codec and language, sparse container numbers, different mpv IDs.
    player.tracks = {{1, 15, "ac3", "chi", ""}, {4, 3, "ac3", "chi", ""}};
    assert(player.idForSource(3, 1) == 4);
    assert(player.idForSource(15, 4) == 1);
    assert(player.idForSource(7, 1) == 0);
    assert(player.idForSource(0, 4) == 4);
    player.tracks[0].number = 0;
    assert(player.idForSource(9, 1) == 1);
    // A manual choice must beat the demuxer's default, including while
    // the new source is still loading and the video has already sought.
    player.requestedAid = 1;
    player.selected = 4;
    assert(player.wantedId() == 1);
    player.sourceNumber = 3;
    assert(player.wantedId() == 4);
    player.tracks.erase(player.tracks.begin());
    player.sourceNumber = 9;
    player.single = true;
    player.selected = 0;
    assert(player.wantedId() == 4);
    player.primed = true;
    assert(player.seek(20) && !player.primed && player.seek(8) && player.pendingSeek && player.position == 8);
    // Neither an unfinished load nor a restart from the previous track
    // may release the video clock while the new format is being negotiated.
    assert(!player.switchTrack(4, 3, 8));
    player.loaded = true;
    player.playbackRestarted();
    assert(!player.primed);
    player.pendingSeek = false;
    ++player.seekSerial;
    player.playbackRestarted();
    assert(!player.primed);
    player.acknowledgedSeek = player.seekSerial;
    player.playbackRestarted();
    assert(player.primed);
    // A 200 response without byte ranges cannot acknowledge a seek.
    // Stay primed and discard the old track's clock and format instead.
    player.sequential = true;
    player.ready = player.encoded = true;
    player.previous = 13;
    auto serial = player.seekSerial;
    assert(player.resumeTrack(12));
    assert(player.primed && !player.pendingSeek && player.seekSerial == serial);
    assert(!player.ready && !player.encoded && player.previous < 0 && player.position == 12);
    player.sequential = false;
    player.loaded = false;
    player.tracks.clear();
    assert(player.wantedId() == 0);
    assert(player.api.ready);
    player.handle = player.api.create();
    assert(player.handle);
    assert(player.api.set_option_string(player.handle, "config", "no") >= 0);
    assert(player.api.set_option_string(player.handle, "load-scripts", "no") >= 0);
    assert(player.api.set_option_string(player.handle, "ao", "wasapi") >= 0);
    std::wstring pem;
    {
        AudioTrust trust;
        pem = trust.file();
        assert(!pem.empty() && trust.file() == pem);
        assert(GetFileAttributesW(pem.c_str()) != INVALID_FILE_ATTRIBUTES);
        assert(player.api.set_option_string(player.handle, "tls-verify", "yes") >= 0);
        assert(player.api.set_option_string(player.handle, "tls-ca-file", utf8(pem).c_str()) >= 0);
    }
    assert(GetFileAttributesW(pem.c_str()) == INVALID_FILE_ATTRIBUTES);
    assert(player.api.set_option_string(player.handle, "audio-spdif", "ac3,eac3,truehd,dts,dts-hd") >= 0);
    assert(player.api.initialize(player.handle) >= 0);
    assert(!player.get("mpv-version").empty() && !player.get("ffmpeg-version").empty());
    assert(player.volume(0) && player.volume(.5));
    printf("Audio runtime OK: %s, FFmpeg %s\n", player.get("mpv-version").c_str(),
           player.get("ffmpeg-version").c_str());
}
