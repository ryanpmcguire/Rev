# Rev.InputHistory

Each `Window` keeps a ring of about the last second of its input (`InputHistory.ixx`), and every dispatched `Event` points at it (`event.inputHistory`).

## What is recorded

`Window::recordInput` appends one `InputRecord` per input, **before** dispatch, so a handler already sees its own input as the newest record:

| Kind | Source | Fields |
|---|---|---|
| `Move` | WM_MOUSEMOVE, plus every point the OS folded into it (Windows: `GetMouseMovePointsEx`, deduplicated against the last delivered point) | `x, y` |
| `ButtonDown` / `ButtonUp` | mouse buttons | `code` = `NativeWindow::MouseButton`, `x, y` |
| `KeyDown` / `KeyUp` | keyboard | `code` = `NativeWindow::Key`, `x, y` = pointer at the time |
| `Wheel` | wheel / trackpad | `wheelX, wheelY`, `x, y` |

Every record has `seq` (1, 2, 3, ... per window), `inputUs` (same clock as `Event::inputUs`) and `modifiers` (`Ctrl | Shift | Alt` held before the input applies). Positions are window-local logical px, like `event.mouse.pos`.

## Timestamps

`inputUs` = QPC now minus the input's age on the tick clock (`GetTickCount - GetMessageTime`, or `- MOUSEMOVEPOINT::time` for recovered points). Monotonic and microsecond-valued, but only as accurate as the tick step (1 to 15.6 ms). Recovered points carry the OS's own ms time, so their spacing is real even when several share a millisecond.

## Reading it (RevisionFlag idiom)

Readers keep their own cursor; reading never changes the history.

```cpp
uint64_t cursor = event.inputHistory->newest();          // at stroke start
...
cursor = event.inputHistory->since(cursor, [&](const Rev::InputRecord& r) {
    if (r.kind == Rev::InputRecord::Kind::Move) { /* feed (r.x, r.y, r.inputUs) */ }
});
```

`since` visits records oldest first and returns the next cursor. If the cursor fell out of the ring, it starts at `oldest()` (a gap is visible as `first.seq != cursor + 1`). `sinceUs(us, f)` does the same by time.

## Capacity

`InputHistory::Capacity = 2048`: 1000 pointer reports/s (1 ms point clock, 1000 Hz mice) x 1 s, plus headroom for keys/buttons/wheel, rounded to a power of two. Allocated once; `record` never allocates. A faster device just shortens the window held.

## Live key state

`NativeWindow::isKeyDown(Key)` (Windows) answers "is it physically down now", regardless of focus (`GetAsyncKeyState`). `event.keyboard` remains the per-window bookkeeping.

## Fail-soft

If `GetMouseMovePointsEx` fails, no points are recovered and each WM_MOUSEMOVE yields one `Move`, exactly as before. Event dispatch is unchanged either way; mac/linux record one point per message.
