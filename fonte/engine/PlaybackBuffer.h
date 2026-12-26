#pragma once
#include <propsys.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>

namespace playback {
using Microsoft::WRL::ComPtr;
constexpr LONG networkSeconds = 10;
constexpr ULONGLONG second = 10000000; // Media Foundation uses 100 ns units.

// MFNETSOURCE_BUFFERINGTIME, PID 0 (not declared in some MinGW SDKs).
inline ComPtr<IPropertyStore> networkOptions() {
    constexpr PROPERTYKEY bufferingTime = {
        {0x3cb1f276,0x0505,0x4c5d,{0xae,0x71,0x0a,0x55,0x63,0x44,0xef,0xa1}},0};
    ComPtr<IPropertyStore> options;
    if (SUCCEEDED(PSCreateMemoryPropertyStore(IID_PPV_ARGS(&options)))) {
        PROPVARIANT seconds = {};
        seconds.vt = VT_I4;
        seconds.lVal = networkSeconds;
        if (FAILED(options->SetValue(bufferingTime, seconds)))
            options.Reset();
    }
    return options;
}

// The custom source already owns its byte stream. Use that same connection,
// and leave the source's defaults alone if it cannot describe the media.
inline void tuneStream(IMFByteStream *stream, IMFPresentationDescriptor *pd) {
    ComPtr<IMFByteStreamBuffering> buffering;
    UINT64 bytes = 0, duration = 0;
    if (FAILED(stream->QueryInterface(IID_PPV_ARGS(&buffering))) ||
        FAILED(stream->GetLength(&bytes)) || !bytes || bytes == ~UINT64(0) ||
        FAILED(pd->GetUINT64(MF_PD_DURATION, &duration)) || !duration || duration == ~UINT64(0))
        return;
    double bitsPerSecond = double(bytes) * 8 * second / duration;
    if (bitsPerSecond < 1 || bitsPerSecond > MAXDWORD)
        return;
    MF_LEAKY_BUCKET_PAIR bucket = {DWORD(bitsPerSecond), 500};
    MFBYTESTREAM_BUFFERING_PARAMS params = {};
    params.cbTotalFileSize = bytes;
    params.cbPlayableDataSize = ~QWORD(0);
    params.prgBuckets = &bucket;
    params.cBuckets = 1;
    params.qwNetBufferingTime = networkSeconds * second;
    params.qwExtraBufferingTimeDuringSeek = 2 * second;
    params.qwPlayDuration = duration;
    params.dRate = 1.0f;
    if (SUCCEEDED(buffering->SetBufferingParams(&params)))
        buffering->EnableBuffering(TRUE);
}
} // namespace playback
