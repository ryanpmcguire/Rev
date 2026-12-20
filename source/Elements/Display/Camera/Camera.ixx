module;

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

export module Rev.Element.Camera;

import Rev.Appearance;
import Rev.Element.Box;
import Rev.Element.Event;
import Rev.Media.Camera;
import Rev.Video.Stream;
import Rev.Graphics.Texture;
import Rev.Primitive.Video;

export namespace Rev::Element {

    namespace CameraStyles {
        Style Default = {
            .overflow = Overflow::Hide,
            .size = { 320_px, 240_px },
            .background = { .color = rgba(0, 0, 0, 1) }
        };
    }

    struct Camera : public Box {

        enum class Fit { Cover, Contain, Stretch };

        struct Params {
            size_t device = 0;
            Fit fit = Fit::Cover;
            bool autoStart = true;
            Primitives::Video::Settings display;
        };

        explicit Camera(Element* parent, StyleList styles = {})
            : Camera(parent, Params{}, styles) {}

        Camera(Element* parent, Params params, StyleList styles = {})
            : Box(parent, styles, "Camera"),
              params(params),
              ownedMedia(std::make_unique<Media::Camera>()),
              media(*ownedMedia) {

            source = &media;
            ownsSource = true;
            attach();

            if (params.autoStart) { start(); }
        }

        Camera(
            Element* parent,
            Media::Camera& attached,
            Params params,
            StyleList styles = {}
        ) : Box(parent, styles, "Camera"),
            params(params),
            ownedMedia(),
            media(attached) {

            source = &attached;
            attach();
        }

        Camera(
            Element* parent,
            Media::Camera& attached,
            StyleList styles = {}
        ) : Camera(parent, attached, Params{}, styles) {}

        void attach() {

            this->styles.prepend(&CameraStyles::Default);
            video = new Primitives::Video(shared->canvas);
            context = shared->canvas->context;
            video->settings = params.display;
            // Main-thread signal only: note that a newer frame exists and ask
            // for a repaint. computePrimitives, on the UI thread that owns the GL
            // context, asks the camera's stream for its current texture.
            // A hidden or empty element requests nothing; once shown, its next
            // computePrimitives shows the stream's newest frame, so it resumes cleanly.
            // signalFrame runs on the main thread, so the element queues itself for
            // computePrimitives (the primitives queue: only queued elements upload)
            // and asks the window for a frame.
            source->onFrame(this, [this](Media::Camera::Frame::Event&, const Media::Camera::Frame*) {
                if (resolved.hidden || rect.w <= 0 || rect.h <= 0) { return; }
                Event event;
                this->refresh(event);
                if (shared && shared->canvas && shared->canvas->window) {
                    shared->canvas->window->requestFrame();
                }
            });
            source->acquireFrames(this);
        }

        ~Camera() {
            source->releaseFrames(this);
            source->unsubscribeFrames(this);

            if (stream) {
                stream->detach(context);
                stream = nullptr;
            }

            if (ownsSource) {
                media.close();
            }

            delete video;
        }

        static std::vector<Media::Camera::DeviceInfo> devices() {
            return Media::Camera::devices();
        }

        bool start() {
            if (!ownsSource) {
                return source->info.open;
            }

            bool opened = media.open(params.device);
            if (!opened) { return false; }
            return true;
        }

        void stop() {
            if (ownsSource) {
                media.close();
            }
        }

        bool refreshControls() { return source->refreshControls(); }
        // Hands the video primitive the stream's current texture again on the next computePrimitives.
        void refreshFrame() {
            shownTexture = nullptr;
        }
        // Display diagnostics, updated each computePrimitives. The stream's textures
        // are made at the frame size, so texture W x H equals frame W x H.
        struct DisplayInfo {
            size_t frameWidth = 0, frameHeight = 0;
            float drawnWidth = 0, drawnHeight = 0;
            float scale = 0;            // drawn px per frame px (logical)
            std::string mediaFormat;    // subtype and fps from Media::Camera
        };
        DisplayInfo displayInfo() {
            std::scoped_lock statusLock(statusMutex);
            return info;
        }

        void setFit(Fit fit) {
            params.fit = fit;
            if (shared && shared->event) { refresh(*shared->event); }
        }

        void computePrimitives(Event& event) override {

            Box::computePrimitives(event);

            // Follow the camera to its newest stream: let go of the old one's textures here.
            std::shared_ptr<Rev::Video::Stream> newest = source->stream();
            if (newest != stream) {
                if (stream) {
                    video->setTexture(nullptr, Core::PixelFormat::Null);
                    shownTexture = nullptr;
                    stream->detach(context);
                }
                stream = newest;
                if (stream) { stream->attach(context); }
            }

            // The stream uploads only a new revision; bind both ring slots once and
            // select the active slot via UBO so live video never re-records the
            // command buffer once both ring textures are allocated.
            size_t frameWidth = 0;
            size_t frameHeight = 0;
            if (stream) {
                const auto ring = stream->currentRing(context);
                Graphics::Texture* activeTex = (ring.active == 1u && ring.slot1) ? ring.slot1 : ring.slot0;
                if (activeTex) {
                    frameWidth = stream->description.width;
                    frameHeight = stream->description.height;
                    video->setTextureRing(ring.slot0, ring.slot1, ring.active, stream->description.format);
                    shownTexture = activeTex;
                }
            }

            auto& data = *video->data;
            data.rect = rect.rounded();
            data.uv = { 0, 0, 1, 1 };
            data.opacity = resolved.opacity;
            video->compute();

            // Fit only a sized frame into a sized rect; info below is filled either way,
            // so it always describes what data.rect draws.
            if (frameWidth > 0 && frameHeight > 0 && rect.w > 0 && rect.h > 0) {

                const float sourceAspect =
                    (video->settings.homography.enabled && video->settings.homography.aspectRatio > 1e-4f)
                        ? video->settings.homography.aspectRatio
                        : (static_cast<float>(frameWidth) / static_cast<float>(frameHeight));
                const float targetAspect = rect.w / rect.h;

                if (params.fit == Fit::Contain) {
                    if (sourceAspect > targetAspect) {
                        data.rect.h = rect.w / sourceAspect;
                        data.rect.y = rect.y + (rect.h - data.rect.h) * 0.5f;
                    }
                    else {
                        data.rect.w = rect.h * sourceAspect;
                        data.rect.x = rect.x + (rect.w - data.rect.w) * 0.5f;
                    }
                    // Whole pixels: a session-dependent sub-pixel phase changes which
                    // texels are sampled and therefore the apparent sharpness.
                    data.rect = data.rect.rounded();
                }
                else if (params.fit == Fit::Cover) {
                    if (sourceAspect > targetAspect) {
                        data.uv.w = targetAspect / sourceAspect;
                        data.uv.x = (1.0f - data.uv.w) * 0.5f;
                    }
                    else {
                        data.uv.h = sourceAspect / targetAspect;
                        data.uv.y = (1.0f - data.uv.h) * 0.5f;
                    }
                }
            }
            {
                std::scoped_lock statusLock(statusMutex);
                info.frameWidth = frameWidth;
                info.frameHeight = frameHeight;
                info.drawnWidth = data.rect.w;
                info.drawnHeight = data.rect.h;
                info.scale = frameWidth ? data.rect.w / static_cast<float>(frameWidth) : 0.0f;
                info.mediaFormat = source->mediaFormat();
            }
        }

        void draw(Event& event) override {
            Box::draw(event);
            video->draw();
        }

        Params params;
        // Media owns capture and publication. This element only holds the currently
        // published image buffer long enough to upload it to its video primitive.
        std::unique_ptr<Media::Camera> ownedMedia;
        Media::Camera& media;
        Media::Camera* source = nullptr;
        bool ownsSource = false;
        std::mutex statusMutex;                         // guards `info` (read from any thread)
        // UI thread only (computePrimitives, the destructor):
        void* context = nullptr;                        // the graphics context this element draws in
        std::shared_ptr<Rev::Video::Stream> stream;     // the stream attached in `context`
        Graphics::Texture* shownTexture = nullptr;      // the texture the video primitive binds
        Primitives::Video* video = nullptr;
        DisplayInfo info;
    };
}
