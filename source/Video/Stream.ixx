module;

#include <dbg.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

export module Rev.Video.Stream;

export import Rev.Video.Frame;
import Rev.Video.Textures;
import Rev.Graphics.Texture;
import Rev.Core.Demand;

export namespace Rev::Video {

    // The frames of one source with one description: the pool they live in, the newest of them,
    // and (when asked for) the textures they are shown through, one ring per graphics context.
    //
    // Recipe, supplier side (any thread):   frame = acquire(); fill frame->pixels; publish(frame); ... retire();
    // Recipe, display side (render thread): attach(ctx); texture = current(ctx); ... detach(ctx);
    struct Stream : std::enable_shared_from_this<Stream> {

        // Chosen by whoever makes the stream.
        struct Options {
            bool texturesNeeded = false;    // displays will attach (frames then need tight rows)
            size_t texturesInFlight = 2;    // ring length of each context's Textures (1 or more)
        };

        // Times of the newest frame, in milliseconds; read, never told.
        struct Timing {
            double captureToPublishMs = 0;  // publishedAt - capturedAt of the newest published frame
            double captureToUploadMs = 0;   // upload time - capturedAt of the newest uploaded frame
            double intervalMs = 0;          // capturedAt of the newest frame - capturedAt of the one before
        };

        // Frames counted since the stream was made.
        struct Counts {
            uint64_t published = 0;         // frames published
            uint64_t uploaded = 0;          // uploads, summed over every context
            uint64_t neverShown = 0;        // published, then superseded before any context uploaded them
        };

        // A stream of `source`'s frames, all described by `description`. `source` is identity only.
        static std::shared_ptr<Stream> Of(void* source, Description description, Options options) {
            std::shared_ptr<Stream> stream = std::make_shared<Stream>();
            stream->source = source;
            stream->description = description;
            stream->options = options;

            char key[160];
            std::snprintf(key, sizeof(key), "%p/%zux%zu/pitch%zu/format%u", source,
                description.width, description.height, description.pitch, unsigned(description.format));
            stream->key = key;

            dbg("Stream new key=%s", stream->key.c_str());
            return stream;
        }

        // Set by Of, then only read (any thread).
        void* source = nullptr;
        Description description;
        Options options;
        std::string key;                                // source/size/pitch/format, for the log

        // ---- Supplier side ----

        // A frame with a free buffer of the pool; else a trimmed slot gets a new buffer;
        // else the pool grows by one.
        // Dropping the last reference returns the frame to the pool and releases the stream.
        std::shared_ptr<Frame> acquire() {
            Frame* frame = nullptr;
            size_t probeBuffers = 0;    // PROBE (temporary, 2026-11-26): remove after the frame-hold diagnosis
            size_t probeFree = 0;       // PROBE (temporary, 2026-11-26): remove after the frame-hold diagnosis
            size_t emptiedSlot = SIZE_MAX;
            {
                std::scoped_lock lock(mutex);
                probeBuffers = buffers.size();
                probeFree = free.size();
                if (!free.empty()) {
                    frame = free.back();
                    free.pop_back();
                } else if (!emptied.empty()) {
                    emptiedSlot = emptied.back();
                    emptied.pop_back();
                }
            }

            if (!frame && emptiedSlot != SIZE_MAX) {
                std::vector<unsigned char> buffer(description.bytes());
                std::scoped_lock lock(mutex);
                buffers[emptiedSlot] = std::move(buffer);
                frames[emptiedSlot].pixels = buffers[emptiedSlot].data();
                frame = &frames[emptiedSlot];
            }

            if (!frame) {
                std::vector<unsigned char> buffer(description.bytes());
                size_t count = 0;
                {
                    std::scoped_lock lock(mutex);
                    buffers.push_back(std::move(buffer));
                    frames.push_back(Frame{ .description = description, .pixels = buffers.back().data() });
                    frame = &frames.back();
                    count = buffers.size();
                }
                dbg("Stream grow key=%s buffers=%zu", key.c_str(), count);
            }

            recordAndTrim();

            frame->revision = 0;
            frame->stamps = {};

            std::shared_ptr<Stream> self = shared_from_this();
            return std::shared_ptr<Frame>(frame, [self](Frame* returned) {
                std::scoped_lock lock(self->mutex);
                self->free.push_back(returned);
            });
        }

        // The frame becomes the latest: it takes the next revision and its publish stamp.
        // Once a minute, when the counts moved since the last line, logs them.
        void publish(std::shared_ptr<Frame> frame) {
            double nowMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            frame->stamps.publishedAtMs = nowMs;

            Counts logged;
            bool logNow = false;
            std::shared_ptr<const Frame> superseded;    // released after the lock: its return takes the lock
            {
                std::scoped_lock lock(mutex);
                frame->revision = ++revision;

                if (frame->stamps.capturedAtMs > 0) {
                    timing.captureToPublishMs = nowMs - frame->stamps.capturedAtMs;
                    if (newest && newest->stamps.capturedAtMs > 0) {
                        timing.intervalMs = frame->stamps.capturedAtMs - newest->stamps.capturedAtMs;
                    }
                }
                superseded = std::move(newest);
                newest = std::move(frame);
                ++counts.published;

                if (reportedAtMs == 0) { reportedAtMs = nowMs; }
                bool aMinutePassed = nowMs - reportedAtMs >= 60000.0;
                bool countsMoved = counts.published != reported.published
                    || counts.uploaded != reported.uploaded
                    || counts.neverShown != reported.neverShown;
                if (aMinutePassed && countsMoved) {
                    reportedAtMs = nowMs;
                    reported = counts;
                    logged = counts;
                    logNow = true;
                }
            }

            if (logNow) {
                dbg("Stream key=%s published=%llu uploaded=%llu neverShown=%llu", key.c_str(),
                    (unsigned long long)logged.published, (unsigned long long)logged.uploaded,
                    (unsigned long long)logged.neverShown);
            }

            recordAndTrim();
        }

        // Records how many frames are held now, then frees the free buffers beyond demand.keep().
        // A freed buffer's slot stays, empty, for acquire to fill again; held buffers never move.
        // Logs only when something was freed.
        void recordAndTrim() {
            double nowMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            std::vector<std::vector<unsigned char>> released;   // destroyed after the lock
            size_t buffersNow = 0;
            size_t keptNow = 0;
            {
                std::scoped_lock lock(mutex);
                size_t held = buffers.size() - free.size() - emptied.size();
                demand.record(nowMs, held);
                size_t keep = demand.keep(nowMs);
                while (!free.empty() && held + free.size() > keep) {
                    Frame* frame = free.back();
                    free.pop_back();
                    size_t slot = 0;
                    while (&frames[slot] != frame) { ++slot; }
                    released.push_back(std::move(buffers[slot]));
                    buffers[slot] = std::vector<unsigned char>();
                    frames[slot].pixels = nullptr;
                    emptied.push_back(slot);
                }
                buffersNow = buffers.size() - emptied.size();
                keptNow = keep;
            }
            if (!released.empty()) {
                dbg("Stream trim key=%s buffers=%zu kept=%zu freed=%zu", key.c_str(),
                    buffersNow, keptNow, released.size());
            }
        }

        // The supplier is done with this stream: drops the newest frame, whose return to the pool
        // holds the stream alive. The stream then lives only as long as others hold its frames.
        // The caller must hold the stream (a shared_ptr) across the call.
        void retire() {
            std::shared_ptr<const Frame> dropped;       // released after the lock: its return takes the lock
            {
                std::scoped_lock lock(mutex);
                dropped = std::move(newest);
                newest = nullptr;
            }
        }

        // ---- Reader side (any thread) ----

        // The newest published frame; nullptr before the first.
        std::shared_ptr<const Frame> latest() const {
            std::scoped_lock lock(mutex);
            return newest;
        }

        Timing timingNow() const {
            std::scoped_lock lock(mutex);
            return timing;
        }

        Counts countsNow() const {
            std::scoped_lock lock(mutex);
            return counts;
        }

        // ---- Display side (the render thread of `context`) ----

        // One more display in `context`; the first makes that context's Textures.
        void attach(void* context) {
            Textures* textures = texturesIn(context);
            if (!textures) {
                textures = Textures::In(context, options.texturesInFlight);
                std::scoped_lock lock(mutex);
                contexts.push_back(textures);
            }
            ++textures->displays;
        }

        // One display fewer in `context`; the last destroys that context's textures.
        void detach(void* context) {
            Textures* textures = texturesIn(context);
            if (!textures) { return; }
            if (textures->displays > 0) { --textures->displays; }
            if (textures->displays > 0) { return; }

            textures->destroy();
            {
                std::scoped_lock lock(mutex);
                std::erase(contexts, textures);
            }
            delete textures;
        }

        // The texture showing the newest frame in `context`. Uploads only when the newest frame
        // is not the one already shown there; a redraw or a second display only binds.
        Graphics::Texture* current(void* context) {
            Textures* textures = texturesIn(context);
            if (!textures) { return nullptr; }

            std::shared_ptr<const Frame> frame = latest();
            if (!frame || !textures->show(*frame)) { return textures->current(); }

            double nowMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            {
                std::scoped_lock lock(mutex);
                ++counts.uploaded;
                if (frame->revision > shownRevision) {
                    counts.neverShown += frame->revision - shownRevision - 1;
                    shownRevision = frame->revision;
                }
                if (frame->stamps.capturedAtMs > 0) {
                    timing.captureToUploadMs = nowMs - frame->stamps.capturedAtMs;
                }
            }
            return textures->current();
        }

        // Snapshot of the context's 2-slot texture ring after uploading any new frame,
        // so displays can bind both slots once and flip activeSlot via UBO without
        // re-recording the command buffer.
        struct RingView {
            Graphics::Texture* slot0 = nullptr;
            Graphics::Texture* slot1 = nullptr;
            uint32_t active = 0u;
        };

        RingView currentRing(void* context) {
            current(context);
            Textures* textures = texturesIn(context);
            if (!textures || textures->ring.empty()) { return {}; }
            RingView view;
            view.slot0 = textures->ring[0];
            view.slot1 = (textures->ring.size() > 1) ? textures->ring[1] : nullptr;
            view.active = static_cast<uint32_t>(textures->shown % 2);
            return view;
        }

        // The Textures of `context`, or nullptr when no display there is attached.
        Textures* texturesIn(void* context) {
            std::scoped_lock lock(mutex);
            for (Textures* textures : contexts) {
                if (textures->context == context) { return textures; }
            }
            return nullptr;
        }

        // PROBE (temporary, 2026-11-26): remove after the frame-hold diagnosis.
        // Supplier thread: once per second, when the counts changed, logs buffers / free / held
        // as they stood before this acquire.
        double probeAtMs = 0;
        size_t probeLastBuffers = 0;
        size_t probeLastFree = 0;
        void probeEachSecond(size_t buffersNow, size_t freeNow) {
            double nowMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            if (nowMs - probeAtMs < 1000.0) { return; }
            if (buffersNow == probeLastBuffers && freeNow == probeLastFree) { return; }
            probeAtMs = nowMs;
            probeLastBuffers = buffersNow;
            probeLastFree = freeNow;
            dbg("[PROBE Stream] buffers=%zu free=%zu held=%zu", buffersNow, freeNow, buffersNow - freeNow);
        }

        // ---- State behind `mutex` (any thread takes it, briefly; never across an upload) ----
        mutable std::mutex mutex;
        std::deque<std::vector<unsigned char>> buffers;   // the pool's pixels; a deque never moves them
        std::deque<Frame> frames;                         // one per buffer, pointing at it
        std::vector<Frame*> free;                         // frames no reference holds, buffer allocated
        std::vector<size_t> emptied;                      // slots whose buffer was trimmed away
        Core::Demand demand;                              // held frames lately, and so how many to keep
        std::shared_ptr<const Frame> newest;              // the latest published frame
        uint64_t revision = 0;                            // revisions handed out so far
        uint64_t shownRevision = 0;                       // the newest revision any context uploaded
        Timing timing;
        Counts counts;
        Counts reported;                                  // the counts of the last per-minute line
        double reportedAtMs = 0;                          // when that line was logged (or the first publish)
        std::vector<Textures*> contexts;                  // one per graphics context with displays; each
                                                          // Textures' own members belong to its render thread
    };
}
