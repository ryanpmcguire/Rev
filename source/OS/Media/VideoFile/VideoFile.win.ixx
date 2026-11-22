module;

#include <cstdint>
#include <sstream>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

export module Rev.Media.NativeVideoFile;

import Rev.Media.VideoFile.Types;

export namespace Rev::Media {

    // Media Foundation Source Reader, synchronous mode, Windows' built-in
    // decoders only. Owns the reader, at most two samples (the last delivered
    // and one read ahead), and this thread's COM/MF references.
    struct NativeVideoFile {

        NativeVideoFile() = default;
        NativeVideoFile(const NativeVideoFile&) = delete;
        NativeVideoFile& operator=(const NativeVideoFile&) = delete;
        ~NativeVideoFile() { close(); }

        static std::string hresultMessage(const char* action, HRESULT result) {
            std::ostringstream message;
            message << action << " (HRESULT 0x" << std::hex << static_cast<unsigned long>(result) << ")";
            return message.str();
        }

        bool open(const std::wstring& path, std::string& error) {
            close();

            // Same lifetime pattern as NativeCamera::open: COM per calling
            // thread (tolerating an STA caller), MFStartup per object
            // (Media Foundation reference-counts it), both balanced in close().
            HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ownsCom = SUCCEEDED(result);
            if (FAILED(result) && result != RPC_E_CHANGED_MODE) {
                error = hresultMessage("Could not initialize COM for video decoding", result);
                return false;
            }
            result = MFStartup(MF_VERSION);
            if (FAILED(result)) {
                error = hresultMessage("Could not start Media Foundation", result);
                close();
                return false;
            }
            ownsMediaFoundation = true;

            IMFAttributes* attributes = nullptr;
            result = MFCreateAttributes(&attributes, 1);
            // Advanced processing: the reader's video processor converts the
            // decoder's output to RGB32 AND scales it to the size we set, so a
            // large source is delivered at display size.
            if (SUCCEEDED(result)) { result = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE); }
            if (SUCCEEDED(result)) { result = MFCreateSourceReaderFromURL(path.c_str(), attributes, &reader); }
            if (attributes) { attributes->Release(); }
            if (FAILED(result)) {
                error = hresultMessage("Could not open the video file", result);
                close();
                return false;
            }

            // Only the first video stream is decoded; an audio-only file fails here.
            reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
            result = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
            if (FAILED(result)) {
                error = result == MF_E_INVALIDSTREAMNUMBER
                    ? std::string("The file has no video stream")
                    : hresultMessage("Could not select the video stream", result);
                close();
                return false;
            }

            if (!readInfo(error)) { close(); return false; }
            return true;
        }

        const VideoFileInfo& info() const { return details; }

        bool decode(int64_t time, uint8_t* rgba, int width, int height, int stride,
                    VideoFrame& out, std::string& error) {
            if (!prepare(rgba, width, height, stride, error)) { return false; }
            if (time < 0) { error = "The requested time is negative"; return false; }

            // Inside the frame last delivered: convert it again, decode nothing.
            if (held && heldDuration > 0 && time >= heldTime && time < heldTime + heldDuration) {
                return deliverHeld(time, rgba, width, height, stride, out, error);
            }

            // Forward of the last delivered frame: read on without seeking.
            // At worst this decodes up to one keyframe interval more than a
            // seek would; sequential playback costs one sample.
            // Otherwise (backward, or nothing delivered yet): seek. MF lands
            // on the keyframe at or before `time`.
            bool forward = held && time >= heldTime;
            if (!forward) {
                PROPVARIANT position;
                PropVariantInit(&position);
                position.vt = VT_I8;
                position.hVal.QuadPart = time;
                HRESULT result = reader->SetCurrentPosition(GUID_NULL, position);
                PropVariantClear(&position);
                if (FAILED(result)) {
                    error = hresultMessage("Could not seek the video file", result);
                    return false;
                }
                releaseSamples();
            }

            // The answer is the last sample whose PTS <= time. It is known once
            // its reported duration covers `time`, or once a later PTS is read.
            for (;;) {
                if (!pending && !pull(error)) {
                    // Stream end: the last frame read is the answer when it
                    // starts at or before `time` and has no duration to refute it.
                    if (error.empty() && held && heldTime <= time && heldDuration == 0) {
                        return deliverHeld(time, rgba, width, height, stride, out, error);
                    }
                    out = { heldTime, heldDuration, false };
                    if (error.empty()) { error = "End of stream"; }
                    return false;
                }
                // `pending` holds the next unconsumed sample.
                if (pendingTime > time) {
                    // Before the first frame (or the seek landed after `time`):
                    // the earliest frame there is, marked inexact.
                    if (!held) { promote(); }
                    return deliverHeld(time, rgba, width, height, stride, out, error);
                }
                promote();
                if (heldDuration > 0 && time < heldTime + heldDuration) {
                    return deliverHeld(time, rgba, width, height, stride, out, error);
                }
            }
        }

        bool next(uint8_t* rgba, int width, int height, int stride,
                  VideoFrame& out, std::string& error) {
            if (!prepare(rgba, width, height, stride, error)) { return false; }
            if (!pending && !pull(error)) {
                out = { heldTime, heldDuration, false };
                if (error.empty()) { error = "End of stream"; }
                return false;
            }
            promote();
            if (!convert(held, rgba, width, height, stride, error)) { return false; }
            out = { heldTime, heldDuration, false };
            return true;
        }

    private:
        bool readInfo(std::string& error) {
            details = {};
            IMFMediaType* native = nullptr;
            HRESULT result = reader->GetNativeMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &native);
            if (FAILED(result)) {
                error = hresultMessage("Could not read the video stream's type", result);
                return false;
            }
            UINT32 w = 0, h = 0, num = 0, den = 0;
            MFGetAttributeSize(native, MF_MT_FRAME_SIZE, &w, &h);
            details.width = static_cast<int>(w);
            details.height = static_cast<int>(h);
            if (SUCCEEDED(MFGetAttributeRatio(native, MF_MT_FRAME_RATE, &num, &den)) && den != 0) {
                details.nominalRate = { num, den };
            }
            details.variableRate = details.nominalRate.den == 0;
            num = den = 0;
            if (SUCCEEDED(MFGetAttributeRatio(native, MF_MT_PIXEL_ASPECT_RATIO, &num, &den))) {
                details.pixelAspect = { num, den };
            }
            UINT32 rotation = 0;
            if (SUCCEEDED(native->GetUINT32(MF_MT_VIDEO_ROTATION, &rotation))) {
                details.rotation = static_cast<int>(rotation);
            }
            GUID subtype{};
            if (SUCCEEDED(native->GetGUID(MF_MT_SUBTYPE, &subtype))) {
                char fourcc[5] = { char(subtype.Data1 & 0xFF), char((subtype.Data1 >> 8) & 0xFF),
                    char((subtype.Data1 >> 16) & 0xFF), char((subtype.Data1 >> 24) & 0xFF), 0 };
                details.codec = fourcc;
            }
            native->Release();

            PROPVARIANT duration;
            PropVariantInit(&duration);
            if (SUCCEEDED(reader->GetPresentationAttribute(
                    static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration))
                && duration.vt == VT_UI8) {
                details.duration = static_cast<int64_t>(duration.uhVal.QuadPart);
            }
            PropVariantClear(&duration);
            return true;
        }

        // Validates the caller's buffer and sets the reader's output to RGB32
        // at width x height, only when that size changes.
        bool prepare(uint8_t* rgba, int width, int height, int stride, std::string& error) {
            error.clear();
            if (!reader) { error = "The video file is not open"; return false; }
            if (!rgba || width <= 0 || height <= 0) { error = "The output size is empty"; return false; }
            if (static_cast<int64_t>(stride) < static_cast<int64_t>(width) * 4) {
                error = "The output stride is smaller than width * 4";
                return false;
            }
            if (width == outputWidth && height == outputHeight) { return true; }

            IMFMediaType* output = nullptr;
            HRESULT result = MFCreateMediaType(&output);
            if (SUCCEEDED(result)) { result = output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video); }
            if (SUCCEEDED(result)) { result = output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32); }
            if (SUCCEEDED(result)) { result = MFSetAttributeSize(output, MF_MT_FRAME_SIZE, UINT32(width), UINT32(height)); }
            if (SUCCEEDED(result)) {
                result = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, output);
            }
            if (output) { output->Release(); }

            // Judge from what the reader reports, not what was asked.
            IMFMediaType* current = nullptr;
            UINT32 w = 0, h = 0;
            if (SUCCEEDED(result)) {
                result = reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &current);
            }
            if (SUCCEEDED(result)) { result = MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &w, &h); }
            LONG defaultStride = 0;
            if (SUCCEEDED(result)) {
                UINT32 reported = 0;
                if (SUCCEEDED(current->GetUINT32(MF_MT_DEFAULT_STRIDE, &reported))) {
                    defaultStride = static_cast<LONG>(static_cast<INT32>(reported));
                }
                else { result = MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, w, &defaultStride); }
            }
            if (current) { current->Release(); }

            outputWidth = outputHeight = 0;
            if (FAILED(result)) {
                error = hresultMessage("Could not set the decoder's output size", result);
                return false;
            }
            if (int(w) != width || int(h) != height) {
                error = "The decoder delivers " + std::to_string(w) + "x" + std::to_string(h)
                    + ", not the requested " + std::to_string(width) + "x" + std::to_string(height);
                return false;
            }
            outputWidth = width;
            outputHeight = height;
            outputStride = defaultStride;
            // Samples decoded at the previous size are stale; the next decode() seeks.
            releaseSamples();
            return true;
        }

        // Reads one sample into `pending`. False at stream end (error empty)
        // or on a decode failure (error set).
        bool pull(std::string& error) {
            for (;;) {
                DWORD flags = 0;
                LONGLONG timestamp = 0;
                IMFSample* sample = nullptr;
                HRESULT result = reader->ReadSample(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &flags, &timestamp, &sample);
                if (FAILED(result) || (flags & MF_SOURCE_READERF_ERROR)) {
                    if (sample) { sample->Release(); }
                    error = hresultMessage("Could not decode the video file", FAILED(result) ? result : E_FAIL);
                    return false;
                }
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                    if (sample) { sample->Release(); }
                    return false;
                }
                if (!sample) { continue; }   // a stream tick (gap): no frame
                LONGLONG duration = 0;
                if (FAILED(sample->GetSampleDuration(&duration))) { duration = 0; }
                if (pending) { pending->Release(); }
                pending = sample;
                pendingTime = timestamp;
                pendingDuration = duration;
                return true;
            }
        }

        void promote() {
            if (!pending) { return; }
            if (held) { held->Release(); }
            held = pending;
            heldTime = pendingTime;
            heldDuration = pendingDuration;
            pending = nullptr;
        }

        bool deliverHeld(int64_t time, uint8_t* rgba, int width, int height, int stride,
                         VideoFrame& out, std::string& error) {
            if (!convert(held, rgba, width, height, stride, error)) { return false; }
            out = { heldTime, heldDuration, heldDuration > 0 && time >= heldTime && time < heldTime + heldDuration };
            return true;
        }

        // RGB32 (B G R X) rows into the caller's RGBA rows, alpha opaque.
        bool convert(IMFSample* sample, uint8_t* rgba, int width, int height, int stride, std::string& error) {
            IMFMediaBuffer* buffer = nullptr;
            HRESULT result = sample->ConvertToContiguousBuffer(&buffer);
            if (FAILED(result)) {
                error = hresultMessage("Could not read the decoded frame", result);
                return false;
            }
            BYTE* first = nullptr;
            LONG pitch = 0;
            IMF2DBuffer* buffer2d = nullptr;
            bool locked2d = SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&buffer2d)))
                && SUCCEEDED(buffer2d->Lock2D(&first, &pitch));
            bool locked = false;
            if (!locked2d) {
                BYTE* bytes = nullptr;
                DWORD maxLength = 0, length = 0;
                locked = SUCCEEDED(buffer->Lock(&bytes, &maxLength, &length));
                if (locked) {
                    const LONG rowBytes = outputStride < 0 ? -outputStride : outputStride;
                    if (DWORD(int64_t(rowBytes) * height) > length || rowBytes < width * 4) {
                        buffer->Unlock();
                        locked = false;
                    } else {
                        pitch = outputStride;
                        first = outputStride < 0 ? bytes + int64_t(rowBytes) * (height - 1) : bytes;
                    }
                }
            }
            if (locked2d || locked) {
                for (int y = 0; y < height; ++y) {
                    const BYTE* from = first + int64_t(y) * pitch;
                    uint8_t* to = rgba + int64_t(y) * stride;
                    for (int x = 0; x < width; ++x) {
                        to[x * 4 + 0] = from[x * 4 + 2];
                        to[x * 4 + 1] = from[x * 4 + 1];
                        to[x * 4 + 2] = from[x * 4 + 0];
                        to[x * 4 + 3] = 255;
                    }
                }
            }
            if (locked2d) { buffer2d->Unlock2D(); }
            if (locked) { buffer->Unlock(); }
            if (buffer2d) { buffer2d->Release(); }
            buffer->Release();
            if (!locked2d && !locked) { error = "Could not lock the decoded frame"; return false; }
            return true;
        }

        void releaseSamples() {
            if (held) { held->Release(); held = nullptr; }
            if (pending) { pending->Release(); pending = nullptr; }
            heldTime = heldDuration = pendingTime = pendingDuration = 0;
        }

        void close() {
            releaseSamples();
            if (reader) { reader->Release(); reader = nullptr; }
            outputWidth = outputHeight = 0;
            outputStride = 0;
            if (ownsMediaFoundation) { MFShutdown(); ownsMediaFoundation = false; }
            if (ownsCom) { CoUninitialize(); ownsCom = false; }
        }

        IMFSourceReader* reader = nullptr;
        IMFSample* held = nullptr;      // the last frame delivered
        int64_t heldTime = 0;
        int64_t heldDuration = 0;
        IMFSample* pending = nullptr;   // read past the answer; next() delivers it
        int64_t pendingTime = 0;
        int64_t pendingDuration = 0;
        int outputWidth = 0;
        int outputHeight = 0;
        LONG outputStride = 0;
        bool ownsCom = false;
        bool ownsMediaFoundation = false;
        VideoFileInfo details;
    };
}
