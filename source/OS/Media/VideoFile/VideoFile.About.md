# Rev.Media.VideoFile

Decodes frames of a video file into a caller-owned RGBA buffer, at the caller's size.
Windows: Media Foundation Source Reader (synchronous), built-in decoders only. Linux/macOS: stubs that report "not implemented".

Files: `VideoFile.ixx` (portable class), `VideoFile.Types.ixx` (value types), `VideoFile.win.ixx` / `.lnx.ixx` / `.mac.ixx` (module `Rev.Media.NativeVideoFile`, Camera's split), `Tests/VideoFile.Tests.cpp`.

## Use
```cpp
std::string error;
auto file = Rev::Media::VideoFile::open(L"clip.mp4", error);   // nullptr + error on failure
Rev::Media::VideoFrame frame;
file->decode(t, rgba, w, h, w * 4, frame, error);  // the frame whose [pts, pts+duration) holds t
file->next(rgba, w, h, w * 4, frame, error);       // the following frame, no seek
```

## Rules
- **Time** is 100 ns ticks (MF's unit), as integers. Rev never converts a frame index to a time; build a PTS table with `next()` if you need one.
- **What you get is what was delivered:** `frame.time`/`duration` are the sample's reported PTS and duration. `exact` is true only when that interval is known and contains the requested time.
- **Seek:** backward (or first) requests seek to the keyframe at or before `t` and read forward. Forward requests read on without seeking (bounded by one keyframe interval of extra decoding). A request inside the last delivered frame re-converts it without decoding.
- **Output:** `width x height` is the decoder's output size (MF's video processor scales). Changing it costs one `SetCurrentMediaType` and the next `decode` seeks. Rows are RGBA, alpha 255, `stride` bytes apart. Rev allocates nothing per frame.
- **Threads:** one thread at a time; open, use and destroy on the same thread (COM is initialised per calling thread in `open` and balanced in the destructor). MFStartup/MFShutdown are per object, as in Camera (MF reference-counts them).
- **Refusals:** empty size, null buffer, stride < width*4, negative time, unopenable or corrupt file, no video stream. Stream end: `false`, `error == "End of stream"`, `frame.time` = last delivered PTS.
