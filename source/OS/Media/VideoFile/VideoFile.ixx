module;

#include <cstdint>
#include <memory>
#include <string>

export module Rev.Media.VideoFile;

export import Rev.Media.VideoFile.Types;
import Rev.Media.NativeVideoFile;

export namespace Rev::Media {

    // Decodes frames of a video file into a caller-owned RGBA buffer, at the
    // caller's size. Synchronous; one thread at a time; destroy it on the
    // thread that opened it (it balances that thread's COM initialisation).
    // See VideoFile.About.md.
    class VideoFile {
    public:
        // nullptr, with `error` set, when the file cannot be opened or has no video stream.
        static std::unique_ptr<VideoFile> open(const std::wstring& path, std::string& error) {
            std::unique_ptr<VideoFile> file(new VideoFile());
            if (!file->native->open(path, error)) { return nullptr; }
            return file;
        }

        VideoFile(const VideoFile&) = delete;
        VideoFile& operator=(const VideoFile&) = delete;
        VideoFile(VideoFile&&) = default;
        VideoFile& operator=(VideoFile&&) = default;

        const VideoFileInfo& info() const { return native->info(); }

        // The frame whose [pts, pts + duration) contains `time`, scaled to
        // width x height, written as RGBA rows `stride` bytes apart.
        bool decode(int64_t time, uint8_t* rgba, int width, int height, int stride,
                    VideoFrame& out, std::string& error) {
            return native->decode(time, rgba, width, height, stride, out, error);
        }

        // The frame after the last one delivered (playback path; no seek).
        // At stream end: false, with out.time = the last delivered PTS.
        bool next(uint8_t* rgba, int width, int height, int stride,
                  VideoFrame& out, std::string& error) {
            return native->next(rgba, width, height, stride, out, error);
        }

    private:
        VideoFile() : native(std::make_unique<NativeVideoFile>()) {}
        std::unique_ptr<NativeVideoFile> native;
    };
}
