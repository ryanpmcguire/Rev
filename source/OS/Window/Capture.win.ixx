module;

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include <glew/glew.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION      // the one unit that compiles stb_image_write
#include <stb/StbImageWrite.h>              // once-guarded wrapper, the same pattern as Elements/Image.ixx

export module Rev.Capture;

import Rev.Window;
import Rev.NativeWindow;
import Rev.Graphics.Canvas;

export namespace Rev {

    // Capture: a hidden Rev window that renders its element tree offscreen and
    // writes it to PNG. It IS a Rev::Window, so elements are built under it
    // exactly as under any window (new Box(&capture)), and render() calls the
    // window's own draw(): computeChildren, styles, layout, computePrimitives,
    // draw, all into the Canvas framebuffer, the same path as on screen.
    // The pixels are read back from that framebuffer, never from the screen, so
    // neither visibility nor focus matters. Size and DPI scale are fixed by the
    // caller (not by the monitor), so a capture is the same on every machine.
    struct Capture : public Window {

        struct Details {
            int width = 640;            // logical px (what styles see)
            int height = 480;
            float scale = 1.0f;         // DPI scale: framebuffer = size * scale
            int maxFrames = 600;        // bound on frames drawn while transitions settle
        };

        Details capture;

        Capture(Details details) :
            Window((void*)nullptr, Window::Details{
                .name = "Rev Capture",
                .size = { .width = details.width, .height = details.height, .max = { 1 << 15, 1 << 15 } },
                .borderless = true
            }),
            capture(details)
        {
            // NativeWindow creates every window WS_VISIBLE; a capture is never shown.
            if (window) { ShowWindow(window->handle, SW_HIDE); }
            fix();
        }

        // Pin size and scale to the caller's values (overrides the monitor DPI).
        void fix() {

            int pw = std::max(1, (int)std::lround(capture.width * capture.scale));
            int ph = std::max(1, (int)std::lround(capture.height * capture.scale));

            window->scale = capture.scale;
            window->size.w = pw;
            window->size.h = ph;

            details.scale = capture.scale;
            details.size.width = capture.width;
            details.size.height = capture.height;

            shared->canvas->flags.resize = true;
            shared->layoutDirty = true;
        }

        // Draw frames until nothing is pending (no live transition, no refresh
        // requested during the frame), bounded by maxFrames. Returns frames drawn.
        int render() {

            fix();

            int frames = 0;

            do {
                draw(event);
                frames++;
            } while (frames < capture.maxFrames && (!shared->dirty.animate.empty() || dirty.draw));

            return frames;
        }

        // Inject pointer state through the window's real input path (hit test,
        // mouseMove / mouseDown handlers, hover / press style states). x, y are
        // logical window coordinates. Call render() first so layout exists, and
        // again afterwards to see the result.
        void hover(float x, float y) {
            int ox = 0, oy = 0;
            window->getClientPos(ox, oy);
            onCursorPos(ox + x * capture.scale, oy + y * capture.scale);
        }

        void press(float x, float y, int button = NativeWindow::MouseButton::Left) {
            int ox = 0, oy = 0;
            window->getClientPos(ox, oy);
            hover(x, y);
            onMouseButton(button, NativeWindow::ButtonAction::Press,
                (int)std::lround(ox + x * capture.scale), (int)std::lround(oy + y * capture.scale));
        }

        void release(float x, float y, int button = NativeWindow::MouseButton::Left) {
            int ox = 0, oy = 0;
            window->getClientPos(ox, oy);
            onMouseButton(button, NativeWindow::ButtonAction::Release,
                (int)std::lround(ox + x * capture.scale), (int)std::lround(oy + y * capture.scale));
        }

        // The last rendered frame as RGBA8, top row first, alpha forced opaque
        // (the screen ignores framebuffer alpha; so does the capture).
        std::vector<uint8_t> pixels(int& width, int& height) {

            Graphics::Canvas& canvas = *shared->canvas;
            window->makeContextCurrent();

            width = (int)canvas.details.width;
            height = (int)canvas.details.height;

            std::vector<uint8_t> raw((size_t)width * height * 4);
            std::vector<uint8_t> out(raw.size());

            glBindFramebuffer(GL_READ_FRAMEBUFFER, canvas.frameBuffer->buffer);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

            size_t row = (size_t)width * 4;
            for (int y = 0; y < height; y++) {
                const uint8_t* src = raw.data() + (size_t)(height - 1 - y) * row;
                uint8_t* dst = out.data() + (size_t)y * row;
                for (size_t i = 0; i < row; i += 4) {
                    dst[i] = src[i]; dst[i + 1] = src[i + 1]; dst[i + 2] = src[i + 2]; dst[i + 3] = 255;
                }
            }

            return out;
        }

        // Write the last rendered frame to a PNG. Returns false if the write failed.
        bool save(const std::string& path) {
            int w = 0, h = 0;
            std::vector<uint8_t> px = pixels(w, h);
            return stbi_write_png(path.c_str(), w, h, 4, px.data(), w * 4) != 0;
        }
    };
}
