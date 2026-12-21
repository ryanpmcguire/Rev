module;

#include <vector>
#include <queue>
#include <algorithm>
#include <string>
#include <codecvt>
#include <locale>
#include <cstdio>
#include <typeinfo>
#include <dbg.hpp>

#include "WinEvent.hpp"

export module Rev.Window;

import Rev.Core.Pos;

import Rev.Element;
import Rev.Element.Box;
import Rev.Appearance;
import Rev.Element.Event;

import Rev.NativeWindow;
import Rev.InputHistory;
import Rev.Graphics.Canvas;

import Rev.Core.Resource;
import Rev.Core.Svg;
import Rev.Core.Probe; // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

export namespace Rev {

    using namespace Rev::Element;

    struct Window : public Rev::Element::Element {

        struct Details {

            struct Extent {
                int width = 0;
                int height = 0;
            };

            struct Size {
                int width = 640;
                int height = 480;
                Extent min = { 0, 0 };
                Extent max = { 1000, 1000 };
            };

            std::string name = "Hello World";
            Size size = {};

            // Optional window icon, supplied as an SVG resource (e.g.
            // File("./Logo.svg")). Rasterized to the OS icon sizes and applied in
            // unifiedConstructor. Empty (data == nullptr) leaves the default.
            Core::Resource icon = {};

            int x = 0, y = 0;

            float scale = 1.0f;

            bool decorated = true;
            bool resizable = true;
            bool borderless = false;
            bool fullscreen = false;
            bool embedded = false;

            // No OS title bar, but a native resizable frame (WS_THICKFRAME): the
            // frame is suppressed via WM_NCCALCSIZE and resize is driven by
            // WM_NCHITTEST, giving native resize/snap with a custom 1px look.
            bool nativeFrameless = false;

            bool closeButton = true;
            bool minimizeButton = true;
            bool maximizeButton = true;

            // Popup flags (see NativeWindow::Details). hidden: show later with
            // showNoActivate after placing with setRect.
            bool hidden = false;
            bool topmost = false;
            bool noActivate = false;
            bool clickThrough = false;

            // On deactivation, unwind the whole focus chain (fields commit through
            // onLoseFocus). False keeps focus window-local across window switches.
            bool releaseFocusOnDefocus = true;

            std::string display = "";

            NativeWindow::Size nativeSize() const {
                return {
                    size.width, size.height,
                    size.min.width, size.min.height,
                    size.max.width, size.max.height
                };
            }

            NativeWindow::Details nativeDetails() const {
                return {
                    .name = name,
                    .size = nativeSize(),
                    .decorated = decorated,
                    .resizable = resizable,
                    .borderless = borderless,
                    .fullscreen = fullscreen,
                    .closeButton = closeButton,
                    .minimizeButton = minimizeButton,
                    .maximizeButton = maximizeButton,
                    .nativeFrameless = nativeFrameless,
                    .hidden = hidden,
                    .topmost = topmost,
                    .noActivate = noActivate,
                    .clickThrough = clickThrough
                };
            }
        };

        // Persistent event
        Event event;

        // Native windowing
        NativeWindow* window = nullptr;
        Details details;

        // Rolling record of this window's input (~1 s); see InputHistory.ixx.
        InputHistory inputHistory;

        bool shouldClose = false;

        static NativeWindow::Relationship relationshipFor(
            Window* owner,
            const Details& details
        ) {
            if (!owner) {
                return NativeWindow::Relationship::Independent;
            }

            return details.embedded
                ? NativeWindow::Relationship::EmbeddedChild
                : NativeWindow::Relationship::OwnedTopLevel;
        }

        static void* nativeHandleFor(Window* owner) {
            return (
                owner && owner->window
                ? owner->window->handle
                : nullptr
            );
        }

        static std::vector<void*>* windowGroupFor(Window* owner) {
            return (
                owner && owner->shared
                ? owner->shared->windowGroup
                : nullptr
            );
        }

        void joinWindowGroup(std::vector<void*>* group) {

            if (!group) { return; }

            group->push_back(static_cast<void*>(this));

            if (shared) {
                shared->windowGroup = group;
            }
        }

        // A child of another Rev window is an owned top-level window by default.
        // Set Details::embedded=true when an actual WS_CHILD HWND is desired.
        Window(Window* owner, Details details) : Element(details.embedded ? owner : nullptr) {
            
            this->parent = details.embedded && owner
                ? owner
                : this;
            this->details = details;

            window = new NativeWindow(
                nativeHandleFor(owner),
                details.nativeDetails(),
                [this](WinEvent& event) { this->onEvent(event); },
                relationshipFor(owner, details)
            );

            this->unifiedConstructor();

            if (!details.embedded) {
                joinWindowGroup(windowGroupFor(owner));
            }
        }

        // With native window owner/parent. Uses Details::embedded to distinguish
        // an owned top-level window from a WS_CHILD window.
        Window(void* ownerOrParent, Details details) : Element() {

            this->details = details;

            window = new NativeWindow(
                ownerOrParent,
                details.nativeDetails(),
                [this](WinEvent& event) { this->onEvent(event); },
                details.embedded
                    ? NativeWindow::Relationship::EmbeddedChild
                    : NativeWindow::Relationship::OwnedTopLevel
            );

            this->parent = this;

            this->unifiedConstructor();
        }

        // Top-level window (same path as any other independent Rev window).
        // Register in application->windows, build UI as children of this.
        Window(std::vector<void*>& group, Details details) : Element() {

            this->parent = this;
            this->details = details;

            // Create native window
            window = new NativeWindow(
                nullptr,
                details.nativeDetails(),
                [this](WinEvent& event) { this->onEvent(event); },
                NativeWindow::Relationship::Independent
            );

            this->unifiedConstructor();

            joinWindowGroup(&group);
        }

        // Registered child of another top-level window. Owned top-level by
        // default; set Details::embedded=true for an actual WS_CHILD window.
        Window(std::vector<void*>& group, Window* owner, Details details) : Element() {

            this->parent = details.embedded && owner
                ? owner
                : this;
            this->details = details;

            window = new NativeWindow(
                nativeHandleFor(owner),
                details.nativeDetails(),
                [this](WinEvent& event) { this->onEvent(event); },
                relationshipFor(owner, details)
            );

            this->unifiedConstructor();

            if (!details.embedded) {
                joinWindowGroup(&group);
            }
        }

        void unifiedConstructor() {

            shared = new Shared();
            shared->event = &event;

            // Canvas
            //--------------------------------------------------

            shared->canvas = new Graphics::Canvas(window);
            shared->showContextMenu = [this](const std::vector<std::wstring>& labels) -> unsigned {
                return window ? window->contextMenu(labels) : 0u;
            };
            event.canvas = shared->canvas;

            // Children
            //--------------------------------------------------

            // Window movement and resizing are now handled natively by the OS
            // (see NativeWindow WM_NCCALCSIZE / WM_NCHITTEST for the frameless
            // mode). The old manual screen-space drag bar has been removed.

            // Follow guidelines supplied by details
            //--------------------------------------------------

            if (!details.display.empty()) {

                std::vector<NativeWindow::Display> displays =
                    NativeWindow::getDisplays();

                for (NativeWindow::Display& display : displays) {

                    if (display.friendlyName.find(details.display)
                        == std::wstring::npos)
                    {
                        continue;
                    }

                    setRect(
                        display.x,
                        display.y,
                        display.w,
                        display.h
                    );

                    break;
                }
            }

            if (window) {

                details.scale = window->scale;
                details.size.width = (int)(window->size.w / window->scale);
                details.size.height = (int)(window->size.h / window->scale);

                if (shared && shared->canvas) {
                    shared->canvas->flags.resize = true;
                }
            }

            applyIcon();
        }

        // Rasterize the optional Details::icon SVG at the OS icon sizes and hand
        // the raw pixels to the native window. Done at this layer (not in
        // NativeWindow) because SVG rasterization lives above the native layer.
        void applyIcon() {

            if (!window) { return; }
            if (!details.icon.data || details.icon.size == 0) { return; }

            // Title-bar (small) and alt-tab/taskbar (big) icons, each rasterized
            // at its native size for crispness rather than scaling one bitmap.
            Core::Svg::Bitmap iconBig   = Core::Svg::rasterize(details.icon, 32, 32);
            Core::Svg::Bitmap iconSmall = Core::Svg::rasterize(details.icon, 16, 16);

            if (iconBig.data) {
                window->setIcon(iconBig.data, (int)iconBig.width, (int)iconBig.height, true);
                delete[] iconBig.data;
            }

            if (iconSmall.data) {
                window->setIcon(iconSmall.data, (int)iconSmall.width, (int)iconSmall.height, false);
                delete[] iconSmall.data;
            }
        }

        // Destroy
        ~Window() {

            if (window) {
                window->tryMakeContextCurrent();
            }

            if (shared && shared->windowGroup) {

                std::vector<void*>& group = *shared->windowGroup;
                void* handle = static_cast<void*>(this);

                if (std::find(group.begin(), group.end(), handle) != group.end()) {

                    group.erase(
                        std::remove(group.begin(), group.end(), handle),
                        group.end()
                    );
                }
            }

            // Destroy the element subtree while shared is still valid.
            // ~Window runs before ~Element; without this, ~Element would
            // touch shared->dirty after shared is deleted below.
            std::vector<Element*> childrenCopy = children;

            for (Element* child : childrenCopy) {
                if (child) { delete child; }
            }

            children.clear();
            parent = nullptr;

            if (shared) {
                delete shared->canvas;
                shared->canvas = nullptr;

                delete shared;
                shared = nullptr;
            }

            delete window;
            window = nullptr;
        }

        // Layout
        //--------------------------------------------------

        // Pre-constructed queues of all children
        std::vector<Element*> topDown;
        std::vector<Element*> bottomUp;

        // Calculate top-down call order
        void calcTopDownQueue(Element* element) {

            topDown.push_back(element);

            if (element != this && element->resolved.hidden) {
                return;
            }
        
            for (Element* child : element->children) {
                calcTopDownQueue(child);
            }
        }

        // Calculate bottom-up call order
        void calcBottomUpQueue(Element* element) {

            if (element == this || !element->resolved.hidden) {

                for (Element* child : element->children) {
                    calcBottomUpQueue(child);
                }
            }

            bottomUp.push_back(element);
        }

        // Calculate top-down / bottom-up call orders
        void calculateQueues() {

            topDown.clear(); bottomUp.clear();
            this->calcTopDownQueue(this);
            this->calcBottomUpQueue(this);
        }

        // Top-level only
        void calcFlexLayouts() {

            Probe::flexLayout(); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

            for (Element* element : topDown) { element->resetResolved(); }

            this->cascadeStyle();
            this->calculateQueues();

            // Resolve minima, then maxima, then layout
            for (Element* element : bottomUp) { element->resolveMinima(); }
            for (Element* element : topDown) { element->resolveMaxima(); }

            for (Element* element : bottomUp) { element->resolveLayout(); }
            for (Element* element : topDown) { element->resolveDims(); }

            for (Element* element: topDown) { element->resolveRects(); }
        }

        // Calculate draw order
        //--------------------------------------------------

        std::vector<Element*> drawList;
        std::queue<Element*> deferred;

        void recurseDrawList(Element* current) {

            for (Element* elem : current->children) {

                if (elem->resolved.hidden) {
                    continue;
                }

                if (elem->resolved.depth > current->resolved.depth) {
                    drawList.push_back(elem);
                    recurseDrawList(elem);
                    continue;
                }

                deferred.push(elem);
            }

            while (!deferred.empty()) {

                Element* elem = deferred.front();

                if (elem->resolved.hidden) {
                    deferred.pop();
                    continue;
                }

                if (elem->resolved.depth > current->resolved.depth) {
                    deferred.pop();
                    drawList.push_back(elem);
                    recurseDrawList(elem);
                    continue;
                }

                break;
            }
        }

        void calcDrawList() {

            drawList.clear();
            deferred = std::queue<Element*>();

            recurseDrawList(this);

            // Flush any elements still in the deferred queue.  These are
            // children whose `depth` (= ancestor depth + 1 − zIndex) never
            // exceeded the depth of any ancestor on the unwind path — which
            // happens whenever zIndex is large relative to the element's
            // nesting depth (e.g. a dropdown menu with zIndex = +500 sitting
            // one or two levels deep).  Without this flush they'd silently
            // vanish from the draw tree.  Appending to drawList here paints
            // them LAST, which is exactly what a high-zIndex element wants.
            while (!deferred.empty()) {
                Element* elem = deferred.front();
                deferred.pop();

                if (elem->resolved.hidden) {
                    continue;
                }

                drawList.push_back(elem);
                recurseDrawList(elem);
            }
        }

        // Draw
        //--------------------------------------------------

        void computeStyle(Event& e) override {
            this->style->size = {
                .width = Px(details.size.width),
                .height = Px(details.size.height)
            };
            Element::computeStyle(e);
        }

        void refresh(Event& e) override {
            this->dirty.draw = true;
            Probe::refreshReached(); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
            requestNextFrame();
        }

        void requestNextFrame() {
            if (window) { window->requestFrame(); }
        }

        // Non-style animation clients (transports, meters, playheads) may opt
        // into a frame pump without manufacturing a CSS transition.
        bool continuousFrames = false;

        void computeStyleTopDown(Event& e, Element* element) {

            element->computeStyle(e);

            if (element != this && element->resolved.hidden) {
                return;
            }

            for (Element* child : element->children) {
                this->computeStyleTopDown(e, child);
            }
        }

        void computeChildrenTopDown(Event& e, Element* parent) {

            for (Element* child : parent->children) {

                if (child->resolved.hidden) {
                    continue;
                }
                
                child->computeChildren(e);

                this->computeChildrenTopDown(e, child);
            }
        }

        long verifyFrame = 0; // VERIFIER (debug): primitives queue
        Core::RevisionObserver primitivesObs;

        void draw(Event& e) override {

            //dbg("Drawing");

            Graphics::Canvas& canvas = *shared->canvas;
            canvas.beginFrame();
            Probe::frame(); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

            // Reset before
            event.resetBeforeDispatch();
            // Everything refreshed since the last frame needs its primitives
            // recomputed. Clear dirty.draw as we drain so subsequent refreshes
            // (including on replay frames that skip element->draw) are never gated out.
            for (Element* element : shared->dirty.refresh) {
                element->dirty.draw = false;
                shared->dirty.primitives.push_back(element);
            }
            shared->dirty.refresh.clear();
            shared->stencilStack.clear();

            this->computeChildrenTopDown(e, this);

            this->calculateQueues();

            // Compute styles before resolving
            //--------------------------------------------------

            this->computeStyleTopDown(e, this);

            this->dirty.draw = false;

            // Cascade inherited state (hidden / disabled / depth / opacity) BEFORE
            // resolving styles, so applies.disabled variants match this frame's
            // effective state. Cascading only inside the layout pass is not enough:
            // a disabled toggle is pure paint (raises no layoutDirty), so its
            // resolved.disabled would never recompute and the *Disabled styles
            // would never (un)apply. A flip here marks styles dirty, which pushes
            // the element into the restyle list resolved just below.
            this->cascadeStyle();

            // Resolve own style, then any that are explicitly marked
            this->resolveStyle(e);
            for (Element* element : shared->dirty.restyle) { element->resolveStyle(e); }
            shared->dirty.restyle.clear();

            // Animate transitions
            //--------------------------------------------------

            std::vector<Element*>& animate = shared->dirty.animate;

            for (Element* element : animate) { element->animate(e); }

            // Remove elements that no longer have any transitions
            animate.erase(
                std::remove_if(animate.begin(), animate.end(),
                    [](Element* element) { return element->transitions.empty(); }
                ),
                animate.end()
            );

            if (!animate.empty()) {
                Probe::frameRequested("animate"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                requestNextFrame();

                // Keep animating elements queued for computePrimitives on replay
                // frames (even when Element::draw is skipped), and relayout only
                // while a layout-affecting transition is live.
                for (Element* element : animate) {
                    shared->dirty.primitives.push_back(element);
                    if (element->animatesLayout) {
                        shared->layoutDirty = true;
                        Probe::layoutDirty(Probe::Site::AnimatesLayout); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
                    }
                }
            }

            // Visibility and layout
            //--------------------------------------------------
            // Skip the entire flex pipeline when nothing this frame could have
            // changed geometry; last frame's resolved rects/sizes are reused.

            // Refreshes raised during this frame (restyle, animate) join the queue.
            std::vector<Element*>& primitives = shared->dirty.primitives;
            for (Element* element : shared->dirty.refresh) {
                element->dirty.draw = false;
                primitives.push_back(element);
            }
            shared->dirty.refresh.clear();
            this->dirty.draw = false;

            bool relaid = shared->layoutDirty;
            if (shared->layoutDirty) {
                this->calcFlexLayouts();
                shared->layoutDirty = false;
            }

            if (relaid) {
                // Rects may have moved anywhere: the full walk.
                for (Element* element : topDown) {

                    if (element->resolved.hidden) { continue; }

                    element->dirty.draw = false;
                    element->computePrimitives(e);
                    if (element->draws == 0) { element->draws = 1; }
                }
                Probe::primitivesPass(true, long(topDown.size())); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis
            }
            else {
                // Only the queued elements. Duplicates are skipped by the
                // per-element gates. Indexed: a refresh raised inside
                // computePrimitives goes to dirty.refresh, not this list.
                for (size_t i = 0; i < primitives.size(); i++) {

                    Element* element = primitives[i];
                    if (element->resolved.hidden) { continue; }

                    element->dirty.draw = false;
                    element->computePrimitives(e);
                    if (element->draws == 0) { element->draws = 1; }
                }
                Probe::primitivesPass(false, long(primitives.size())); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

#ifndef NDEBUG
                // VERIFIER (debug): primitives queue. Every 60 frames, walk the
                // tree as well and name any element whose primitives rebuild
                // although it was not queued.
                verifyFrame++;
                if (verifyFrame % 60 == 0) {
                    for (Element* element : topDown) {

                        if (element->resolved.hidden) { continue; }
                        if (std::find(primitives.begin(), primitives.end(), element) != primitives.end()) { continue; }

                        long before = Probe::counters.textBuilt + Probe::counters.boxBuilt;
                        element->computePrimitives(e);
                        long after = Probe::counters.textBuilt + Probe::counters.boxBuilt;
                        if (after != before) {
                            std::printf("[PrimitivesVerify] stale, not queued: %s\n", Probe::label(element->name, typeid(*element).name()).c_str());
                        }
                    }
                    std::fflush(stdout);
                }
#endif
            }
            primitives.clear();

            // Draw all elements (re-record command buffer only when topology /
            // primitive set changed; otherwise blindly replay the compiled buffer)
            //--------------------------------------------------

            const bool canvasDirty = canvas.flags.record;
            const bool revDirty = primitivesObs.changed(shared->primitivesRev);
            const bool needRecord = canvasDirty || revDirty;

            if (needRecord) {

                canvas.beginRecord();

                std::vector<Element*>& stencilStack = shared->stencilStack;

                canvas.stencilReset(0);
                Probe::stencilClear(); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis

                this->calcDrawList();

                for (Element* element : drawList) {

                    // Ignore self and hidden elements
                    if (element == this) { continue; }

                    size_t size = stencilStack.size();
                    Element* back = size ? stencilStack.back() : nullptr;

                    // Ensure we don't run twice for the same element
                    if (back && back != this) {

                        // Every clip this element has left (nested Overflow::Hide
                        // boxes can end together), not only the innermost.
                        while (back && back != this && element->resolved.depth <= back->resolved.depth) {

                            // Pop back, get new size
                            stencilStack.pop_back();
                            size = stencilStack.size();
                            back = size ? stencilStack.back() : nullptr;
                            canvas.stencilSet(size);

                            // Either draw stencil or reset
                            if (back) { back->stencil(e); Probe::stencilDraw(); } // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                            else { canvas.stencilReset(0); Probe::stencilClear(); } // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                        }
                    }

                    // Do not draw hidden objects
                    if (element->resolved.hidden) { continue; }

                    element->draw(e);
                    Probe::drawCall(); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                }

                canvas.endRecord();

                if (canvas.commandBuffer) {
                    const auto& st = canvas.commandBuffer->stats;
                    std::printf(
                        "[CommandBuffer] re-recorded '%s' (%s%s): %zu cmds (%zu elided, %zu draws)\n",
                        details.name.c_str(),
                        canvasDirty ? "canvas" : "",
                        revDirty ? (canvasDirty ? "+primitivesRev" : "primitivesRev") : "",
                        st.recorded, st.elided, st.draws
                    );
                    std::fflush(stdout);
                }
            }

            canvas.draw();

            // Post-draw
            //--------------------------------------------------

            shared->canvas->endFrame();
            if (continuousFrames) {
                Probe::frameRequested("continuous"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                requestNextFrame();
            }
            if (this->dirty.draw) {
                Probe::frameRequested("endOfDraw"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                refresh(e);
            }
        }

        // Controlling window
        //--------------------------------------------------

        // Show and focus this top-level window.
        void show() {
            if (window) { window->show(); }
        }

        void popUp() {
            show();
        }

        // Show without activation or focus (a Details::hidden window, placed
        // with setRect first). The owner keeps activation and keyboard.
        void showNoActivate() {
            if (window) { window->showNoActivate(); }
        }

        // Hold mouse capture with no button down: every mouse message on the
        // desktop reaches this window's normal dispatch (root mouseDown/Up/Move
        // run for every message; e.mouse.screenPos is the screen position, and
        // e.mouse.pos lies outside the root when the pointer is outside). Ends
        // with releaseHeldCapture, or when the OS takes it: onHeldCaptureLost.
        void holdCapture() {
            if (window) { window->holdCapture(); }
        }

        void releaseHeldCapture() {
            if (window) { window->releaseHeldCapture(); }
        }

        bool holdsCapture() const {
            return window && window->heldCapture;
        }

        // Hide (iconify) window
        void minimize() {

        }

        void maximize() {
            
        }

        void setSize(int width, int height) {
            this->window->setSize(width, height);
        }

        // Cap this window's paint rate (0 = unlimited, the default). Requests
        // sooner than 1/hz after the last paint coalesce into one deferred frame.
        // Windows only; Linux and macOS store the value and do not cap.
        void setMaxFrameRate(int hz) {
            if (window) { window->setMaxFrameRate(hz); }
        }

        void setPos(int x, int y) {

            details.x = x;
            details.y = y;

            window->setPos(x, y);
        }

        void setTitle(const std::string& title) {

            details.name = title;

            if (window) {
                window->setTitle(title);
            }
        }

        void setRect(int x, int y, int w, int h) {

            details.x = x;
            details.y = y;

            details.size.width = w;
            details.size.height = h;

            window->setRect(x, y, w, h);
        }

        // Convert an absolute screen coordinate (physical px, as supplied by the
        // native layer) into window-local logical coordinates.
        //
        // The origin we subtract is the *client* area's top-left in screen space,
        // queried live from the OS via getClientPos() — NOT the cached details.x/y.
        // details.x/y is written from WM_MOVE (client origin) but also from setPos
        // (window origin, incl. frame), so it has two meanings and goes stale; a
        // hit-test built on it is off by the window's screen position, which only
        // happens to cancel out near (0,0). The live client origin is authoritative
        // everywhere on the desktop and across monitors.
        Pos screenToLocal(float screenX, float screenY) const {

            float s = (window && window->scale != 0.0f) ? window->scale : 1.0f;

            int ox = 0, oy = 0;
            if (window) { window->getClientPos(ox, oy); }

            return {
                (screenX - float(ox)) / s,
                (screenY - float(oy)) / s
            };
        }

        // Responding to window events
        //--------------------------------------------------

        static void markHitChain(Element* element) {

            for (Element* chain = element; chain; chain = chain->parent) {

                chain->targetFlags.hit = true;

                if (chain->parent == chain) { break; }
            }
        }

        // Mark hit targets. Uses draw order when available so interceptHits can
        // block pointer hits on elements painted underneath.
        void setTargets(Event& e) {

            // Process callbacks can replace a subtree between input and paint.
            // Rebuild before dereferencing any cached element pointers.
            calculateQueues();

            for (Element* element : topDown) {
                element->targetFlags.hit = false;
            }

            if (!topDown.empty()) {
                calcDrawList();
            }

            if (drawList.empty()) {

                for (Element* element : bottomUp) {

                    Element& elem = *element;

                    if (elem.resolved.hidden) { continue; }
                    if (elem.contains(e.mouse.pos)) { markHitChain(element); }
                }

                return;
            }

            int blockBefore = -1;

            for (size_t i = 0; i < drawList.size(); i++) {

                Element& elem = *drawList[i];

                if (elem.resolved.hidden) { continue; }
                if (!elem.contains(e.mouse.pos)) { continue; }

                if (elem.interceptHits && (int)i > blockBefore) {
                    blockBefore = (int)i;
                }
            }

            for (size_t i = 0; i < drawList.size(); i++) {

                if (blockBefore >= 0 && (int)i < blockBefore) { continue; }

                Element& elem = *drawList[i];

                if (elem.resolved.hidden) { continue; }
                if (!elem.contains(e.mouse.pos)) { continue; }

                markHitChain(drawList[i]);
            }
        }

        virtual void onEvent(WinEvent& event) {

            if (event.subject) {
                window = (NativeWindow*)event.subject;
            }

            this->event.inputHistory = &inputHistory;
            recordInput(event);

            switch (event.type) {

                case (WinEvent::Create): { this->onOpen(); break; }
                case (WinEvent::Destroy): { this->shouldClose = true; break; }
                case (WinEvent::Close): {
                    this->onClose(event.rejected);

                    if (!event.rejected) {
                        this->shouldClose = true;
                    }

                    break;
                }

                case (WinEvent::Focus): { this->onFocus(); break; }
                case (WinEvent::Defocus): {
                    // Releases now go to another window, so drop held buttons here
                    // (not in the overridable onDefocus) before the callback runs.
                    this->event.keyboard.releaseAll();
                    this->event.mouse.lb.release();
                    this->event.mouse.mb.release();
                    this->event.mouse.rb.release();
                    if (details.releaseFocusOnDefocus) {
                        // Deepest first, so each loseFocus finds no focused child
                        // (its own recursion would skip children still flagged hit).
                        auto release = [this](auto& self, Element& el) -> void {
                            for (Element* pChild : el.children) {
                                if (pChild->targetFlags.focus) { self(self, *pChild); }
                            }
                            this->event.propagate = true;
                            el.loseFocus(this->event);
                        };
                        for (Element* pChild : this->children) {
                            if (pChild->targetFlags.focus) { release(release, *pChild); }
                        }
                    }
                    this->onDefocus();
                    break;
                }

                case (WinEvent::Move): { this->onMove(event.c, event.d); break; }
                case (WinEvent::Resize): { this->onResize(event.c, event.d); break; }
                case (WinEvent::Maximize): { this->onMaximize(); break; }
                case (WinEvent::Minimize): { this->onMinimize(); break; }
                case (WinEvent::Restore): { this->onRestore(); break; }
                case (WinEvent::Scale): { this->onScale(window->scale); break; }

                case (WinEvent::Paint): { this->draw(this->event); break; }

                case (WinEvent::MouseMove): { this->event.inputUs = event.inputUs; this->onCursorPos(event.c, event.d); break; }
                case (WinEvent::MouseButton): { this->event.inputUs = event.inputUs; this->onMouseButton(event.a, event.b, event.c, event.d); break; }
                case (WinEvent::MouseWheel): { this->event.inputUs = event.inputUs; this->onMouseWheel(event.c, event.d); break; }
                case (WinEvent::CaptureLost): { this->onCaptureLost(); break; }

                case (WinEvent::Keyboard): { this->event.inputUs = event.inputUs; this->onKeyboard(event.a, event.b); break; }
                case (WinEvent::Character): { this->onCharacter(event.a); break; }
                case (WinEvent::FileDrop): { this->onFileDropped(event); break; }
                case (WinEvent::ContextMenu): { this->onContextMenuRequest(event); break; }
                case (WinEvent::HeldCaptureLost): { this->onHeldCaptureLost(); break; }
                case (WinEvent::Null):
                case (WinEvent::Clear): { break; }
            }
        }

        // Input history: append what the OS reported, before dispatch, so the
        // handler of this input already sees it as the newest record. Modifiers
        // are those held before this input applies. Records only; dispatch is
        // unchanged.
        void recordInput(const WinEvent& e) {

            InputRecord r;
            r.inputUs = e.inputUs;
            r.modifiers =
                (this->event.keyboard.ctrl ? InputRecord::Ctrl : 0) |
                (this->event.keyboard.shift ? InputRecord::Shift : 0) |
                (this->event.keyboard.alt ? InputRecord::Alt : 0);

            switch (e.type) {

                case (WinEvent::MouseMove): {

                    if (const auto* folded = static_cast<const WinMovePoints*>(e.data)) {
                        for (size_t i = 0; i < folded->count; ++i) {
                            const WinMovePoint& p = folded->points[i];
                            InputRecord m = r;
                            Pos local = screenToLocal(float(p.x), float(p.y));
                            m.x = local.x; m.y = local.y;
                            m.inputUs = p.inputUs;
                            inputHistory.record(m);
                        }
                    }

                    Pos local = screenToLocal(float(e.c), float(e.d));
                    r.x = local.x; r.y = local.y;
                    inputHistory.record(r);
                    break;
                }

                case (WinEvent::MouseButton): {
                    r.kind = e.b ? InputRecord::Kind::ButtonDown : InputRecord::Kind::ButtonUp;
                    r.code = static_cast<int32_t>(e.a);
                    Pos local = screenToLocal(float(e.c), float(e.d));
                    r.x = local.x; r.y = local.y;
                    inputHistory.record(r);
                    break;
                }

                case (WinEvent::MouseWheel): {
                    r.kind = InputRecord::Kind::Wheel;
                    r.x = this->event.mouse.pos.x; r.y = this->event.mouse.pos.y;
                    r.wheelX = float(e.c); r.wheelY = float(e.d);
                    inputHistory.record(r);
                    break;
                }

                case (WinEvent::Keyboard): {
                    r.kind = e.b ? InputRecord::Kind::KeyDown : InputRecord::Kind::KeyUp;
                    r.code = static_cast<int32_t>(e.a);
                    r.x = this->event.mouse.pos.x; r.y = this->event.mouse.pos.y;
                    inputHistory.record(r);
                    break;
                }

                default: { break; }
            }
        }

        // File drop (self-contained: own hit test, own Event copy; touches no
        // targetFlags and no input state of this->event)
        //--------------------------------------------------

        // The topmost visible element under pos, then its ancestors; deepest
        // first. Same sources as setTargets (drawList, else bottomUp), hidden
        // skipped. Rebuilt from the live tree on every drop, never cached.
        std::vector<Element*> fileHitChain(Pos pos) {

            std::vector<Element*> chain;

            calculateQueues();
            if (!topDown.empty()) { calcDrawList(); }

            Element* top = nullptr;

            if (drawList.empty()) {
                for (Element* element : bottomUp) {
                    if (element->resolved.hidden) { continue; }
                    if (element->contains(pos)) { top = element; break; }
                }
            }

            for (Element* element : drawList) {

                Element& elem = *element;

                if (elem.resolved.hidden) { continue; }
                if (!elem.contains(pos)) { continue; }

                top = element; // later in drawList = painted above
            }

            for (Element* e = top; e; e = e->parent) {
                chain.push_back(e);
                if (e->parent == e) { break; }
            }

            if (chain.empty() || chain.back() != this) { chain.push_back(this); }

            return chain;
        }

        void onFileDropped(WinEvent& winEvent) {

            if (!winEvent.data) { return; }

            Event drop = this->event;
            drop.file.paths = *static_cast<const std::vector<std::wstring>*>(winEvent.data);
            drop.file.pos = screenToLocal((float)winEvent.c, (float)winEvent.d);
            drop.propagate = true;

            for (Element* element : fileHitChain(drop.file.pos)) {
                element->fileDrop(drop);
                if (!drop.propagate) { break; }
            }

            refresh(this->event);
        }

        // Context menu request (self-contained like file drop: own Event copy,
        // the same hit chain, no targetFlags or input state touched). The
        // keyboard form targets the element under the cursor when the cursor is
        // inside this window, else this window alone.
        void onContextMenuRequest(WinEvent& winEvent) {

            Event request = this->event;
            request.menu.screenPos = { (float)winEvent.c, (float)winEvent.d };
            request.menu.pos = screenToLocal((float)winEvent.c, (float)winEvent.d);
            request.menu.keyboard = winEvent.a != 0;
            request.propagate = true;

            std::vector<Element*> chain;

            if (request.menu.keyboard && !this->contains(request.menu.pos)) {
                request.menu.pos = { 0, 0 };
                chain.push_back(this);
            }
            else {
                chain = fileHitChain(request.menu.pos);
            }

            for (Element* element : chain) {
                element->contextMenuRequested(request);
                if (!request.propagate) { break; }
            }

            refresh(this->event);
        }

        // Overridable callbacks
        //--------------------------------------------------

        // Held capture (holdCapture) was taken away by the OS or another window.
        virtual void onHeldCaptureLost() {
        }

        virtual void onOpen() {
            //dbg("[Window] Open");
        }

        virtual void onClose(bool& rejectClose) {
            rejectClose = false;
        }

        virtual void onMaximize() {
            //dbg("[Window] Maximize");
        }

        virtual void onMinimize() {
            //dbg("[Window] Minimize");
        }

        virtual void onRestore() {
            //dbg("[Window] Restore");
        }
        
        // When the window gains focus
        virtual void onFocus() {
            //dbg("[Window] Focus");
        }

        // When the window loses focus
        virtual void onDefocus() {
            //dbg("[Window] Defocus");
        }

        // When the window changes position
        virtual void onMove(int x, int y) {

            //dbg("[Window] Move: %i, %i", x, y);

            this->details.x = x;
            this->details.y = y;
        }

        // When the window is resized
        virtual void onResize(int width, int height) {

            //dbg("[Window] Resize: %i, %i", width, height);

            details.size.width = width / window->scale;
            details.size.height = height / window->scale;

            if (!shared) { return; }
            if (!shared->canvas) { return; }

            shared->canvas->flags.resize = true;

            // The root box just changed size; the whole tree must re-resolve.
            shared->layoutDirty = true;
            Probe::layoutDirty(Probe::Site::Resize); // PROBE (temporary, 2026-11-23): remove after the hover-cascade diagnosis

            Probe::frameRequested("onResize"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
            this->refresh(event);
        }

        virtual void onScale(float scale) {

            //dbg("[Window] scale");

            details.scale = scale;

            details.size.width = window->size.w / scale;
            details.size.height = window->size.h / scale;
        }

        // Mouse/keyboard callbacks (window only)
        //--------------------------------------------------

        // When a mouse button is clicked or released
        void onMouseButton(int button, int action, int screenX, int screenY) {

            //dbg("[Window] mouseButton");

            // Native supplies absolute screen coordinates; store them and derive
            // the window-local logical position used for hit-testing/dispatch.
            event.mouse.screenPos = { float(screenX), float(screenY) };
            event.mouse.pos = screenToLocal(float(screenX), float(screenY));

            if (action == NativeWindow::ButtonAction::Press) { event.mouse.down = event.mouse.pos; }
            if (action == NativeWindow::ButtonAction::Release) { event.mouse.up = event.mouse.pos; }

            event.resetBeforeDispatch();
            event.id += 1;

            this->setTargets(event);

            switch (button) {
                case (NativeWindow::MouseButton::Left): { event.mouse.lb.set(action, event.mouse.pos); break; }
                case (NativeWindow::MouseButton::Right): { event.mouse.rb.set(action, event.mouse.pos); break; }
                case (NativeWindow::MouseButton::Middle): { event.mouse.mb.set(action, event.mouse.pos); break; }
            }

            switch (action) {
                case (NativeWindow::ButtonAction::Press): {
                    // A press outside this window's focused text releases it before
                    // dispatch, even if the hit element stops propagation.
                    if (shared && shared->focusedText && !shared->focusedText->targetFlags.hit) {
                        shared->focusedText->loseFocus(event);
                    }
                    this->mouseDown(event);
                    break;
                }
                case (NativeWindow::ButtonAction::Release): { this->mouseUp(event); break; }
            }

            Probe::frameRequested("onMouseButton"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
            this->refresh(event);

            if (event.causedRefresh) {
                this->refresh(event);
            }
        }

        // When the mouse moves. Native supplies absolute screen coordinates.
        void onCursorPos(float screenX, float screenY) {

            //dbg("CursorPos");

            event.mouse.screenPos = { screenX, screenY };
            event.mouse.pos = screenToLocal(screenX, screenY);
            event.mouse.diff = event.mouse.pos - event.mouse.down;
            event.resetBeforeDispatch();

            this->setTargets(event);

            // Dispatch mouse move
            this->mouseMove(event);

            window->setCursor(event.mouse.cursor);

            if (targetFlags.drag) {
                this->mouseDrag(event);
            }

            if (event.causedRefresh) {
                Probe::frameRequested("onCursorPos"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                this->refresh(event);
            }
        }

        // When mouse wheel or trackpad scrolls
        void onMouseWheel(float dx, float dy) {

            //dbg("[Window] mouseWheel: %f, %f", dx, dy);

            event.mouse.wheel = { dx, dy };
            event.resetBeforeDispatch();

            this->setTargets(event);

            this->mouseWheel(event);

            if (event.causedRefresh) {
                Probe::frameRequested("onMouseWheel"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                this->refresh(event);
            }
        }

        // When mouse capture is lost mid-drag (see NativeWindow WM_CAPTURECHANGED).
        // Synthesize a release so press/drag target flags don't get stuck on.
        void onCaptureLost() {

            event.mouse.lb.set(NativeWindow::ButtonAction::Release, event.mouse.pos);
            event.mouse.rb.set(NativeWindow::ButtonAction::Release, event.mouse.pos);

            event.resetBeforeDispatch();
            event.cancelled = true;
            this->setTargets(event);

            this->mouseUp(event);

            event.cancelled = false;
            Probe::frameRequested("onCaptureLost"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
            this->refresh(event);
        }

        // When a key is depressed or released
        void onKeyboard(int key, int action) {

            //dbg("[Window] Key %s", window->keyToString(key));

            NativeWindow::Key winKey = static_cast<NativeWindow::Key>(key);

            // Persistent button-state representation of Key
            switch (winKey) {

                case (NativeWindow::Key::Ctrl): { event.keyboard.ctrl.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Shift): { event.keyboard.shift.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Alt): { event.keyboard.alt.set(action, event.mouse.pos); break; }
                
                case (NativeWindow::Key::Left): { event.keyboard.arrows.left.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Right): { event.keyboard.arrows.right.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Up): { event.keyboard.arrows.up.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Down): { event.keyboard.arrows.down.set(action, event.mouse.pos); break; }

                case (NativeWindow::Key::Backspace): { event.keyboard.backspace.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Delete): { event.keyboard.del.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Escape): { event.keyboard.escape.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Tab): { event.keyboard.tab.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Space): { event.keyboard.space.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num0):
                case (NativeWindow::Key::Numpad0): { event.keyboard.num0.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num1):
                case (NativeWindow::Key::Numpad1): { event.keyboard.num1.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num2):
                case (NativeWindow::Key::Numpad2): { event.keyboard.num2.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num3):
                case (NativeWindow::Key::Numpad3): { event.keyboard.num3.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num4):
                case (NativeWindow::Key::Numpad4): { event.keyboard.num4.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num5):
                case (NativeWindow::Key::Numpad5): { event.keyboard.num5.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num6):
                case (NativeWindow::Key::Numpad6): { event.keyboard.num6.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num7):
                case (NativeWindow::Key::Numpad7): { event.keyboard.num7.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num8):
                case (NativeWindow::Key::Numpad8): { event.keyboard.num8.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Num9):
                case (NativeWindow::Key::Numpad9): { event.keyboard.num9.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::A): { event.keyboard.a.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::B): { event.keyboard.b.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::C): { event.keyboard.c.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::D): { event.keyboard.d.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::E): { event.keyboard.e.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::F): { event.keyboard.f.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::G): { event.keyboard.g.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::H): { event.keyboard.h.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::I): { event.keyboard.i.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::J): { event.keyboard.j.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::K): { event.keyboard.k.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::L): { event.keyboard.l.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::M): { event.keyboard.m.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::N): { event.keyboard.n.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::O): { event.keyboard.o.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::P): { event.keyboard.p.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Q): { event.keyboard.q.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::R): { event.keyboard.r.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::S): { event.keyboard.s.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::T): { event.keyboard.t.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::U): { event.keyboard.u.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::V): { event.keyboard.v.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::W): { event.keyboard.w.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::X): { event.keyboard.x.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Y): { event.keyboard.y.set(action, event.mouse.pos); break; }
                case (NativeWindow::Key::Z): { event.keyboard.z.set(action, event.mouse.pos); break; }

                case (NativeWindow::Key::Enter):
                case (NativeWindow::Key::NumpadEnter): { event.keyboard.enter.set(action, event.mouse.pos); break; }
                default: { break; }
            }

            // Clear textual represenation first
            event.keyboard.key = "";

            // Textual representation of Key.
            switch (winKey) {

                case (NativeWindow::Key::Ctrl): { event.keyboard.key = "ctrl"; break; }
                case (NativeWindow::Key::Shift): { event.keyboard.key = "shift"; break; }
                case (NativeWindow::Key::Alt): { event.keyboard.key = "alt"; break; }

                case (NativeWindow::Key::Left): { event.keyboard.key = "left"; break; }
                case (NativeWindow::Key::Right): { event.keyboard.key = "right"; break; }
                case (NativeWindow::Key::Up): { event.keyboard.key = "up"; break; }
                case (NativeWindow::Key::Down): { event.keyboard.key = "down"; break; }

                case (NativeWindow::Key::Backspace): { event.keyboard.key = "backspace"; break; }
                case (NativeWindow::Key::Delete): { event.keyboard.key = "delete"; break; }
                case (NativeWindow::Key::Escape): { event.keyboard.key = "escape"; break; }
                case (NativeWindow::Key::Tab): { event.keyboard.key = "tab"; break; }

                case (NativeWindow::Key::Home): { event.keyboard.key = "home"; break; }
                case (NativeWindow::Key::End): { event.keyboard.key = "end"; break; }
                case (NativeWindow::Key::PageUp): { event.keyboard.key = "pageup"; break; }
                case (NativeWindow::Key::PageDown): { event.keyboard.key = "pagedown"; break; }
                case (NativeWindow::Key::Insert): { event.keyboard.key = "insert"; break; }

                case (NativeWindow::Key::F1): { event.keyboard.key = "f1"; break; }
                case (NativeWindow::Key::F2): { event.keyboard.key = "f2"; break; }
                case (NativeWindow::Key::F3): { event.keyboard.key = "f3"; break; }
                case (NativeWindow::Key::F4): { event.keyboard.key = "f4"; break; }
                case (NativeWindow::Key::F5): { event.keyboard.key = "f5"; break; }
                case (NativeWindow::Key::F6): { event.keyboard.key = "f6"; break; }
                case (NativeWindow::Key::F7): { event.keyboard.key = "f7"; break; }
                case (NativeWindow::Key::F8): { event.keyboard.key = "f8"; break; }
                case (NativeWindow::Key::F9): { event.keyboard.key = "f9"; break; }
                case (NativeWindow::Key::F10): { event.keyboard.key = "f10"; break; }
                case (NativeWindow::Key::F11): { event.keyboard.key = "f11"; break; }
                case (NativeWindow::Key::F12): { event.keyboard.key = "f12"; break; }

                case (NativeWindow::Key::Minus):
                case (NativeWindow::Key::NumpadSub): { event.keyboard.key = "-"; break; }
                case (NativeWindow::Key::Equals): { event.keyboard.key = "="; break; }
                case (NativeWindow::Key::NumpadAdd): { event.keyboard.key = "+"; break; }
                case (NativeWindow::Key::NumpadMul): { event.keyboard.key = "*"; break; }
                case (NativeWindow::Key::Slash):
                case (NativeWindow::Key::NumpadDiv): { event.keyboard.key = "/"; break; }
                case (NativeWindow::Key::Period):
                case (NativeWindow::Key::NumpadDecimal): { event.keyboard.key = "."; break; }
                case (NativeWindow::Key::Comma): { event.keyboard.key = ","; break; }
                case (NativeWindow::Key::Semicolon): { event.keyboard.key = ";"; break; }
                case (NativeWindow::Key::Apostrophe): { event.keyboard.key = "'"; break; }
                case (NativeWindow::Key::Grave): { event.keyboard.key = "`"; break; }
                case (NativeWindow::Key::Backslash): { event.keyboard.key = "\\"; break; }
                case (NativeWindow::Key::LeftBracket): { event.keyboard.key = "["; break; }
                case (NativeWindow::Key::RightBracket): { event.keyboard.key = "]"; break; }

                case (NativeWindow::Key::Enter):
                case (NativeWindow::Key::NumpadEnter): { event.keyboard.key = "enter"; break; }

                case (NativeWindow::Key::Space): { event.keyboard.key = " "; break; }

                case (NativeWindow::Key::Num0):
                case (NativeWindow::Key::Numpad0): { event.keyboard.key = "0"; break; }
                case (NativeWindow::Key::Num1):
                case (NativeWindow::Key::Numpad1): { event.keyboard.key = "1"; break; }
                case (NativeWindow::Key::Num2):
                case (NativeWindow::Key::Numpad2): { event.keyboard.key = "2"; break; }
                case (NativeWindow::Key::Num3):
                case (NativeWindow::Key::Numpad3): { event.keyboard.key = "3"; break; }
                case (NativeWindow::Key::Num4):
                case (NativeWindow::Key::Numpad4): { event.keyboard.key = "4"; break; }
                case (NativeWindow::Key::Num5):
                case (NativeWindow::Key::Numpad5): { event.keyboard.key = "5"; break; }
                case (NativeWindow::Key::Num6):
                case (NativeWindow::Key::Numpad6): { event.keyboard.key = "6"; break; }
                case (NativeWindow::Key::Num7):
                case (NativeWindow::Key::Numpad7): { event.keyboard.key = "7"; break; }
                case (NativeWindow::Key::Num8):
                case (NativeWindow::Key::Numpad8): { event.keyboard.key = "8"; break; }
                case (NativeWindow::Key::Num9):
                case (NativeWindow::Key::Numpad9): { event.keyboard.key = "9"; break; }

                case (NativeWindow::Key::A): { event.keyboard.key = "a"; break; }
                case (NativeWindow::Key::B): { event.keyboard.key = "b"; break; }
                case (NativeWindow::Key::C): { event.keyboard.key = "c"; break; }
                case (NativeWindow::Key::D): { event.keyboard.key = "d"; break; }
                case (NativeWindow::Key::E): { event.keyboard.key = "e"; break; }
                case (NativeWindow::Key::F): { event.keyboard.key = "f"; break; }
                case (NativeWindow::Key::G): { event.keyboard.key = "g"; break; }
                case (NativeWindow::Key::H): { event.keyboard.key = "h"; break; }
                case (NativeWindow::Key::I): { event.keyboard.key = "i"; break; }
                case (NativeWindow::Key::J): { event.keyboard.key = "j"; break; }
                case (NativeWindow::Key::K): { event.keyboard.key = "k"; break; }
                case (NativeWindow::Key::L): { event.keyboard.key = "l"; break; }
                case (NativeWindow::Key::M): { event.keyboard.key = "m"; break; }
                case (NativeWindow::Key::N): { event.keyboard.key = "n"; break; }
                case (NativeWindow::Key::O): { event.keyboard.key = "o"; break; }
                case (NativeWindow::Key::P): { event.keyboard.key = "p"; break; }
                case (NativeWindow::Key::Q): { event.keyboard.key = "q"; break; }
                case (NativeWindow::Key::R): { event.keyboard.key = "r"; break; }
                case (NativeWindow::Key::S): { event.keyboard.key = "s"; break; }
                case (NativeWindow::Key::T): { event.keyboard.key = "t"; break; }
                case (NativeWindow::Key::U): { event.keyboard.key = "u"; break; }
                case (NativeWindow::Key::V): { event.keyboard.key = "v"; break; }
                case (NativeWindow::Key::W): { event.keyboard.key = "w"; break; }
                case (NativeWindow::Key::X): { event.keyboard.key = "x"; break; }
                case (NativeWindow::Key::Y): { event.keyboard.key = "y"; break; }
                case (NativeWindow::Key::Z): { event.keyboard.key = "z"; break; }
                default: { break; }
            }

            // Build the canonical chord string once, now that modifiers + key are
            // set, so handlers can match it with  event.keyboard.combo == "ctrl+s".
            event.keyboard.buildCombo();

            event.resetBeforeDispatch();
            this->setTargets(event);

            if (action) { this->keyDown(event); }
            else { this->keyUp(event); }

            if (event.causedRefresh) {
                Probe::frameRequested("onKeyboard"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                this->refresh(event);
            }
        }

        void onCharacter(char32_t character) {

            // Convert UTF-32 → UTF-8
            std::u32string s32(1, character);
            std::wstring_convert<std::codecvt_utf8<char32_t>, char32_t> conv;
            std::string utf8 = conv.to_bytes(s32);
        
            dbg("[Window] Character: %s (U+%04X)", utf8.c_str(), (unsigned)character);
            event.keyboard.input = utf8;

            event.resetBeforeDispatch();
            this->setTargets(event);

            this->textInput(event);

            if (event.causedRefresh) {
                Probe::frameRequested("onCharacter"); // PROBE (temporary, 2026-11-26): remove after the idle-frames diagnosis
                this->refresh(event);
            }
        }
    };
}
