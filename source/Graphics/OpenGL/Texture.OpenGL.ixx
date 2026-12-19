module;

#include <glew/glew.h>
#include <dbg.hpp>
#include <stdexcept>
#include <string>

export module Rev.Graphics.Texture;

import Rev.Graphics.CommandBuffer;
import Rev.NativeWindow;

export namespace Rev::Graphics {

    struct Texture {

        enum class Filter : GLint {
            
            Nearest                 = GL_NEAREST,
            Bilinear                = GL_LINEAR,
        
            NearestMipmapNearest    = GL_NEAREST_MIPMAP_NEAREST,
            BilinearMipmapNearest   = GL_LINEAR_MIPMAP_NEAREST,
            NearestMipmapBilinear   = GL_NEAREST_MIPMAP_LINEAR,
            Trilinear               = GL_LINEAR_MIPMAP_LINEAR
        };

        // Storage precision. Half stores GL_RGBA16F (4 channels only) and
        // uploads from float (GL_FLOAT) pixels.
        enum class Precision { Byte, Half };

        unsigned char* data = nullptr;
        size_t width, height;
        size_t channels;
        size_t size = 0;
        Filter filter;
        Precision precision = Precision::Byte;

        GLuint id = 0;
        void* context = nullptr;

        Texture() = default;

        struct Params {
            
            unsigned char* data = nullptr;

            size_t width = 0, height = 0;
            size_t channels = 4;

            Filter filter = Filter::Nearest;

            // Half: data points at width*height*4 floats (or is null).
            Precision precision = Precision::Byte;
        };

        // Create
        Texture(void* context, Params params) {

            this->context = context;
            NativeWindow::requireContext(context, "Texture construct");

            data = params.data;
            width = params.width; height = params.height;
            channels = params.channels;
            filter = params.filter;
            precision = params.precision;

            // Determine format
            GLenum format = GL_RED;
            GLenum internalFormat = GL_R8;
            GLenum type = GL_UNSIGNED_BYTE;
            if (precision == Precision::Half) {
                if (channels != 4) { throw std::runtime_error("[Texture] Half precision needs 4 channels"); }
                format = GL_RGBA; internalFormat = GL_RGBA16F; type = GL_FLOAT;
            }
            else if (channels == 1) { format = GL_RED; internalFormat = GL_R8; }
            else if (channels == 3) { format = GL_RGB; internalFormat = GL_RGB8; }
            else if (channels == 4) { format = GL_RGBA; internalFormat = GL_RGBA8; }
            else { throw std::runtime_error("[Texture] Unsupported channel count"); }

            GLint previousUnpackAlignment = 4;
            GLint previousActiveTexture = 0;
            GLint previousTextureBinding = 0;
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousUnpackAlignment);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActiveTexture);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTextureBinding);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

            // Generate and bind texture
            glGenTextures(1, &id);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, id);

            glTexImage2D(
                GL_TEXTURE_2D, 0, static_cast<GLint>(internalFormat),
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height),
                0, format, type, data
            );

            glPixelStorei(GL_UNPACK_ALIGNMENT, previousUnpackAlignment);

            // Set swizzle to ensure correct mapping for single-channel textures
            if (channels == 1) {
                GLint swizzleMask[] = { GL_RED, GL_RED, GL_RED, GL_RED };
                glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzleMask);
            }

            // Set default filtering
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)filter);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter(filter));

            // Set clamping to edge
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

            if (usesMipmaps(filter)) {
                glGenerateMipmap(GL_TEXTURE_2D);
            }

            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTextureBinding));
            glActiveTexture(static_cast<GLenum>(previousActiveTexture));
        }

        // The caller has made a compatible shared context current.  This is for
        // producer-owned textures (camera/video decode); ordinary UI resources
        // continue to use the constructor above.
        static Texture* createInCurrentContext(void* context, Params params) {

            Texture* texture = new Texture;
            texture->context = context;
            texture->data = params.data;
            texture->width = params.width;
            texture->height = params.height;
            texture->channels = params.channels;
            texture->filter = params.filter;

            GLenum format = GL_RED;
            GLenum internalFormat = GL_R8;
            if (params.channels == 3) { format = GL_RGB; internalFormat = GL_RGB8; }
            else if (params.channels == 4) { format = GL_RGBA; internalFormat = GL_RGBA8; }
            else if (params.channels != 1) {
                delete texture;
                throw std::runtime_error("[Texture] Unsupported channel count");
            }

            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glGenTextures(1, &texture->id);
            glBindTexture(GL_TEXTURE_2D, texture->id);
            glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internalFormat),
                static_cast<GLsizei>(params.width), static_cast<GLsizei>(params.height),
                0, format, GL_UNSIGNED_BYTE, params.data);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(params.filter));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magFilter(params.filter));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (usesMipmaps(params.filter)) { glGenerateMipmap(GL_TEXTURE_2D); }
            glBindTexture(GL_TEXTURE_2D, 0);
            return texture;
        }

        // Destroy
        ~Texture() {
            if (id) {
                // A destructor never throws. A context that can no longer be
                // made current is gone, and its deletion freed this texture.
                try { NativeWindow::requireContext(context, "Texture destroy"); }
                catch (const std::exception& error) {
                    static bool told = false;
                    if (!told) { dbg("%s; skipped (freed with its context)\n", error.what()); told = true; }
                    return;
                }
                glDeleteTextures(1, &id);
            }
        }

        static void destroyInCurrentContext(Texture* texture) {
            if (!texture) { return; }
            if (texture->id) { glDeleteTextures(1, &texture->id); }
            texture->id = 0;
            delete texture;
        }

        // GL_TEXTURE_MAG_FILTER accepts only NEAREST or LINEAR.
        static GLint magFilter(Filter filter) {
            return (filter == Filter::Nearest || filter == Filter::NearestMipmapNearest ||
                    filter == Filter::NearestMipmapBilinear) ? GL_NEAREST : GL_LINEAR;
        }

        static bool usesMipmaps(Filter filter) {
            switch (filter) {
                case Filter::NearestMipmapNearest:
                case Filter::BilinearMipmapNearest:
                case Filter::NearestMipmapBilinear:
                case Filter::Trilinear:
                    return true;
                default:
                    return false;
            }
        }

        inline void bind(GLuint unit = 0) {
            if (CommandBuffer* cmd = CommandBuffer::Active()) {
                cmd->bindTexture2D(unit, id);
                return;
            }
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, id);
        }

        void unbind(GLuint unit = 0) {
            glActiveTexture(GL_TEXTURE0 + unit);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        // Replace the pixels without replacing the texture object. Camera/video
        // sources use this once per frame; preserving the object keeps sampler
        // bindings and driver allocation churn out of the hot path.
        void update(const unsigned char* pixels) {

            if (!pixels || !id || width == 0 || height == 0) { return; }

            GLenum format = GL_RED;
            if (channels == 3) { format = GL_RGB; }
            else if (channels == 4) { format = GL_RGBA; }

            GLint previousUnpackAlignment = 4;
            GLint previousActiveTexture = 0;
            GLint previousTextureBinding = 0;
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousUnpackAlignment);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActiveTexture);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTextureBinding);

            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, id);
            glTexSubImage2D(
                GL_TEXTURE_2D, 0, 0, 0,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height),
                format, GL_UNSIGNED_BYTE, pixels
            );

            if (usesMipmaps(filter)) { glGenerateMipmap(GL_TEXTURE_2D); }

            glPixelStorei(GL_UNPACK_ALIGNMENT, previousUnpackAlignment);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTextureBinding));
            glActiveTexture(static_cast<GLenum>(previousActiveTexture));
        }

        // Half-precision counterpart of update(): width*height*4 floats.
        void update(const float* pixels) {

            if (!pixels || !id || width == 0 || height == 0 || precision != Precision::Half) { return; }

            GLint previousUnpackAlignment = 4;
            GLint previousActiveTexture = 0;
            GLint previousTextureBinding = 0;
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousUnpackAlignment);
            glGetIntegerv(GL_ACTIVE_TEXTURE, &previousActiveTexture);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTextureBinding);

            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, id);
            glTexSubImage2D(
                GL_TEXTURE_2D, 0, 0, 0,
                static_cast<GLsizei>(width),
                static_cast<GLsizei>(height),
                GL_RGBA, GL_FLOAT, pixels
            );

            if (usesMipmaps(filter)) { glGenerateMipmap(GL_TEXTURE_2D); }

            glPixelStorei(GL_UNPACK_ALIGNMENT, previousUnpackAlignment);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTextureBinding));
            glActiveTexture(static_cast<GLenum>(previousActiveTexture));
        }
    };
};
