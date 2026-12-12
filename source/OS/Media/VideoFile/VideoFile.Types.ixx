module;

#include <cstdint>
#include <string>

export module Rev.Media.VideoFile.Types;

export namespace Rev::Media {

    // A ratio exactly as the container reports it. {0, 0} means "not reported".
    struct Rational {
        int64_t num = 0;
        int64_t den = 0;
    };

    // What the file reports about its first video stream. Times are in
    // 100 ns ticks (Media Foundation's own unit); nothing is converted to a
    // float rate.
    struct VideoFileInfo {
        int64_t duration = 0;       // MF_PD_DURATION; 0 when not reported
        Rational nominalRate;       // MF_MT_FRAME_RATE; {0, 0} when not reported
        bool variableRate = false;  // true when the container reports no rate
        int width = 0;              // the coded display size (MF_MT_FRAME_SIZE)
        int height = 0;
        Rational pixelAspect;       // MF_MT_PIXEL_ASPECT_RATIO; {0, 0} when not reported
        int rotation = 0;           // MF_MT_VIDEO_ROTATION, degrees clockwise
        std::string codec;          // the native subtype's FourCC, e.g. "H264"
    };

    // The frame actually delivered, as the system reports it.
    struct VideoFrame {
        int64_t time = 0;           // its presentation time (PTS)
        int64_t duration = 0;       // its reported duration; 0 when none was reported
        // True when [time, time + duration) is known and contains the requested
        // time. False when the duration was not reported (the next PTS bounded
        // it) or the request lies before the first frame. Always false for next().
        bool exact = false;
    };
}
