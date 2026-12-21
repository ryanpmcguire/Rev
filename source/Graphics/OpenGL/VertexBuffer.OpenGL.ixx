module;

#include <algorithm>
#include <cstring>
#include <vector>
#include <numeric>
#include <stdexcept>
#include <string>
#include <glew/glew.h>
#include <dbg.hpp>

export module Rev.Graphics.VertexBuffer;

import Rev.Core.Vertex;
import Rev.Core.Vertex3;
import Rev.Graphics.CommandBuffer;
import Rev.NativeWindow;

export namespace Rev::Graphics {

    using namespace Rev::Core;

    struct VertexBuffer {

        struct Params {
            size_t num = 0;
            size_t divisor = 0;
            std::vector<size_t> attribs;
        };

        Params params;

        // Track buffer
        GLuint vaoID = 0;
        GLuint bufferID = 0;

        // Buffer data and size
        void* context = nullptr;
        void* data = nullptr;
        size_t size = 0;
        size_t capacity = 0; // allocated vertex count (grow-only for mapped buffers)
        bool isStatic = false;

        VertexBuffer(void* context, Params params) {

            this->context = context;
            NativeWindow::requireContext(context, "VertexBuffer construct");
            this->params = params;

            glGenVertexArrays(1, &vaoID);
            glBindVertexArray(vaoID);

            this->params.num = 0;
            this->resize(params.num);
        }

        ~VertexBuffer() {

            // A destructor never throws. A context that can no longer be made
            // current is gone, and its deletion freed this buffer with it.
            try { NativeWindow::requireContext(context, "VertexBuffer destroy"); }
            catch (const std::exception& error) {
                static bool told = false;
                if (!told) { dbg("%s; skipped (freed with its context)\n", error.what()); told = true; }
                return;
            }

            if (data) {
                glBindBuffer(GL_ARRAY_BUFFER, bufferID);
                glUnmapBuffer(GL_ARRAY_BUFFER); // optional if persistent
            }

            if (bufferID) {
                glDeleteBuffers(1, &bufferID);
            }

            if (vaoID) {
                glDeleteVertexArrays(1, &vaoID);
            }
        }

        Vertex* verts() {
            return static_cast<Vertex*>(data);
        }

        Vertex3* verts3() {
            return static_cast<Vertex3*>(data);
        }

        void set(const std::vector<Vertex>& newVertices) {
            resize(newVertices.size());
            if (!data || newVertices.empty()) { return; }

            size_t bytes = std::min(size, newVertices.size() * sizeof(Vertex));
            memcpy(data, newVertices.data(), bytes);
        }

        void set3(const std::vector<Vertex3>& newVertices) {
            resize(newVertices.size());
            if (!data || newVertices.empty()) { return; }

            size_t bytes = std::min(size, newVertices.size() * sizeof(Vertex3));
            memcpy(data, newVertices.data(), bytes);
        }

        void resize(size_t newNum) {

            NativeWindow::requireContext(context, "VertexBuffer resize");

            // Grow-only for persistently mapped buffers: shrinking never tears down
            // immutable GPU storage or stalls the pipeline (e.g. pooled Text slots).
            if (!isStatic && newNum <= capacity && (newNum == 0 || data != nullptr)) {
                params.num = newNum;
                return;
            }

            params.num = newNum;
            capacity = newNum;
            isStatic = false;

            // Derive vertex size, calculate buffer size
            size_t vertSize = sizeof(float) * std::accumulate(params.attribs.begin(), params.attribs.end(), 0);
            size = capacity * vertSize;
            
            // Delete previous buffer
            if (data) {
                glBindBuffer(GL_ARRAY_BUFFER, bufferID);
                glUnmapBuffer(GL_ARRAY_BUFFER);
                data = nullptr;
            }

            if (bufferID) {
                glDeleteBuffers(1, &bufferID);
                bufferID = 0;
            }

            if (!size) {
                glBindVertexArray(0);
                return;
            }
        
            glBindVertexArray(vaoID);

            glGenBuffers(1, &bufferID);
            glBindBuffer(GL_ARRAY_BUFFER, bufferID);
        
            glBufferStorage(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(size), nullptr,
                GL_MAP_WRITE_BIT |
                GL_MAP_PERSISTENT_BIT |
                GL_MAP_COHERENT_BIT
            );
        
            data = glMapBufferRange(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(size),
                GL_MAP_WRITE_BIT |
                GL_MAP_PERSISTENT_BIT |
                GL_MAP_COHERENT_BIT
            );

            if (!data) {
                glDeleteBuffers(1, &bufferID);
                bufferID = 0;
                size = 0;
                throw std::runtime_error("[VertexBuffer] Failed to map buffer");
            }

            size_t idx = 0, offset = 0;
            for (size_t attrib : params.attribs) {

                glVertexAttribPointer(static_cast<GLuint>(idx), static_cast<GLint>(attrib), GL_FLOAT, GL_FALSE, static_cast<GLsizei>(vertSize), (void*)(offset * sizeof(float)));
                glEnableVertexAttribArray(static_cast<GLuint>(idx));

                if (params.divisor) {
                    glVertexAttribDivisor(static_cast<GLuint>(idx), static_cast<GLuint>(params.divisor));
                }

                idx += 1;
                offset += attrib;
            }

            glBindVertexArray(0);
        }

        // Upload static geometry into device-local VRAM (GL_STATIC_DRAW, non-mapped).
        // Avoids streaming large static meshes (e.g. 500k+ triangle PDFs) over PCIe
        // from host-mapped persistent-coherent memory on every frame.
        void setStatic(const void* src, size_t newNum) {

            NativeWindow::requireContext(context, "VertexBuffer setStatic");

            if (data) {
                glBindBuffer(GL_ARRAY_BUFFER, bufferID);
                glUnmapBuffer(GL_ARRAY_BUFFER);
                data = nullptr;
            }
            if (bufferID) {
                glDeleteBuffers(1, &bufferID);
                bufferID = 0;
            }

            params.num = newNum;
            capacity = newNum;
            isStatic = true;

            size_t vertSize = sizeof(float) * std::accumulate(params.attribs.begin(), params.attribs.end(), 0);
            size = params.num * vertSize;

            if (!size || !src) {
                glBindVertexArray(0);
                return;
            }

            glBindVertexArray(vaoID);
            glGenBuffers(1, &bufferID);
            glBindBuffer(GL_ARRAY_BUFFER, bufferID);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(size), src, GL_STATIC_DRAW);

            size_t idx = 0, offset = 0;
            for (size_t attrib : params.attribs) {
                glVertexAttribPointer(static_cast<GLuint>(idx), static_cast<GLint>(attrib), GL_FLOAT, GL_FALSE, static_cast<GLsizei>(vertSize), (void*)(offset * sizeof(float)));
                glEnableVertexAttribArray(static_cast<GLuint>(idx));
                if (params.divisor) {
                    glVertexAttribDivisor(static_cast<GLuint>(idx), static_cast<GLuint>(params.divisor));
                }
                idx += 1;
                offset += attrib;
            }

            glBindVertexArray(0);
        }

        inline void bind() {
            if (CommandBuffer* cmd = CommandBuffer::Active()) {
                cmd->bindVao(vaoID);
                return;
            }
            glBindVertexArray(vaoID);
        }

        void unbind() {
            glBindVertexArray(0);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
        }
    };
};
