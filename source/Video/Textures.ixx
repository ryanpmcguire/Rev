module;

#include <dbg.hpp>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <vector>

export module Rev.Video.Textures;

import Rev.Video.Frame;
import Rev.Graphics.Texture;
import Rev.NativeWindow;

export namespace Rev::Video {

    // One stream's frames as textures in one graphics context: a ring the newest frame is
    // written into, so the texture being drawn is never the one being written.
    // Every member is touched only on the render thread that owns `context`.
    struct Textures {

        void* context = nullptr;                    // the graphics context the ring lives in
        size_t displays = 0;                        // displays in this context attached to the stream
        std::vector<Graphics::Texture*> ring;       // made on first use, at the frame's size
        size_t shown = 0;                           // index of the texture displays bind
        uint64_t uploadedRevision = 0;              // the frame revision ring[shown] holds

        // A ring of `inFlight` textures (at least one) in `context`, none made yet.
        static Textures* In(void* context, size_t inFlight) {
            Textures* textures = new Textures;
            textures->context = context;
            textures->ring.assign(inFlight > 0 ? inFlight : 1, nullptr);
            textures->shown = 0;
            return textures;
        }

        // The texture displays bind; nullptr before the first upload.
        Graphics::Texture* current() const { return ring[shown]; }

        // Writes the frame into the next texture of the ring and shows it, unless it is
        // already shown. Returns true when it uploaded. Rows must be tight (pitch = width x channels).
        bool show(const Frame& frame) {
            if (frame.revision == uploadedRevision) { return false; }

            try { NativeWindow::requireContext(context, "Video texture upload"); }
            catch (const std::exception& error) {
                dbg("[Video] texture upload skipped: %s", error.what());
                return false;
            }

            size_t next = (shown + 1) % ring.size();
            if (!ring[next]) {
                ring[next] = Graphics::Texture::createInCurrentContext(context, {
                    .data = frame.pixels,
                    .width = frame.description.width,
                    .height = frame.description.height,
                    .channels = frame.description.channels(),
                    .filter = Graphics::Texture::Filter::Trilinear
                });
            }
            else {
                ring[next]->update(frame.pixels);
            }
            shown = next;
            uploadedRevision = frame.revision;
            return true;
        }

        // Deletes the ring's textures; each makes its context current to delete itself.
        void destroy() {
            for (Graphics::Texture* texture : ring) {
                delete texture;
            }
            ring.assign(ring.size(), nullptr);
            uploadedRevision = 0;
        }
    };
}
