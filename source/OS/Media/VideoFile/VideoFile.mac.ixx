module;

#include <cstdint>
#include <string>

export module Rev.Media.NativeVideoFile;

import Rev.Media.VideoFile.Types;

export namespace Rev::Media {
    struct NativeVideoFile {
        NativeVideoFile() = default;
        NativeVideoFile(const NativeVideoFile&) = delete;
        NativeVideoFile& operator=(const NativeVideoFile&) = delete;
        bool open(const std::wstring&, std::string& error) {
            error = "Video file decoding is not implemented for macOS";
            return false;
        }
        const VideoFileInfo& info() const { return details; }
        bool decode(int64_t, uint8_t*, int, int, int, VideoFrame&, std::string& error) {
            error = "Video file decoding is not implemented for macOS";
            return false;
        }
        bool next(uint8_t*, int, int, int, VideoFrame&, std::string& error) {
            error = "Video file decoding is not implemented for macOS";
            return false;
        }
        VideoFileInfo details;
    };
}
