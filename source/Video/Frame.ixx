module;

#include <cstddef>
#include <cstdint>

export module Rev.Video.Frame;

import Rev.Core.PixelFormat;

export namespace Rev::Video {

    // What every frame of one stream has in common. A different description is a different stream.
    struct Description {
        size_t width = 0;
        size_t height = 0;
        size_t pitch = 0;                                   // bytes per row
        Core::PixelFormat format = Core::PixelFormat::Null;

        // Bytes per pixel: R8 is one, every other format is four.
        size_t channels() const { return format == Core::PixelFormat::R8 ? 1 : 4; }

        // Bytes of one whole frame.
        size_t bytes() const { return pitch * height; }

        bool operator==(const Description& other) const {
            return width == other.width && height == other.height
                && pitch == other.pitch && format == other.format;
        }
    };

    // One picture of a stream. Its pixels are a buffer of the stream's pool.
    struct Frame {

        // Steady-clock milliseconds; 0 when unknown.
        struct Stamps {
            double capturedAtMs = 0;    // the device took it
            double receivedAtMs = 0;    // the supplier's callback ran
            double publishedAtMs = 0;   // the stream made it the latest
        };

        Description description;
        uint64_t revision = 0;              // the stream's count at publish; 0 until published
        Stamps stamps;
        unsigned char* pixels = nullptr;    // description.bytes() long, owned by the stream's pool
    };
}
