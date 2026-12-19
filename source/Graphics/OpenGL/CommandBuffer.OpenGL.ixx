module;

#include <array>
#include <cstdint>
#include <vector>
#include <glew/glew.h>

export module Rev.Graphics.CommandBuffer;

export namespace Rev::Graphics {

    // Software command buffer for the OpenGL backend.
    // Canvas sets Active() during beginFrame() so all resource bind() calls and
    // Canvas draw/state verbs record into a flat POD command stream. Redundant
    // IDs and state changes are guarded and elided at record time so the buffer
    // is already condensed when execute() replays it.
    struct CommandBuffer {

        static constexpr size_t MaxUboSlots = 8;
        static constexpr size_t MaxTextureUnits = 8;
        static constexpr GLuint Unset = ~GLuint(0);

        struct Command {

            enum class Type : uint8_t {
                BindPipeline,
                BindVao,
                BindUbo,
                ActiveTexture,
                BindTexture2D,
                BindTextureBuffer,
                ColorWrite,
                StencilWrite,
                StencilFunc,
                StencilOp,
                StencilClear,
                DepthTest,
                DepthWrite,
                DepthBias,
                ClearDepth,
                DrawArrays,
                DrawArraysInstanced
            };

            Type type;

            union {
                struct { GLuint id; } pipeline;
                struct { GLuint vao; } vao;
                struct { GLuint slot; GLuint id; } ubo;
                struct { GLuint unit; GLuint id; } tex;
                struct { bool enable; } toggle;
                struct { GLint ref; } stencilFunc;
                struct { GLenum dppass; } stencilOp;
                struct { GLint value; } stencilClear;
                struct { float factor; float units; } depthBias;
                struct { GLenum topology; GLint start; GLsizei count; GLsizei instances; } draw;
            };
        };

        struct StateCache {
            GLuint program = Unset;
            GLuint vao = Unset;
            GLuint activeTexUnit = Unset;
            std::array<GLuint, MaxUboSlots> ubo;
            std::array<GLuint, MaxTextureUnits> tex2D;
            std::array<GLuint, MaxTextureUnits> texBuf;
            int8_t colorWrite = -1;
            int8_t stencilWrite = -1;
            int8_t depthTest = -1;
            int8_t depthWrite = -1;
            bool stencilFuncValid = false;
            GLint stencilFuncRef = 0;
            bool stencilOpValid = false;
            GLenum stencilOpPass = GL_KEEP;
            bool depthBiasValid = false;
            float biasFactor = 0.0f;
            float biasUnits = 0.0f;

            inline void reset() noexcept {
                program = Unset;
                vao = Unset;
                activeTexUnit = Unset;
                ubo.fill(Unset);
                tex2D.fill(Unset);
                texBuf.fill(Unset);
                colorWrite = -1;
                stencilWrite = -1;
                depthTest = -1;
                depthWrite = -1;
                stencilFuncValid = false;
                stencilFuncRef = 0;
                stencilOpValid = false;
                stencilOpPass = GL_KEEP;
                depthBiasValid = false;
                biasFactor = 0.0f;
                biasUnits = 0.0f;
            }
        };

        struct Stats {
            size_t recorded = 0;
            size_t elided = 0;
            size_t draws = 0;
        };

        std::vector<Command> commands;
        StateCache state;
        bool recording = false;
        Stats stats{};

        inline static thread_local CommandBuffer* active = nullptr;

        inline static CommandBuffer*& Active() noexcept {
            return active;
        }

        inline void begin() {
            commands.clear();
            state.reset();
            stats = {};
            recording = true;
            active = this;
        }

        inline void end() {
            if (active == this) {
                active = nullptr;
            }
            recording = false;
            stats.recorded = commands.size();
        }

        // Inline recording verbs (guard & early-return when already bound)
        //--------------------------------------------------

        inline void bindPipeline(GLuint program) {
            if (state.program == program) { ++stats.elided; return; }
            state.program = program;
            Command cmd{ .type = Command::Type::BindPipeline };
            cmd.pipeline.id = program;
            commands.push_back(cmd);
        }

        inline void bindVao(GLuint vao) {
            if (state.vao == vao) { ++stats.elided; return; }
            state.vao = vao;
            Command cmd{ .type = Command::Type::BindVao };
            cmd.vao.vao = vao;
            commands.push_back(cmd);
        }

        inline void bindUbo(GLuint slot, GLuint bufferId) {
            if (slot < MaxUboSlots) {
                if (state.ubo[slot] == bufferId) { ++stats.elided; return; }
                state.ubo[slot] = bufferId;
            }
            Command cmd{ .type = Command::Type::BindUbo };
            cmd.ubo = { slot, bufferId };
            commands.push_back(cmd);
        }

        inline void bindTexture2D(GLuint unit, GLuint texId) {
            if (unit < MaxTextureUnits) {
                if (state.tex2D[unit] == texId) { ++stats.elided; return; }
                state.tex2D[unit] = texId;
            }
            if (state.activeTexUnit != unit) {
                state.activeTexUnit = unit;
                Command act{ .type = Command::Type::ActiveTexture };
                act.tex.unit = unit;
                commands.push_back(act);
            }
            Command cmd{ .type = Command::Type::BindTexture2D };
            cmd.tex = { unit, texId };
            commands.push_back(cmd);
        }

        inline void bindTextureBuffer(GLuint unit, GLuint texId) {
            if (unit < MaxTextureUnits) {
                if (state.texBuf[unit] == texId) { ++stats.elided; return; }
                state.texBuf[unit] = texId;
            }
            if (state.activeTexUnit != unit) {
                state.activeTexUnit = unit;
                Command act{ .type = Command::Type::ActiveTexture };
                act.tex.unit = unit;
                commands.push_back(act);
            }
            Command cmd{ .type = Command::Type::BindTextureBuffer };
            cmd.tex = { unit, texId };
            commands.push_back(cmd);
        }

        inline void colorWrite(bool enable) {
            const int8_t next = enable ? 1 : 0;
            if (state.colorWrite == next) { ++stats.elided; return; }
            state.colorWrite = next;
            Command cmd{ .type = Command::Type::ColorWrite };
            cmd.toggle.enable = enable;
            commands.push_back(cmd);
        }

        inline void stencilWrite(bool enable) {
            const int8_t next = enable ? 1 : 0;
            if (state.stencilWrite == next) { ++stats.elided; return; }
            state.stencilWrite = next;
            Command cmd{ .type = Command::Type::StencilWrite };
            cmd.toggle.enable = enable;
            commands.push_back(cmd);
        }

        inline void stencilFunc(GLint ref) {
            if (state.stencilFuncValid && state.stencilFuncRef == ref) { ++stats.elided; return; }
            state.stencilFuncValid = true;
            state.stencilFuncRef = ref;
            Command cmd{ .type = Command::Type::StencilFunc };
            cmd.stencilFunc.ref = ref;
            commands.push_back(cmd);
        }

        inline void stencilOp(GLenum dppass) {
            if (state.stencilOpValid && state.stencilOpPass == dppass) { ++stats.elided; return; }
            state.stencilOpValid = true;
            state.stencilOpPass = dppass;
            Command cmd{ .type = Command::Type::StencilOp };
            cmd.stencilOp.dppass = dppass;
            commands.push_back(cmd);
        }

        inline void stencilClear(GLint value) {
            Command cmd{ .type = Command::Type::StencilClear };
            cmd.stencilClear.value = value;
            commands.push_back(cmd);
        }

        inline void depthTest(bool enable) {
            const int8_t next = enable ? 1 : 0;
            if (state.depthTest == next) { ++stats.elided; return; }
            state.depthTest = next;
            Command cmd{ .type = Command::Type::DepthTest };
            cmd.toggle.enable = enable;
            commands.push_back(cmd);
        }

        inline void depthWrite(bool enable) {
            const int8_t next = enable ? 1 : 0;
            if (state.depthWrite == next) { ++stats.elided; return; }
            state.depthWrite = next;
            Command cmd{ .type = Command::Type::DepthWrite };
            cmd.toggle.enable = enable;
            commands.push_back(cmd);
        }

        inline void depthBias(float factor, float units) {
            if (state.depthBiasValid && state.biasFactor == factor && state.biasUnits == units) {
                ++stats.elided;
                return;
            }
            state.depthBiasValid = true;
            state.biasFactor = factor;
            state.biasUnits = units;
            Command cmd{ .type = Command::Type::DepthBias };
            cmd.depthBias = { factor, units };
            commands.push_back(cmd);
        }

        inline void clearDepth() {
            Command cmd{ .type = Command::Type::ClearDepth };
            commands.push_back(cmd);
        }

        inline void drawArrays(GLenum topology, GLint start, GLsizei count) {
            if (count <= 0) { return; }
            Command cmd{ .type = Command::Type::DrawArrays };
            cmd.draw = { topology, start, count, 1 };
            commands.push_back(cmd);
            ++stats.draws;
        }

        inline void drawArraysInstanced(GLenum topology, GLint start, GLsizei count, GLsizei instances) {
            if (count <= 0 || instances <= 0) { return; }
            Command cmd{ .type = Command::Type::DrawArraysInstanced };
            cmd.draw = { topology, start, count, instances };
            commands.push_back(cmd);
            ++stats.draws;
        }

        // Tight linear replay of the already-compiled command stream (zero state tracking)
        //--------------------------------------------------

        void execute() const {
            for (const Command& cmd : commands) {
                switch (cmd.type) {

                    case Command::Type::BindPipeline:
                        glUseProgram(cmd.pipeline.id);
                        break;

                    case Command::Type::BindVao:
                        glBindVertexArray(cmd.vao.vao);
                        break;

                    case Command::Type::BindUbo:
                        glBindBufferBase(GL_UNIFORM_BUFFER, cmd.ubo.slot, cmd.ubo.id);
                        break;

                    case Command::Type::ActiveTexture:
                        glActiveTexture(GL_TEXTURE0 + cmd.tex.unit);
                        break;

                    case Command::Type::BindTexture2D:
                        glBindTexture(GL_TEXTURE_2D, cmd.tex.id);
                        break;

                    case Command::Type::BindTextureBuffer:
                        glBindTexture(GL_TEXTURE_BUFFER, cmd.tex.id);
                        break;

                    case Command::Type::ColorWrite: {
                        const GLboolean m = cmd.toggle.enable ? GL_TRUE : GL_FALSE;
                        glColorMask(m, m, m, m);
                        break;
                    }

                    case Command::Type::StencilWrite:
                        glStencilMask(cmd.toggle.enable ? 0xFF : 0x00);
                        break;

                    case Command::Type::StencilFunc:
                        glStencilFunc(GL_LEQUAL, cmd.stencilFunc.ref, 0xFF);
                        break;

                    case Command::Type::StencilOp:
                        glStencilOp(GL_KEEP, GL_KEEP, cmd.stencilOp.dppass);
                        break;

                    case Command::Type::StencilClear:
                        glClearStencil(cmd.stencilClear.value);
                        glClear(GL_STENCIL_BUFFER_BIT);
                        break;

                    case Command::Type::DepthTest:
                        if (cmd.toggle.enable) {
                            glEnable(GL_DEPTH_TEST);
                            glDepthFunc(GL_LEQUAL);
                        }
                        else {
                            glDisable(GL_DEPTH_TEST);
                        }
                        break;

                    case Command::Type::DepthWrite:
                        glDepthMask(cmd.toggle.enable ? GL_TRUE : GL_FALSE);
                        break;

                    case Command::Type::DepthBias:
                        if (cmd.depthBias.factor == 0.0f && cmd.depthBias.units == 0.0f) {
                            glDisable(GL_POLYGON_OFFSET_FILL);
                            glPolygonOffset(0.0f, 0.0f);
                        }
                        else {
                            glEnable(GL_POLYGON_OFFSET_FILL);
                            glPolygonOffset(cmd.depthBias.factor, cmd.depthBias.units);
                        }
                        break;

                    case Command::Type::ClearDepth:
                        glClearDepth(1.0);
                        glClear(GL_DEPTH_BUFFER_BIT);
                        break;

                    case Command::Type::DrawArrays:
                        glDrawArrays(cmd.draw.topology, cmd.draw.start, cmd.draw.count);
                        break;

                    case Command::Type::DrawArraysInstanced:
                        glDrawArraysInstanced(cmd.draw.topology, cmd.draw.start, cmd.draw.count, cmd.draw.instances);
                        break;
                }
            }
        }
    };
};