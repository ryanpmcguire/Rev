module;

#include <cstdint>
#include <cstddef>
#include <vector>

export module Rev.InputHistory;

export namespace Rev {

    // One input the OS reported to a window: what happened, where, when, and
    // which modifiers were held. Positions are window-local logical px (the
    // same space as Event::mouse.pos at the time it was recorded).
    struct InputRecord {

        enum class Kind : uint8_t {
            Move,                   // pointer position (every point the OS kept)
            ButtonDown, ButtonUp,   // code = NativeWindow::MouseButton
            KeyDown, KeyUp,         // code = NativeWindow::Key
            Wheel                   // wheelX / wheelY = the OS's wheel deltas
        };

        enum Modifier : uint8_t {
            Ctrl = 1, Shift = 2, Alt = 4
        };

        uint64_t seq = 0;       // 1, 2, 3, ... per window; never reused
        uint64_t inputUs = 0;   // OS input time, same clock as Event::inputUs
        Kind kind = Kind::Move;
        uint8_t modifiers = 0;  // Modifier bits held when the input arrived
        int32_t code = 0;
        float x = 0, y = 0;
        float wheelX = 0, wheelY = 0;

        bool has(Modifier m) const { return (modifiers & m) != 0; }
    };

    // A ring of roughly the last second of a window's input, oldest first.
    // Window records into it before dispatching each input, so a handler sees
    // its own event as the newest record. Readers keep their own cursor (the
    // last seq they consumed) — the RevisionFlag idiom: reading never mutates
    // the history, so any number of readers can share it.
    struct InputHistory {

        // Capacity: one second at the highest rate we record.
        //   - pointer: 1000 reports/s. GetMouseMovePointsEx stamps points on a
        //     1 ms clock and keeps the mouse's own reports; 1000 Hz mice are the
        //     common high end, so ~1000 Move records/s.
        //   - keys, buttons, wheel: human rate, tens per second; bounded by the
        //     same headroom.
        //   1000 + headroom, rounded up to a power of two = 2048 (~80 KB).
        // A faster device (e.g. 8 kHz polling) simply shortens the window held;
        // nothing breaks. Allocated once at construction; record() never allocates.
        static constexpr size_t Capacity = 2048;

        InputHistory() { ring.resize(Capacity); }

        void record(InputRecord r) {
            r.seq = ++last;
            ring[static_cast<size_t>(r.seq % Capacity)] = r;
        }

        // Seq of the newest record (0 = nothing recorded yet). A reader that
        // starts a stroke at an event stores newest() as its cursor.
        uint64_t newest() const { return last; }

        // Seq of the oldest record still held (0 = empty).
        uint64_t oldest() const {
            if (last == 0) { return 0; }
            return last >= Capacity ? last - Capacity + 1 : 1;
        }

        // Visits every record with seq > afterSeq, oldest first, and returns the
        // seq of the newest one visited (afterSeq if none) — the reader's next
        // cursor. If afterSeq has already been overwritten, the visit starts at
        // oldest(); the reader can see the gap as first.seq != afterSeq + 1.
        template<class F>
        uint64_t since(uint64_t afterSeq, F&& visit) const {

            uint64_t from = afterSeq + 1;
            if (from < oldest()) { from = oldest(); }

            for (uint64_t s = from; s != 0 && s <= last; ++s) {
                visit(ring[static_cast<size_t>(s % Capacity)]);
            }

            return last > afterSeq ? last : afterSeq;
        }

        // As above, by time: every record with inputUs > afterUs, oldest first.
        template<class F>
        uint64_t sinceUs(uint64_t afterUs, F&& visit) const {

            uint64_t s = oldest();
            if (s == 0) { return 0; }

            while (s <= last && ring[static_cast<size_t>(s % Capacity)].inputUs <= afterUs) { ++s; }

            return since(s - 1, visit);
        }

    private:

        std::vector<InputRecord> ring;
        uint64_t last = 0;
    };
}
