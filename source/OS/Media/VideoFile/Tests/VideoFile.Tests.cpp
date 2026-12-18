// Headless checks for Rev::Media::VideoFile (Evidence/19). Prints PASS/FAIL
// per check; exit code = number of failures. Fixtures are passed on the
// command line and skipped when absent:
//   VideoFileTests.exe <video.mp4> [<audio-only file>]
// A corrupt file is written to the temp folder by the test itself.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

import Rev.Media.VideoFile;

namespace {
    using Rev::Media::VideoFile;
    using Rev::Media::VideoFrame;

    int failures = 0;

    void check(bool ok, const char* name, const std::string& detail = {}) {
        std::printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", name, detail.empty() ? "" : ": ", detail.c_str());
        if (!ok) { ++failures; }
    }

    void videoChecks(const std::filesystem::path& path) {
        std::string error;
        auto file = VideoFile::open(path.wstring(), error);
        check(file != nullptr, "open video fixture", error);
        if (!file) { return; }
        const auto& info = file->info();
        check(info.width > 0 && info.height > 0, "info reports a size",
              std::to_string(info.width) + "x" + std::to_string(info.height) + " " + info.codec);
        std::printf("      duration %lld, rate %lld/%lld, variable %d, rotation %d\n",
                    (long long)info.duration, (long long)info.nominalRate.num,
                    (long long)info.nominalRate.den, int(info.variableRate), info.rotation);

        // Display size: a quarter of the coded size, at least 1.
        const int w = info.width / 4 > 0 ? info.width / 4 : 1;
        const int h = info.height / 4 > 0 ? info.height / 4 : 1;
        const int stride = w * 4;
        std::vector<uint8_t> a(size_t(stride) * h), b(size_t(stride) * h);

        // The PTS table, by next() across the whole file.
        std::vector<VideoFrame> frames;
        VideoFrame frame;
        while (file->next(a.data(), w, h, stride, frame, error)) { frames.push_back(frame); }
        check(error == "End of stream", "next() ends at stream end", error);
        check(!frames.empty(), "next() delivered frames", std::to_string(frames.size()));
        bool increasing = true;
        for (size_t i = 1; i < frames.size(); ++i) { increasing &= frames[i].time > frames[i - 1].time; }
        check(increasing, "PTS strictly increasing");
        if (frames.empty()) { return; }
        check(frame.time == frames.back().time, "end reports the last PTS");

        // decode() at each frame's own PTS lands on that frame: first, middle, last.
        for (size_t i : { size_t(0), frames.size() / 2, frames.size() - 1 }) {
            bool ok = file->decode(frames[i].time, a.data(), w, h, stride, frame, error);
            check(ok && frame.time == frames[i].time, "decode at a PTS returns that frame",
                  std::to_string(i) + " " + error);
        }

        // Backward seek reproduces a forward decode exactly.
        const size_t mid = frames.size() / 2;
        file->decode(frames[mid].time, a.data(), w, h, stride, frame, error);
        file->decode(frames.back().time, b.data(), w, h, stride, frame, error);
        bool ok = file->decode(frames[mid].time, b.data(), w, h, stride, frame, error);
        check(ok && frame.time == frames[mid].time && a == b, "backward seek matches forward decode", error);

        // Sequential decode equals next().
        if (frames.size() > 1) {
            ok = file->decode(frames[1].time, b.data(), w, h, stride, frame, error);
            check(ok && frame.time == frames[1].time, "forward decode without seek", error);
        }

        // Contradictions.
        check(!file->decode(0, a.data(), 0, h, stride, frame, error), "zero width refused", error);
        check(!file->decode(0, a.data(), w, h, w * 4 - 1, frame, error), "short stride refused", error);
        check(!file->decode(-1, a.data(), w, h, stride, frame, error), "negative time refused", error);
        const int64_t beyond = frames.back().time + (frames.back().duration > 0 ? frames.back().duration : 1);
        ok = file->decode(beyond, a.data(), w, h, stride, frame, error);
        check(!ok || frame.time == frames.back().time, "time past the end",
              ok ? "returned the last frame, exact=" + std::to_string(frame.exact) : error);
        std::vector<uint8_t> odd(size_t(33) * 4 * 17);
        ok = file->decode(frames[0].time, odd.data(), 33, 17, 33 * 4, frame, error);
        check(ok || !error.empty(), "odd size decodes or says why", ok ? "decoded" : error);
        ok = file->decode(frames[0].time, a.data(), w, h, stride, frame, error);
        check(ok && frame.time == frames[0].time, "size change back recovers", error);
    }

    void refusalChecks(const std::filesystem::path& audio) {
        std::string error;
        if (std::filesystem::exists(audio)) {
            auto file = VideoFile::open(audio.wstring(), error);
            check(!file && !error.empty(), "audio-only file refused", error);
        }
        else { std::printf("SKIP  audio-only fixture absent\n"); }

        const auto corrupt = std::filesystem::temp_directory_path() / "Rev.VideoFile.corrupt.mp4";
        { std::ofstream(corrupt, std::ios::binary) << "this is not a video file"; }
        auto file = VideoFile::open(corrupt.wstring(), error);
        check(!file && !error.empty(), "corrupt file refused", error);
        std::filesystem::remove(corrupt);

        file = VideoFile::open(L"Z:/does/not/exist.mp4", error);
        check(!file && !error.empty(), "missing file refused", error);
    }
}

int main(int argc, char** argv) {
    const std::filesystem::path video = argc > 1 ? argv[1] : "";
    const std::filesystem::path audio = argc > 2 ? argv[2] : "";
    if (!video.empty() && std::filesystem::exists(video)) { videoChecks(video); }
    else { std::printf("SKIP  video fixture absent\n"); }
    refusalChecks(audio);
    std::printf("%d failure(s)\n", failures);
    return failures;
}
