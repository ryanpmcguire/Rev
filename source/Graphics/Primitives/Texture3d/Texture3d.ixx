module;

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <managed.hpp>

export module Rev.Primitive.Texture3d;

import Rev.Primitive;
import Rev.Core.Resource;
import Rev.Core.Shared;
import Rev.Core.Color;
import Rev.Core.PixelFormat;
import Rev.Core.Pos3;
import Rev.Core.Vertex3;

import Rev.Graphics.Canvas;
import Rev.Graphics.Pipeline;
import Rev.Graphics.Texture;
import Rev.Graphics.UniformBuffer;
import Rev.Graphics.VertexBuffer;

export namespace Rev::Primitives {

    // 3D textured quad primitive for View3d (supports both static textures and live 60 FPS video frames).
    struct Texture3d : public Primitive {

        inline static Shared shared;
        inline static Pipeline* pipeline = nullptr;

        struct Data {
            Color tint = { 1, 1, 1, 1 };
            float opacity = 1.0f;
            uint32_t pixelFormat = static_cast<uint32_t>(Core::PixelFormat::RGBA8);
            float pad2 = 0.0f;
            float pad3 = 0.0f;
        };

        static constexpr float Identity16[16] = {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 0, 1
        };

        UniformBuffer* databuff = nullptr;
        UniformBuffer* xformBuff = nullptr;
        VertexBuffer* vertices = nullptr;
        Texture* texture = nullptr;
        Data* data = nullptr;

        std::vector<Core::Vertex3> triangles;
        bool dirty = true;

        void createShared() {
            pipeline = new Pipeline(canvas->context, {
                .instanced = false,
                .attribs = Core::Vertex3::attribs,
                .openGlVert = File("./Shaders/Texture3d.vert"),
                .openGlFrag = File("./Shaders/Texture3d.frag"),
                .directXVert = File("./Shaders/Texture3d.vert.hlsl"),
                .directXFrag = File("./Shaders/Texture3d.frag.hlsl")
            });
        }

        void destroyShared() {
            delete pipeline;
            pipeline = nullptr;
        }

        explicit Texture3d(Canvas* canvas) : Primitive(canvas) {
            shared.create([this]() { createShared(); });
            vertices = new VertexBuffer(canvas->context, {
                .num = 12,
                .divisor = 0,
                .attribs = Core::Vertex3::attribs
            });
            databuff = new UniformBuffer(canvas->context, sizeof(Data));
            data = static_cast<Data*>(databuff->data);
            *data = Data{};

            xformBuff = new UniformBuffer(canvas->context, 32 * sizeof(float));
            std::memcpy(xformBuff->data, Identity16, 16 * sizeof(float));
            std::memcpy(static_cast<float*>(xformBuff->data) + 16, Identity16, 16 * sizeof(float));
        }

        ~Texture3d() {
            delete texture;
            delete xformBuff;
            delete databuff;
            delete vertices;
            shared.destroy([this]() { destroyShared(); });
        }

        void setQuad(float halfW, float halfD, float y, Core::Color tint = { 1, 1, 1, 1 }) {
            triangles.clear();
            const Core::Pos3 nUp{ 0.0f, 1.0f, 0.0f };
            const Core::Pos3 nDn{ 0.0f, -1.0f, 0.0f };
            Core::Vertex3 v00({ -halfW, y, -halfD }, tint, nUp); v00.a = 0.0f; v00.b = 0.0f;
            Core::Vertex3 v10({  halfW, y, -halfD }, tint, nUp); v10.a = 1.0f; v10.b = 0.0f;
            Core::Vertex3 v11({  halfW, y,  halfD }, tint, nUp); v11.a = 1.0f; v11.b = 1.0f;
            Core::Vertex3 v01({ -halfW, y,  halfD }, tint, nUp); v01.a = 0.0f; v01.b = 1.0f;
            // Top face (CCW when viewed from +Y)
            triangles.push_back(v00); triangles.push_back(v01); triangles.push_back(v11);
            triangles.push_back(v00); triangles.push_back(v11); triangles.push_back(v10);
            // Bottom face (CCW when viewed from -Y)
            v00.normal = nDn; v10.normal = nDn; v11.normal = nDn; v01.normal = nDn;
            triangles.push_back(v00); triangles.push_back(v10); triangles.push_back(v11);
            triangles.push_back(v00); triangles.push_back(v11); triangles.push_back(v01);
            dirty = true;
        }

        void upload(const unsigned char* pixels, size_t width, size_t height, Core::PixelFormat format = Core::PixelFormat::RGBA8) {
            if (!pixels || width == 0 || height == 0) { return; }
            data->pixelFormat = static_cast<uint32_t>(format);
            const size_t channels = (format == Core::PixelFormat::R8) ? 1 : 4;
            if (texture == nullptr || texture->width != width || texture->height != height || texture->channels != channels) {
                delete texture;
                texture = new Texture(canvas->context, {
                    .data = const_cast<unsigned char*>(pixels),
                    .width = width,
                    .height = height,
                    .channels = channels
                });
                return;
            }
            texture->update(pixels);
        }

        void compute() {
            if (!dirty || triangles.empty()) { return; }
            vertices->resize(triangles.size());
            Core::Vertex3* verts = vertices->verts3();
            for (size_t i = 0; i < triangles.size(); ++i) {
                verts[i] = triangles[i];
            }
            dirty = false;
        }

        void setTransforms(const float* world, const float* model) {
            if (xformBuff == nullptr) { return; }
            std::memcpy(xformBuff->data, world ? world : Identity16, 16 * sizeof(float));
            std::memcpy(static_cast<float*>(xformBuff->data) + 16, model ? model : Identity16, 16 * sizeof(float));
        }

        void draw() override {
            if (texture == nullptr || triangles.empty()) { return; }
            compute();
            pipeline->bind();
            texture->bind(0);
            databuff->bind(1);
            xformBuff->bind(3);
            vertices->bind();
            canvas->drawArrays(Pipeline::Topology::TriangleList, 0, triangles.size());
        }
    };
}
