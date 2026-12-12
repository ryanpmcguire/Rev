module;

#include <vector>
#include <algorithm>
#include <cstdint>
#include <windows.h>
#include <timeapi.h>

#pragma comment(lib, "winmm.lib")

export module Rev.Application;

import Rev.Window;
import Rev.Core.MainDispatch;
import Rev.Core.Process;
import Rev.Core.Promise;

export namespace Rev {

    struct Application {

        std::vector<void*> windows;

        // true: a capped window whose frame has waited a full frame interval
        // is painted between input messages (Evidence 13). false: today's
        // behaviour, WM_PAINT only when the queue is empty.
        bool paintOverdueFrames = true;

        Application() { Rev::Core::PromiseManager::instance().attachMainThread(); }

        ~Application() {}

        void pumpProcess() {
            Rev::Core::Process::instance().tick();
        }

        // Run every due tick. Style transitions can queue several WM_PAINT
        // messages per loop iteration; ticking only once after the batch stalls
        // Process-driven animation until the transition chain ends.
        void pumpProcessDue() {

            auto& process = Rev::Core::Process::instance();

            while (process.hasScheduledTicks() && process.msUntilNextTick() == 0) {
                pumpProcess();
            }
        }

        void run() {

            // 1 ms timer resolution while the loop runs: without it the
            // MsgWaitForMultipleObjects timeout rounds to ~15.6 ms, so a
            // 16.7 ms frame lands on 15.6 or 31.2 ms (jittery 32-64 Hz).
            // application-owner sign-off, 2026-11-04.
            struct TimerResolution {
                TimerResolution() { timeBeginPeriod(1); }
                ~TimerResolution() { timeEndPeriod(1); }
            } timerResolution;

            // Frame pacing wakes on a high-resolution timer, sub-millisecond;
            // without one it falls back to the millisecond timeout.
            struct PacingTimer {
                HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
                ~PacingTimer() { if (handle) { CloseHandle(handle); } }
            } pacingTimer;

            LARGE_INTEGER frequency;
            QueryPerformanceFrequency(&frequency);

            MSG msg = { 0 };

            while (!windows.empty()) {

                DWORD timeout = INFINITE;

                if (Rev::Core::Process::instance().hasScheduledTicks()) {

                    const uint64_t waitMs = Rev::Core::Process::instance().msUntilNextTick();
                    const uint64_t clamped = waitMs > 0 ? waitMs : 1;

                    timeout = static_cast<DWORD>(clamped);
                }

                // The earliest wanted frame across windows (0 = none).
                LONGLONG deadline = 0;
                for (void* entry : windows) {
                    Window* w = static_cast<Window*>(entry);
                    if (w->window && w->window->frameDeadline != 0
                        && (deadline == 0 || w->window->frameDeadline < deadline)) {
                        deadline = w->window->frameDeadline;
                    }
                }

                bool timerArmed = false;

                if (deadline != 0) {

                    LARGE_INTEGER now;
                    QueryPerformanceCounter(&now);
                    const LONGLONG remaining = std::max<LONGLONG>(0, deadline - now.QuadPart);

                    if (pacingTimer.handle) {
                        // Relative due time in 100 ns units (negative = relative).
                        LARGE_INTEGER due;
                        due.QuadPart = -std::max<LONGLONG>(1, remaining * 10000000 / frequency.QuadPart);
                        timerArmed = SetWaitableTimer(pacingTimer.handle, &due, 0, nullptr, nullptr, FALSE) != 0;
                    }

                    if (!timerArmed) {
                        const DWORD remainingMs = static_cast<DWORD>((remaining * 1000 + frequency.QuadPart - 1) / frequency.QuadPart);
                        timeout = std::min(timeout, remainingMs);
                    }
                }

                MsgWaitForMultipleObjects(
                    timerArmed ? 1 : 0,
                    timerArmed ? &pacingTimer.handle : nullptr,
                    FALSE,
                    timeout,
                    QS_ALLINPUT
                );

                if (timerArmed) { CancelWaitableTimer(pacingTimer.handle); }

                // Release every window whose frame is due; its WM_PAINT is
                // dispatched in the Peek loop below.
                LARGE_INTEGER woke;
                QueryPerformanceCounter(&woke);
                for (void* entry : windows) {
                    Window* w = static_cast<Window*>(entry);
                    if (w->window) { w->window->releaseDueFrame(woke.QuadPart); }
                }

                pumpProcessDue();

                while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {

                    if (msg.message == Rev::Core::MainDispatch::WakeMessage) {
                        Rev::Core::MainDispatch::instance().drain();
                        continue;
                    }

                    if (msg.message == WM_QUIT) {
                        // Newest first: an owned window is created after its
                        // owner, and must be deleted while its HWND still lives.
                        for (auto rit = windows.rbegin(); rit != windows.rend(); ++rit) {
                            delete static_cast<Window*>(*rit);
                        }
                        windows.clear();
                        return;
                    }

                    TranslateMessage(&msg);
                    DispatchMessage(&msg);

                    pumpProcessDue();

                    // Input never starves frames (Evidence 13). Switch off for
                    // the OS order: WM_PAINT only once the queue is empty.
                    if (paintOverdueFrames) {
                        for (void* p : windows) {
                            Window* w = static_cast<Window*>(p);
                            if (w->window && !w->shouldClose) { w->window->paintIfOverdue(); }
                        }
                    }

                    for (auto it = windows.begin(); it != windows.end();) {
                        Window* w = static_cast<Window*>(*it);

                        if (w->shouldClose) {

                            // Destroying an owner's HWND destroys its owned
                            // HWNDs, killing their GL contexts. Delete the owned
                            // Rev windows first, while their contexts live.
                            HWND closing = w->window ? w->window->handle : nullptr;

                            for (auto o = windows.begin(); o != windows.end();) {
                                Window* other = static_cast<Window*>(*o);
                                HWND native = other->window ? other->window->handle : nullptr;

                                if (other != w && closing && native && GetWindow(native, GW_OWNER) == closing) {
                                    o = windows.erase(o);
                                    delete other;
                                }

                                else { ++o; }
                            }

                            it = windows.erase(std::find(windows.begin(), windows.end(), static_cast<void*>(w)));
                            delete w;
                        }

                        else { ++it; }
                    }
                }

                pumpProcessDue();
            }
        }

        void removeWindow(Window* target) {

            void* handle = static_cast<void*>(target);

            auto it = std::find(windows.begin(), windows.end(), handle);

            if (it != windows.end()) {
                it = windows.erase(it);
                delete target;
            }
        }
    };
}
