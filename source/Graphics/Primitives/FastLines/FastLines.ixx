module;

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include <sentinel.hpp>
#include <managed.hpp>

export module Rev.Primitive.FastLines;

import Rev.Primitive;
import Rev.Core.Resource;
import Rev.Core.Shared;
import Rev.Core.Color;
import Rev.Core.Vertex;
import Rev.Core.Rect;

import Rev.Graphics.Canvas;
import Rev.Graphics.Pipeline;
import Rev.Graphics.VertexBuffer;
import Rev.Graphics.UniformBuffer;
import Rev.Graphics.TextureBuffer;

export namespace Rev::Primitives {

    using namespace sentinel;
    using namespace Rev::Core;

    // Polylines triangulated on the GPU, all lines in one draw.
    //
    // Every line's points are packed end to end into ONE points TBO, and every
    // line's style into ONE lines TBO indexed by line. Each segment between
    // consecutive packed points is one instance of a 15-vertex template (a body
    // trapezoid + a 3-triangle corner fan); the vertex shader builds the quad and
    // joins. A segment whose two ends belong to different lines collapses to
    // nothing, so lines never join. Upload happens in compute(); draw() binds
    // and issues one instanced draw. (The old one-buffer-per-line version is kept
    // for reference as FastLines.old.wip.ixx.)
    struct FastLines : public Primitive {

        // Shared
        //--------------------------------------------------

        inline static Shared shared;
        inline static Pipeline* pipeline = nullptr;
        inline static VertexBuffer* dummyVao = nullptr;   // core profile needs a bound VAO

        void createShared() {

            pipeline = new Pipeline(canvas->context, {
                .attribs = {},
                .openGlVert = File("./Shaders/FastLines.vert"),
                .openGlFrag = File("./Shaders/FastLines.frag"),
                .metalUniversal = File("./Shaders/FastLines.metal"),
                .directXVert = File("./Shaders/FastLines.vert.hlsl"),
                .directXFrag = File("./Shaders/FastLines.frag.hlsl")
            });

            dummyVao = new VertexBuffer(canvas->context, { .num = 0, .divisor = 0, .attribs = {} });
        }

        void destroyShared() {
            delete pipeline;
            delete dummyVao;
        }

        // Uniform block at binding 1 (std140: 16 bytes)
        struct Data {
            float pointCount = 0.0f;   // packed points across all lines
            float pad0 = 0.0f;
            float pad1 = 0.0f;
            float pad2 = 0.0f;
        };

        // Buffer layout.
        //   points TBO (unit 0), N = packed points over all drawn lines:
        //     texel k       : point k, xy in source units
        //     texel N + k   : (distance along its own line in source units, line index)
        //   lines TBO (unit 1), LineTexels texels per line j:
        //     j*5 + 0 : color r, g
        //     j*5 + 1 : color b, a
        //     j*5 + 2 : strokeWidth, smoothing
        //     j*5 + 3 : dash, gap
        //     j*5 + 4 : phase, opacity
        // Lines with fewer than 2 points are not packed (they draw nothing).
        static constexpr size_t LineTexels = 5;

        // Dashing: distances are in source units and scaled to pixels in the
        // shader by sqrt(|det|) of the group transform. Exact under similarity;
        // approximate under anisotropy (accepted, the user 2026-11-08).
        // Corner fans take the pattern's state at the segment's start point.

        // Placement: the shader maps every point through the group transform at
        // binding 4 (see Group) before generating geometry, so the stroke stays a
        // constant pixel width. Outside any group binding 4 is the canvas identity.

        // Instance API (mirrors Lines)
        //--------------------------------------------------

        Color color;
        float strokeWidth = 1.0f;
        float smoothing = 1.0f;
        float opacity = 1.0f;
        float dash = 0.0f;    // px; 0 => solid
        float gap = 0.0f;     // px
        float phase = 0.0f;   // px

        struct Line {

            std::vector<Vertex> points;
            std::vector<Vertex>* pPoints = nullptr;

            Color color = { 1, 1, 1, 1 };
            float strokeWidth = -0.0f;
            float smoothing = -0.0f;
            float dash = -0.0f;
            float gap = -0.0f;
            float phase = -0.0f;

            std::vector<Vertex>& getPoints() {
                if (pPoints) { return *pPoints; }
                return points;
            }
        };

        std::vector<Line> lines;
        // Only the populated prefix is uploaded and drawn.
        size_t activeLineCount = static_cast<size_t>(-1);

        // GPU resources: one of each, grown on demand and never shrunk.
        TextureBuffer* pointBuffer = nullptr;
        TextureBuffer* lineBuffer = nullptr;
        UniformBuffer* dataBuffer = nullptr;
        size_t segmentCount = 0;   // instances = packed points - 1

        // Create
        FastLines(Canvas* canvas, std::vector<std::vector<Vertex>*> pLines = {}) : Primitive(canvas) {

            for (std::vector<Vertex>*& pPoints : pLines) {
                lines.push_back({ .pPoints = pPoints });
            }

            shared.create([this]() { this->createShared(); });

            pointBuffer = new TextureBuffer(canvas->context);
            lineBuffer = new TextureBuffer(canvas->context);
            dataBuffer = new UniformBuffer(canvas->context, sizeof(Data));
        }

        // Destroy
        ~FastLines() {

            delete pointBuffer;
            delete lineBuffer;
            delete dataBuffer;

            shared.destroy([this]() { this->destroyShared(); });
        }

        // Upload: pack every line's points and style into the shared buffers.
        void compute() override {

            const size_t count = std::min(lines.size(), activeLineCount);

            // Size the packing.
            size_t pointTotal = 0;
            size_t lineTotal = 0;
            for (size_t i = 0; i < count; i++) {
                size_t n = lines[i].getPoints().size();
                if (n < 2) { continue; }
                pointTotal += n;
                lineTotal += 1;
            }

            const size_t prevSegments = segmentCount;
            if (pointTotal < 2) {
                segmentCount = 0;
                if (prevSegments != 0 && canvas) { canvas->invalidate(); }
                return;
            }

            // Grow (never shrink) and write through the persistent mapping.
            bool resized = false;
            if (pointBuffer->count < pointTotal * 2) { pointBuffer->resize(pointTotal * 2); resized = true; }
            if (lineBuffer->count < lineTotal * LineTexels) { lineBuffer->resize(lineTotal * LineTexels); resized = true; }

            float* pts = pointBuffer->floats();
            float* sty = lineBuffer->floats();
            if (!pts || !sty) { return; }

            size_t k = 0;   // packed point index
            size_t j = 0;   // packed line index
            for (size_t i = 0; i < count; i++) {

                std::vector<Vertex>& points = lines[i].getPoints();
                if (points.size() < 2) { continue; }

                float along = 0.0f;
                for (size_t p = 0; p < points.size(); p++) {
                    if (p > 0) {
                        along += std::hypot(points[p].x - points[p - 1].x, points[p].y - points[p - 1].y);
                    }
                    pts[k * 2 + 0] = points[p].x;
                    pts[k * 2 + 1] = points[p].y;
                    pts[(pointTotal + k) * 2 + 0] = along;
                    pts[(pointTotal + k) * 2 + 1] = static_cast<float>(j);
                    k++;
                }

                Line& line = lines[i];
                Color c = color ? color : line.color;
                float* s = sty + j * LineTexels * 2;
                s[0] = c.r;
                s[1] = c.g;
                s[2] = c.b;
                s[3] = c.a;
                s[4] = set(line.strokeWidth) ? line.strokeWidth : strokeWidth;
                s[5] = set(line.smoothing) ? line.smoothing : smoothing;
                s[6] = set(line.dash) ? line.dash : dash;
                s[7] = set(line.gap) ? line.gap : gap;
                s[8] = set(line.phase) ? line.phase : phase;
                s[9] = opacity;
                j++;
            }

            Data block;
            block.pointCount = static_cast<float>(pointTotal);
            dataBuffer->set(&block);

            const size_t nextSegments = pointTotal - 1;
            segmentCount = nextSegments;
            if ((resized || nextSegments != prevSegments) && canvas) {
                canvas->invalidate();
            }
        }

        // Draw: one instanced draw for every segment of every line.
        void draw() override {

            if (segmentCount < 1) { return; }

            pipeline->bind();
            dummyVao->bind();

            pointBuffer->bind(0);   // samplerBuffer uPoints at unit 0
            lineBuffer->bind(1);    // samplerBuffer uLines at unit 1
            dataBuffer->bind(1);    // uniform block at binding 1

            canvas->drawArraysInstanced(
                Pipeline::Topology::TriangleList, 0, 15, segmentCount
            );
        }
    };
};
