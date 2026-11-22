#pragma once

#include <cstddef>
#include <cstdint>

// MouseMove only (Windows): positions the OS folded into this message, oldest
// first, all older than the event's own (c, d). Screen px, like c/d.
struct WinMovePoint { int64_t x, y; uint64_t inputUs; };
struct WinMovePoints { const WinMovePoint* points = nullptr; size_t count = 0; };

struct WinEvent {

    enum Type {
        Null,
        Create, Destroy, Close,
        Focus, Defocus,
        Move, Resize, Maximize, Minimize, Restore,
        Scale, Clear, Paint,
        MouseButton, MouseMove, MouseWheel, CaptureLost,
        FileDrop,
        Keyboard, Character,
        ContextMenu,      // a = 1 keyboard form; c, d = screen px
        HeldCaptureLost   // capture taken from a holdCapture window
    };

    Type type;
    uint64_t a, b;
    int64_t c, d;

    bool rejected = false;
    void* subject = nullptr;
    const void* data = nullptr; // FileDrop: const std::vector<std::wstring>* paths
                                // MouseMove: const WinMovePoints* (null = none)

    // Input events (mouse move/button/wheel, keyboard): when the OS generated
    // the input, in microseconds on a monotonic clock (Windows: QPC). 0 = unknown
    // (other events, or a platform that does not stamp yet).
    uint64_t inputUs = 0;

    void reject() {
        this->rejected = true;
    }
};