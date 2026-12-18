module;

#include <cstddef>
#include <deque>

export module Rev.Core.Demand;

export namespace Rev::Core {

    // How many of something are in use lately, and so how many to keep.
    // Method: sliding-window maximum (monotonic deque, O(1) amortised per record) plus headroom.
    //
    // Recipe:   demand.record(nowMs, inUse); ... size_t wanted = demand.keep(nowMs);
    // Not thread-safe; the owner records and asks under its own lock.
    struct Demand {

        // Chosen by the owner.
        struct Options {
            double windowMs = 2000;     // spans several typical holds, so a brief dip does not count as less need
            size_t headroom = 2;        // kept beyond the window's peak, so the next rise does not allocate
        };

        // One record: `inUse` at `atMs`.
        struct Sample {
            double atMs = 0;
            size_t inUse = 0;
        };

        static Demand Of(Options options) {
            Demand demand;
            demand.options = options;
            return demand;
        }

        // `inUse` was the count at `nowMs`. Times must not go backwards.
        void record(double nowMs, size_t inUse) {
            while (!peaks.empty() && peaks.back().inUse <= inUse) {
                peaks.pop_back();
            }
            peaks.push_back(Sample{ .atMs = nowMs, .inUse = inUse });
            forgetBefore(nowMs - options.windowMs);
        }

        // The most in use at any record within the window ending at `nowMs`; 0 when none.
        size_t peak(double nowMs) {
            forgetBefore(nowMs - options.windowMs);
            if (peaks.empty()) { return 0; }
            return peaks.front().inUse;
        }

        // How many to keep: the window's peak plus headroom.
        size_t keep(double nowMs) {
            return peak(nowMs) + options.headroom;
        }

        Options options;
        std::deque<Sample> peaks;   // records within the window, inUse strictly falling front to back

        // Helpers

        // Drops records older than `oldestMs`, keeping the newest so a held level is not forgotten.
        void forgetBefore(double oldestMs) {
            while (peaks.size() > 1 && peaks.front().atMs < oldestMs) {
                peaks.pop_front();
            }
        }
    };
}
