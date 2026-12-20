module;

#include <cstddef>
#include <cstdint>
#include <managed.hpp>

export module Rev.Primitive.Video;

import Rev.Primitive;
import Rev.Core.Resource;
import Rev.Core.Shared;
import Rev.Core.Rect;
import Rev.Core.PixelFormat;
import Rev.Core.Vertex;
import Rev.Graphics.Canvas;
import Rev.Graphics.Pipeline;
import Rev.Graphics.Texture;
import Rev.Graphics.UniformBuffer;
import Rev.Graphics.VertexBuffer;

export namespace Rev::Primitives {

    struct Video : public Primitive {

        inline static Core::Shared shared;
        inline static Pipeline* pipeline = nullptr;

        VertexBuffer* vertices = nullptr;

        struct Channels {
            float red = 1.0f;
            float green = 1.0f;
            float blue = 1.0f;
            float alpha = 1.0f;
        };

        struct Levels {
            Channels inputBlack = { 0.0f, 0.0f, 0.0f, 0.0f };
            Channels inputWhite;
            Channels outputBlack = { 0.0f, 0.0f, 0.0f, 0.0f };
            Channels outputWhite;
        };

        struct Homography {
            bool enabled = false;
            float aspectRatio = 0.0f;
            float m[9] = {
                1.0f, 0.0f, 0.0f,
                0.0f, 1.0f, 0.0f,
                0.0f, 0.0f, 1.0f
            };
        };

        struct Settings {
            float exposure = 0.0f;
            float contrast = 1.0f;
            float saturation = 1.0f;
            Channels gamma;
            Levels levels;
            Homography homography;
        };

        struct Data {
            Core::Rect rect = { 0, 0, 100, 100 };
            Core::Rect uv = { 0, 0, 1, 1 };
            float opacity = 1.0f;
            float exposure = 0.0f;
            float contrast = 1.0f;
            float saturation = 1.0f;
            Channels gamma;
            Channels inputBlack = { 0.0f, 0.0f, 0.0f, 0.0f };
            Channels inputWhite;
            Channels outputBlack = { 0.0f, 0.0f, 0.0f, 0.0f };
            Channels outputWhite;
            uint32_t pixelFormat = static_cast<uint32_t>(Core::PixelFormat::RGBA8);
            uint32_t useHomography = 0u;
            uint32_t textureSlot = 0u;
            float padding2 = 0.0f;
            float uvH0[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
            float uvH1[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
            float uvH2[4] = { 0.0f, 0.0f, 1.0f, 0.0f };
        };

        UniformBuffer* databuff = nullptr;
        Data* data = nullptr;
        Texture* texture = nullptr;
        Texture* texture1 = nullptr;
        bool ownsTexture = false;
        Settings settings;

        void createShared() {
            pipeline = new Pipeline(canvas->context, {
                .attribs = Vertex::attribs,
                .openGlVert = File("./Shaders/Video.vert"),
                .openGlFrag = File("./Shaders/Video.frag"),
                .metalUniversal = File("./Shaders/Video.metal"),
                .directXVert = File("./Shaders/Video.vert.hlsl"),
                .directXFrag = File("./Shaders/Video.frag.hlsl")
            });
        }

        void destroyShared() {
            delete pipeline;
        }

        explicit Video(Canvas* canvas) : Primitive(canvas) {
            shared.create([this]() { createShared(); });
            vertices = new VertexBuffer(
                canvas->context,
                { .num = 6, .divisor = 1, .attribs = Vertex::attribs }
            );
            databuff = new UniformBuffer(canvas->context, sizeof(Data));
            data = static_cast<Data*>(databuff->data);
            *data = Data{};
        }

        ~Video() {
            if (ownsTexture) { delete texture; }
            delete databuff;
            delete vertices;
            shared.destroy([this]() { destroyShared(); });
        }

        void upload(const unsigned char* pixels, size_t width, size_t height) {
            upload(pixels, width, height, Core::PixelFormat::RGBA8);
        }

        void upload(
            const unsigned char* pixels,
            size_t width,
            size_t height,
            Core::PixelFormat format
        ) {
            if (!pixels || width == 0 || height == 0) { return; }

            if (!ownsTexture) {
                texture = nullptr;
                texture1 = nullptr;
                ownsTexture = true;
            }

            data->pixelFormat = static_cast<uint32_t>(format);
            data->textureSlot = 0u;

            size_t channels = (format == Core::PixelFormat::R8) ? 1 : 4;

            if (!texture || texture->width != width || texture->height != height || texture->channels != channels) {
                delete texture;
                texture = new Texture(canvas->context, {
                    .data = const_cast<unsigned char*>(pixels),
                    .width = width,
                    .height = height,
                    .channels = channels
                });
                if (canvas) { canvas->invalidate(); }
                return;
            }

            texture->update(pixels);
        }

        // A producer owns this texture.  Drawing only binds it; it never uploads
        // pixels or destroys the producer's allocation.
        void setTexture(Texture* source, Core::PixelFormat format) {
            const bool changed = (texture != source || texture1 != nullptr);
            if (texture != source && ownsTexture) { delete texture; }
            texture = source;
            texture1 = nullptr;
            ownsTexture = false;
            data->pixelFormat = static_cast<uint32_t>(format);
            data->textureSlot = 0u;
            if (changed && canvas) { canvas->invalidate(); }
        }

        // Bind a 2-slot ring of producer-owned textures permanently in the command
        // buffer and select which slot to sample via UBO (zero re-records per frame).
        void setTextureRing(Texture* slot0, Texture* slot1, uint32_t activeSlot, Core::PixelFormat format) {
            const bool changed = (texture != slot0 || texture1 != slot1);
            if (ownsTexture) {
                delete texture;
                ownsTexture = false;
            }
            texture = slot0;
            texture1 = slot1;
            data->pixelFormat = static_cast<uint32_t>(format);
            data->textureSlot = (activeSlot != 0u && slot1 != nullptr) ? 1u : 0u;
            if (changed && canvas) { canvas->invalidate(); }
        }

        void compute() override {
            data->exposure = settings.exposure;
            data->contrast = settings.contrast;
            data->saturation = settings.saturation;
            data->gamma = settings.gamma;
            data->inputBlack = settings.levels.inputBlack;
            data->inputWhite = settings.levels.inputWhite;
            data->outputBlack = settings.levels.outputBlack;
            data->outputWhite = settings.levels.outputWhite;
            data->useHomography = settings.homography.enabled ? 1u : 0u;
            data->uvH0[0] = settings.homography.m[0];
            data->uvH0[1] = settings.homography.m[1];
            data->uvH0[2] = settings.homography.m[2];
            data->uvH0[3] = 0.0f;
            data->uvH1[0] = settings.homography.m[3];
            data->uvH1[1] = settings.homography.m[4];
            data->uvH1[2] = settings.homography.m[5];
            data->uvH1[3] = 0.0f;
            data->uvH2[0] = settings.homography.m[6];
            data->uvH2[1] = settings.homography.m[7];
            data->uvH2[2] = settings.homography.m[8];
            data->uvH2[3] = 0.0f;
        }

        void draw() override {
            if (!texture && !texture1) { return; }
            Texture* t0 = texture ? texture : texture1;
            Texture* t1 = texture1 ? texture1 : texture;
            pipeline->bind();
            vertices->bind();
            databuff->bind(1);
            t0->bind(0);
            t1->bind(1);
            canvas->drawArraysInstanced(Pipeline::Topology::TriangleFan, 0, 6, 1);
        }
    };
}
