module;

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

export module Rev.Element.Lite;

import Rev.Appearance;
import Rev.Core.Pos;
import Rev.Core.Rect;
import Rev.Element.Event;
import Rev.Primitive;

// Lightweight, arena-backed in-element micro-DOM ("ElemLite") for dense
// interactive canvases (charts, exposure maps, 4,000+ instanced cells).
//
// Design:
//   - Pointer-stable chunked SlabArena: callers hold direct Node* pointers
//     (no ID indirection, zero per-node heap allocations, O(1) teardown).
//   - Semi-hierarchical intrusive tree (parent / firstChild / lastChild /
//     prevSibling / nextSibling) with no per-node std::vector.
//   - Flat BVH in world/local coordinates so pan & zoom transform the pointer
//     once instead of mutating 4,000 nodes or rebuilding the spatial index.
//   - Exact mirror of Rev::Element's TargetFlags & event propagation state
//     machine (hit, hover, press, drag, focus, click, interceptHits, reverse
//     draw-order propagation, e.propagate, e.cancelled, e.mouse.cursor),
//     accelerated to O(log N + |active|) via active-set subtree marking.
export namespace Rev::Element::Lite {

    struct Node;
    struct Scene;

    // Pointer-stable fixed-chunk arena. Allocated pointers remain valid until
    // freed or the arena is cleared/destroyed.
    template <typename T, size_t ChunkSize = 256>
    struct SlabArena {

        std::vector<std::unique_ptr<std::array<T, ChunkSize>>> chunks;
        std::vector<T*> freeList;
        size_t nextInChunk = ChunkSize;
        size_t liveCount = 0;

        T* alloc() {
            ++liveCount;
            if (!freeList.empty()) {
                T* ptr = freeList.back();
                freeList.pop_back();
                *ptr = T{};
                return ptr;
            }
            if (nextInChunk >= ChunkSize) {
                chunks.push_back(std::make_unique<std::array<T, ChunkSize>>());
                nextInChunk = 0;
            }
            T* ptr = &(*chunks.back())[nextInChunk++];
            *ptr = T{};
            return ptr;
        }

        void free(T* ptr) {
            if (!ptr) { return; }
            *ptr = T{};
            freeList.push_back(ptr);
            if (liveCount > 0) { --liveCount; }
        }

        void clear() {
            chunks.clear();
            freeList.clear();
            nextInChunk = ChunkSize;
            liveCount = 0;
        }
    };

    // Exact mirror of Rev::Element::Element::TargetFlags.
    struct TargetFlags {
        bool hit = false;
        bool click = false;
        bool hover = false;
        bool press = false;
        bool focus = false;
        bool drag = false;
        bool disabled = false;
    };

    enum class Shape : uint8_t {
        Rect,        // Axis-aligned box in world/local space (Node::bounds)
        Circle,      // Circle inscribed in Node::bounds (center + radius = 0.5 * w)
        Obb,         // Oriented / affine-transformed box (Node::affine + local half-extents)
        BorderRing,  // Hollow border of Node::bounds (SDF distance <= hitSlopPx)
        Custom       // Delegates to Handler::contains
    };

    // Pre-inverted 2D affine for OBB / skewed exposure cells.
    // Stored in a side SlabArena so axis-aligned nodes pay 0 bytes.
    struct Affine {
        float a = 1.0f, b = 0.0f, tx = 0.0f;
        float c = 0.0f, d = 1.0f, ty = 0.0f;
        float ia = 1.0f, ib = 0.0f, itx = 0.0f;
        float ic = 0.0f, id = 1.0f, ity = 0.0f;
        float localCx = 0.0f, localCy = 0.0f;
        float halfW = 0.0f, halfH = 0.0f;
        bool invertible = true;

        void setMatrix(float m00, float m01, float m02, float m10, float m11, float m12) {
            a = m00; b = m01; tx = m02;
            c = m10; d = m11; ty = m12;
            const float det = a * d - b * c;
            if (std::abs(det) <= 1e-12f) {
                invertible = false;
                ia = ib = itx = ic = id = ity = 0.0f;
                return;
            }
            invertible = true;
            const float inv = 1.0f / det;
            ia  =  d * inv;
            ib  = -b * inv;
            ic  = -c * inv;
            id  =  a * inv;
            itx = -(ia * tx + ib * ty);
            ity = -(ic * tx + id * ty);
        }

        void setRotation(float cx, float cy, float radians, float w, float h) {
            const float cs = std::cos(radians);
            const float sn = std::sin(radians);
            setMatrix(cs, -sn, cx, sn, cs, cy);
            localCx = 0.0f;
            localCy = 0.0f;
            halfW = 0.5f * w;
            halfH = 0.5f * h;
        }

        inline Core::Pos applyForward(float lx, float ly) const noexcept {
            return { a * lx + b * ly + tx, c * lx + d * ly + ty };
        }

        inline Core::Pos applyInverse(float wx, float wy) const noexcept {
            return { ia * wx + ib * wy + itx, ic * wx + id * wy + ity };
        }

        // Tight world-space AABB enclosing the local OBB.
        Core::Rect worldBounds() const noexcept {
            const Core::Pos p0 = applyForward(localCx - halfW, localCy - halfH);
            const Core::Pos p1 = applyForward(localCx + halfW, localCy - halfH);
            const Core::Pos p2 = applyForward(localCx + halfW, localCy + halfH);
            const Core::Pos p3 = applyForward(localCx - halfW, localCy + halfH);
            const float minX = std::min({ p0.x, p1.x, p2.x, p3.x });
            const float maxX = std::max({ p0.x, p1.x, p2.x, p3.x });
            const float minY = std::min({ p0.y, p1.y, p2.y, p3.y });
            const float maxY = std::max({ p0.y, p1.y, p2.y, p3.y });
            return { minX, minY, maxX - minX, maxY - minY };
        }
    };

    // Flyweight handler table: 4,000 exposure cells share a single static Handler
    // with zero per-instance closures or heap allocations.
    struct Handler {
        void (*onMouseEnter)(Node&, Event&) = nullptr;
        void (*onMouseLeave)(Node&, Event&) = nullptr;
        void (*onMouseMove)(Node&, Event&)  = nullptr;
        void (*onMouseDown)(Node&, Event&)  = nullptr;
        void (*onMouseDrag)(Node&, Event&)  = nullptr;
        void (*onMouseUp)(Node&, Event&)    = nullptr;
        void (*onClick)(Node&, Event&)      = nullptr;
        void (*onGainFocus)(Node&, Event&)  = nullptr;
        void (*onLoseFocus)(Node&, Event&)  = nullptr;
        void (*onMouseWheel)(Node&, Event&) = nullptr;
        bool (*contains)(const Node&, float wx, float wy, float slopX, float slopY) = nullptr;
    };

    // Optional per-node lambda callbacks for low-count ad-hoc micro-widgets
    // (allocated from a companion SlabArena only when attached).
    struct Callbacks {
        std::function<void(Node&, Event&)> onMouseEnter;
        std::function<void(Node&, Event&)> onMouseLeave;
        std::function<void(Node&, Event&)> onMouseMove;
        std::function<void(Node&, Event&)> onMouseDown;
        std::function<void(Node&, Event&)> onMouseDrag;
        std::function<void(Node&, Event&)> onMouseUp;
        std::function<void(Node&, Event&)> onClick;
        std::function<void(Node&, Event&)> onGainFocus;
        std::function<void(Node&, Event&)> onLoseFocus;
        std::function<void(Node&, Event&)> onMouseWheel;
    };

    // Compact micro-element node (~128 bytes, zero heap allocations).
    struct Node {

        // Intrusive semi-hierarchical links
        Node* parent = nullptr;
        Node* firstChild = nullptr;
        Node* lastChild = nullptr;
        Node* prevSibling = nullptr;
        Node* nextSibling = nullptr;

        // Registered primitive & caller payload (no ID indirection)
        Primitives::Primitive* primitive = nullptr;
        void* user = nullptr;
        bool alive = false;
        const Handler* handler = nullptr;
        Callbacks* callbacks = nullptr;
        Affine* affine = nullptr;

        // World/local AABB (always valid for BVH queries)
        Core::Rect bounds{};
        float hitSlopPx = 0.0f;

        // Ordering & appearance
        int16_t layer = 0;
        int16_t zOrder = 0;
        uint32_t drawOrder = 0;
        uint32_t dispatchStamp = 0;
        Node* firstMarkedChild = nullptr;
        Node* nextMarkedSibling = nullptr;

        // State flags
        TargetFlags targetFlags;
        Shape shape = Shape::Rect;
        Appearance::Cursor cursor = Appearance::Cursor::Unset;
        bool hidden = false;
        bool interceptHits = false;
        bool priority = false; // e.g. selected-first pass
        bool interactive = true;
        bool inBvh = false;

        bool isEffectivelyHidden() const noexcept {
            for (const Node* n = this; n; n = n->parent) {
                if (n->hidden) { return true; }
            }
            return false;
        }

        bool isEffectivelyDisabled() const noexcept {
            for (const Node* n = this; n; n = n->parent) {
                if (n->targetFlags.disabled) { return true; }
            }
            return false;
        }

        static float boxSdf(float x, float y, const Core::Rect& r) noexcept {
            const float cx = r.x + 0.5f * r.w;
            const float cy = r.y + 0.5f * r.h;
            const float dx = std::abs(x - cx) - 0.5f * r.w;
            const float dy = std::abs(y - cy) - 0.5f * r.h;
            const float ox = std::max(dx, 0.0f);
            const float oy = std::max(dy, 0.0f);
            return std::hypot(ox, oy) + std::min(std::max(dx, dy), 0.0f);
        }

        bool containsWorld(float wx, float wy, float pxToWorldX, float pxToWorldY) const {
            const float sx = hitSlopPx * pxToWorldX;
            const float sy = hitSlopPx * pxToWorldY;

            switch (shape) {
                case Shape::Rect:
                    return wx >= (bounds.x - sx) && wx <= (bounds.x + bounds.w + sx) &&
                           wy >= (bounds.y - sy) && wy <= (bounds.y + bounds.h + sy);

                case Shape::Circle: {
                    const float cx = bounds.x + 0.5f * bounds.w;
                    const float cy = bounds.y + 0.5f * bounds.h;
                    const float rx = 0.5f * bounds.w + sx;
                    const float ry = 0.5f * bounds.h + sy;
                    if (rx <= 0.0f || ry <= 0.0f) { return false; }
                    const float nx = (wx - cx) / rx;
                    const float ny = (wy - cy) / ry;
                    return (nx * nx + ny * ny) <= 1.0f;
                }

                case Shape::Obb: {
                    if (!affine || !affine->invertible) {
                        return wx >= (bounds.x - sx) && wx <= (bounds.x + bounds.w + sx) &&
                               wy >= (bounds.y - sy) && wy <= (bounds.y + bounds.h + sy);
                    }
                    const Core::Pos lp = affine->applyInverse(wx, wy);
                    const float slop = std::max(sx, sy);
                    return std::abs(lp.x - affine->localCx) <= (affine->halfW + slop) &&
                           std::abs(lp.y - affine->localCy) <= (affine->halfH + slop);
                }

                case Shape::BorderRing: {
                    const float slop = std::max(sx, sy);
                    return std::abs(boxSdf(wx, wy, bounds)) <= slop;
                }

                case Shape::Custom:
                    return handler && handler->contains
                        ? handler->contains(*this, wx, wy, sx, sy)
                        : false;
            }
            return false;
        }
    };

    // Flat median-split BVH for O(log N) point & marquee queries over 4,000+ nodes.
    struct Bvh {

        struct Entry {
            float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;
            uint32_t left = 0;   // child index if count == 0, else first leaf index
            uint32_t right = 0;  // right child index if count == 0
            uint32_t count = 0;  // > 0 => leaf node
        };

        static constexpr uint32_t LeafCap = 8;

        std::vector<Entry> entries;
        std::vector<Node*> leaves;

        void clear() {
            entries.clear();
            leaves.clear();
        }

        void build(std::vector<Node*>& items) {
            entries.clear();
            leaves.swap(items);
            if (leaves.empty()) { return; }
            entries.reserve(leaves.size() * 2);
            buildRange(0, static_cast<uint32_t>(leaves.size()));
        }

        void queryPoint(float wx, float wy, float padX, float padY, std::vector<Node*>& out) const {
            if (entries.empty()) { return; }
            uint32_t stack[64];
            uint32_t sp = 0;
            stack[sp++] = 0;

            while (sp > 0) {
                const Entry& e = entries[stack[--sp]];
                if (wx < e.minX - padX || wx > e.maxX + padX ||
                    wy < e.minY - padY || wy > e.maxY + padY) {
                    continue;
                }
                if (e.count > 0) {
                    for (uint32_t i = 0; i < e.count; ++i) {
                        out.push_back(leaves[e.left + i]);
                    }
                }
                else {
                    if (sp + 2 <= 64) {
                        stack[sp++] = e.left;
                        stack[sp++] = e.right;
                    }
                }
            }
        }

        void queryRect(const Core::Rect& r, std::vector<Node*>& out) const {
            if (entries.empty()) { return; }
            const float rMinX = r.x;
            const float rMaxX = r.x + r.w;
            const float rMinY = r.y;
            const float rMaxY = r.y + r.h;

            uint32_t stack[64];
            uint32_t sp = 0;
            stack[sp++] = 0;

            while (sp > 0) {
                const Entry& e = entries[stack[--sp]];
                if (rMaxX < e.minX || rMinX > e.maxX || rMaxY < e.minY || rMinY > e.maxY) {
                    continue;
                }
                if (e.count > 0) {
                    for (uint32_t i = 0; i < e.count; ++i) {
                        Node* n = leaves[e.left + i];
                        if (n->bounds.x + n->bounds.w >= rMinX && n->bounds.x <= rMaxX &&
                            n->bounds.y + n->bounds.h >= rMinY && n->bounds.y <= rMaxY) {
                            out.push_back(n);
                        }
                    }
                }
                else {
                    if (sp + 2 <= 64) {
                        stack[sp++] = e.left;
                        stack[sp++] = e.right;
                    }
                }
            }
        }

    private:
        uint32_t buildRange(uint32_t start, uint32_t count) {
            const uint32_t idx = static_cast<uint32_t>(entries.size());
            entries.push_back({});

            float minX = std::numeric_limits<float>::max();
            float minY = std::numeric_limits<float>::max();
            float maxX = std::numeric_limits<float>::lowest();
            float maxY = std::numeric_limits<float>::lowest();

            for (uint32_t i = 0; i < count; ++i) {
                const Core::Rect& b = leaves[start + i]->bounds;
                minX = std::min(minX, b.x);
                minY = std::min(minY, b.y);
                maxX = std::max(maxX, b.x + b.w);
                maxY = std::max(maxY, b.y + b.h);
            }

            entries[idx].minX = minX;
            entries[idx].minY = minY;
            entries[idx].maxX = maxX;
            entries[idx].maxY = maxY;

            if (count <= LeafCap) {
                entries[idx].left = start;
                entries[idx].count = count;
                return idx;
            }

            const bool splitX = (maxX - minX) >= (maxY - minY);
            const uint32_t mid = count / 2;
            std::nth_element(
                leaves.begin() + start,
                leaves.begin() + start + mid,
                leaves.begin() + start + count,
                [splitX](const Node* a, const Node* b) {
                    return splitX
                        ? (a->bounds.x + 0.5f * a->bounds.w) < (b->bounds.x + 0.5f * b->bounds.w)
                        : (a->bounds.y + 0.5f * a->bounds.h) < (b->bounds.y + 0.5f * b->bounds.h);
                }
            );

            const uint32_t leftIdx = buildRange(start, mid);
            const uint32_t rightIdx = buildRange(start + mid, count - mid);
            entries[idx].left = leftIdx;
            entries[idx].right = rightIdx;
            entries[idx].count = 0;
            return idx;
        }
    };

    // Composable micro-DOM host embedded inside any Rev::Element::Box
    // (e.g. Chart::Base or PlotArea). Replicates Rev::Element's exact event
    // state machine (hit / hover / press / drag / focus / click / interceptHits)
    // in O(log N + |active|) time.
    struct Scene {

        SlabArena<Node, 256> nodeArena;
        SlabArena<Affine, 128> affineArena;
        SlabArena<Callbacks, 64> callbackArena;

        Node root;
        Bvh bvh;

        // Coordinate mapping: screen logical px -> world units.
        // Defaults to 1:1 identity (screen space). Updating this on pan/zoom
        // touches 0 nodes and never rebuilds the BVH.
        std::function<Core::Pos(const Core::Pos&)> screenToWorld;
        float pxToWorldX = 1.0f;
        float pxToWorldY = 1.0f;

        bool bvhDirty = true;
        bool orderDirty = true;
        float maxHitSlopPx = 0.0f;
        uint32_t nextStamp = 1;

        // Small active sets so clearing hit / propagating hover, drag, press,
        // focus never scans 4,000 untouched nodes.
        std::vector<Node*> lastHitNodes;
        std::vector<Node*> activeHover;
        std::vector<Node*> activeDrag;
        std::vector<Node*> activePress;
        std::vector<Node*> activeFocus;

        // Scratch buffers reused across events (zero per-event allocations)
        std::vector<Node*> queryScratch;
        std::vector<Node*> hitScratch;
        std::vector<Node*> bvhBuildScratch;
        std::vector<Node*> markedScratch;

        Scene() {
            root.interactive = false;
        }

        // Node creation / registration / teardown
        //--------------------------------------------------

        Node* create(
            Node* parent = nullptr,
            Primitives::Primitive* primitive = nullptr,
            const Handler* handler = nullptr,
            void* user = nullptr
        ) {
            Node* n = nodeArena.alloc();
            n->alive = true;
            n->primitive = primitive;
            n->handler = handler;
            n->user = user;
            Node* targetParent = (parent && parent->alive) ? parent : &root;
            attachChild(targetParent, n);
            bvhDirty = true;
            orderDirty = true;
            return n;
        }

        // Safely move an existing live node to `newParent` (null => root),
        // rejecting any cycle (where `newParent` is `n` or a descendant of `n`).
        void reparent(Node* n, Node* newParent) {
            if (!n || !n->alive || n == &root) { return; }
            Node* dst = (newParent && newParent->alive) ? newParent : &root;
            if (n->parent == dst) { return; }
            for (Node* p = dst; p != nullptr; p = p->parent) {
                if (p == n) { return; } // prevent cycle
            }
            detachChild(n);
            attachChild(dst, n);
            bvhDirty = true;
            orderDirty = true;
        }

        // Convenience: register a world-space rect primitive
        Node* addRect(
            const Core::Rect& bounds,
            Primitives::Primitive* primitive = nullptr,
            const Handler* handler = nullptr,
            void* user = nullptr,
            Node* parent = nullptr
        ) {
            Node* n = create(parent, primitive, handler, user);
            n->shape = Shape::Rect;
            n->bounds = bounds;
            return n;
        }

        // Convenience: register an oriented/affine box (e.g. rotated exposure cell)
        Node* addObb(
            const Affine& affine,
            Primitives::Primitive* primitive = nullptr,
            const Handler* handler = nullptr,
            void* user = nullptr,
            Node* parent = nullptr
        ) {
            Node* n = create(parent, primitive, handler, user);
            n->shape = Shape::Obb;
            n->affine = affineArena.alloc();
            *n->affine = affine;
            n->bounds = affine.worldBounds();
            return n;
        }

        void setBounds(Node* n, const Core::Rect& bounds) {
            if (!n) { return; }
            n->bounds = bounds;
            bvhDirty = true;
        }

        void setAffine(Node* n, const Affine& affine) {
            if (!n) { return; }
            if (!n->affine) { n->affine = affineArena.alloc(); }
            *n->affine = affine;
            n->shape = Shape::Obb;
            n->bounds = affine.worldBounds();
            bvhDirty = true;
        }

        void setHitSlopPx(Node* n, float slopPx) {
            if (!n) { return; }
            n->hitSlopPx = slopPx;
            if (slopPx > maxHitSlopPx) { maxHitSlopPx = slopPx; }
        }

        Callbacks& ensureCallbacks(Node* n) {
            if (!n->callbacks) { n->callbacks = callbackArena.alloc(); }
            return *n->callbacks;
        }

        void destroy(Node* n) {
            if (!n || !n->alive || n == &root) { return; }
            n->alive = false;
            detachChild(n);
            // Destroy children first
            Node* child = n->firstChild;
            n->firstChild = nullptr;
            n->lastChild = nullptr;
            while (child) {
                Node* next = child->nextSibling;
                child->parent = nullptr;
                child->prevSibling = nullptr;
                child->nextSibling = nullptr;
                destroy(child);
                child = next;
            }
            removeFromActive(n);
            if (n->affine) { affineArena.free(n->affine); n->affine = nullptr; }
            if (n->callbacks) { callbackArena.free(n->callbacks); n->callbacks = nullptr; }
            nodeArena.free(n);
            bvhDirty = true;
            orderDirty = true;
        }

        void clear() {
            root.firstChild = nullptr;
            root.lastChild = nullptr;
            root.targetFlags = {};
            lastHitNodes.clear();
            activeHover.clear();
            activeDrag.clear();
            activePress.clear();
            activeFocus.clear();
            bvh.clear();
            nodeArena.clear();
            affineArena.clear();
            callbackArena.clear();
            maxHitSlopPx = 0.0f;
            bvhDirty = true;
            orderDirty = true;
        }

        // Update screen->world mapping (zero node writes, zero BVH rebuilds)
        void setViewTransform(
            std::function<Core::Pos(const Core::Pos&)> toWorld,
            float worldPerPxX,
            float worldPerPxY
        ) {
            screenToWorld = std::move(toWorld);
            pxToWorldX = std::abs(worldPerPxX);
            pxToWorldY = std::abs(worldPerPxY);
        }

        void markBoundsDirty() noexcept { bvhDirty = true; }
        void markOrderDirty() noexcept { orderDirty = true; }

        // Spatial queries
        //--------------------------------------------------

        void queryRect(const Core::Rect& worldRect, std::vector<Node*>& out) {
            ensureBuilt();
            bvh.queryRect(worldRect, out);
        }

        // Rev-exact Event Entry Points (call from host Rev::Element::Box)
        //--------------------------------------------------

        void setTargets(Event& e) {
            ensureBuilt();

            for (Node* n : lastHitNodes) {
                n->targetFlags.hit = false;
            }
            lastHitNodes.clear();
            root.targetFlags.hit = false;

            const Core::Pos wp = screenToWorld ? screenToWorld(e.mouse.pos) : e.mouse.pos;
            const float padX = maxHitSlopPx * pxToWorldX;
            const float padY = maxHitSlopPx * pxToWorldY;

            queryScratch.clear();
            bvh.queryPoint(wp.x, wp.y, padX, padY, queryScratch);

            hitScratch.clear();
            for (Node* n : queryScratch) {
                if (!n->interactive || n->isEffectivelyHidden()) { continue; }
                if (n->containsWorld(wp.x, wp.y, pxToWorldX, pxToWorldY)) {
                    hitScratch.push_back(n);
                }
            }

            if (hitScratch.empty()) { return; }

            // Sort in exact draw order (later = painted on top), matching Window::setTargets
            std::sort(hitScratch.begin(), hitScratch.end(), [](const Node* a, const Node* b) {
                if (a->priority != b->priority) { return !a->priority && b->priority; }
                if (a->layer != b->layer)       { return a->layer < b->layer; }
                if (a->zOrder != b->zOrder)     { return a->zOrder < b->zOrder; }
                return a->drawOrder < b->drawOrder;
            });

            int blockBefore = -1;
            for (size_t i = 0; i < hitScratch.size(); ++i) {
                if (hitScratch[i]->interceptHits) {
                    blockBefore = static_cast<int>(i);
                }
            }

            const size_t start = (blockBefore >= 0) ? static_cast<size_t>(blockBefore) : 0;
            for (size_t i = start; i < hitScratch.size(); ++i) {
                markHitChain(hitScratch[i]);
            }
        }

        void mouseMove(Event& e) {
            setTargets(e);
            const uint32_t stamp = beginStamp();
            markChainList(lastHitNodes, stamp);
            markChainList(activeHover, stamp);
            buildMarkedTree();
            dispatchMouseMove(&root, e);
        }

        void mouseLeave(Event& e) {
            for (Node* n : lastHitNodes) { n->targetFlags.hit = false; }
            lastHitNodes.clear();
            root.targetFlags.hit = false;

            if (activeHover.empty()) { return; }
            const uint32_t stamp = beginStamp();
            markChainList(activeHover, stamp);
            buildMarkedTree();
            dispatchMouseLeave(&root, e);
        }

        void mouseDown(Event& e) {
            setTargets(e);
            const uint32_t stamp = beginStamp();
            markChainList(lastHitNodes, stamp);
            markChainList(activeFocus, stamp);
            buildMarkedTree();
            dispatchMouseDown(&root, e);
        }

        void mouseDrag(Event& e) {
            if (activeDrag.empty()) { return; }
            const uint32_t stamp = beginStamp();
            markChainList(activeDrag, stamp);
            buildMarkedTree();
            dispatchMouseDrag(&root, e);
        }

        void mouseUp(Event& e) {
            setTargets(e);
            const uint32_t stamp = beginStamp();
            markChainList(lastHitNodes, stamp);
            markChainList(activeDrag, stamp);
            markChainList(activePress, stamp);
            buildMarkedTree();
            dispatchMouseUp(&root, e);
        }

        void mouseWheel(Event& e) {
            setTargets(e);
            if (lastHitNodes.empty()) { return; }
            const uint32_t stamp = beginStamp();
            markChainList(lastHitNodes, stamp);
            buildMarkedTree();
            dispatchMouseWheel(&root, e);
        }

        bool hasHit() const noexcept { return !lastHitNodes.empty(); }
        bool isDragging() const noexcept { return !activeDrag.empty(); }

    private:
        // Tree helpers
        //--------------------------------------------------

        static void attachChild(Node* parent, Node* child) noexcept {
            child->parent = parent;
            child->prevSibling = parent->lastChild;
            child->nextSibling = nullptr;
            if (parent->lastChild) { parent->lastChild->nextSibling = child; }
            else                   { parent->firstChild = child; }
            parent->lastChild = child;
        }

        static void detachChild(Node* child) noexcept {
            Node* p = child->parent;
            if (!p) { return; }
            if (child->prevSibling) { child->prevSibling->nextSibling = child->nextSibling; }
            else                    { p->firstChild = child->nextSibling; }
            if (child->nextSibling) { child->nextSibling->prevSibling = child->prevSibling; }
            else                    { p->lastChild = child->prevSibling; }
            child->parent = nullptr;
            child->prevSibling = nullptr;
            child->nextSibling = nullptr;
        }

        static void addUnique(std::vector<Node*>& list, Node* n) {
            if (std::find(list.begin(), list.end(), n) == list.end()) {
                list.push_back(n);
            }
        }

        static void eraseOne(std::vector<Node*>& list, Node* n) {
            auto it = std::find(list.begin(), list.end(), n);
            if (it != list.end()) {
                *it = list.back();
                list.pop_back();
            }
        }

        void removeFromActive(Node* n) {
            eraseOne(lastHitNodes, n);
            eraseOne(activeHover, n);
            eraseOne(activeDrag, n);
            eraseOne(activePress, n);
            eraseOne(activeFocus, n);
        }

        void markHitChain(Node* n) {
            for (Node* cur = n; cur; cur = cur->parent) {
                if (!cur->targetFlags.hit) {
                    cur->targetFlags.hit = true;
                    lastHitNodes.push_back(cur);
                }
            }
        }

        uint32_t beginStamp() {
            markedScratch.clear();
            root.firstMarkedChild = nullptr;
            root.nextMarkedSibling = nullptr;
            if (++nextStamp == 0) {
                nextStamp = 1;
                resetStamps(&root);
            }
            return nextStamp;
        }

        static void resetStamps(Node* n) {
            n->dispatchStamp = 0;
            for (Node* c = n->firstChild; c; c = c->nextSibling) {
                resetStamps(c);
            }
        }

        void markChainList(const std::vector<Node*>& list, uint32_t stamp) {
            for (Node* n : list) {
                for (Node* cur = n; cur && cur->dispatchStamp != stamp; cur = cur->parent) {
                    cur->dispatchStamp = stamp;
                    cur->firstMarkedChild = nullptr;
                    cur->nextMarkedSibling = nullptr;
                    if (cur != &root) {
                        markedScratch.push_back(cur);
                    }
                }
            }
        }

        // Link marked nodes onto their parent's firstMarkedChild list in exact
        // reverse draw order, so flat parents with 4,000+ children only visit
        // the few active/hit children in O(|active|).
        void buildMarkedTree() {
            std::sort(markedScratch.begin(), markedScratch.end(), [](const Node* a, const Node* b) {
                return a->drawOrder < b->drawOrder;
            });
            for (Node* n : markedScratch) {
                if (Node* p = n->parent) {
                    n->nextMarkedSibling = p->firstMarkedChild;
                    p->firstMarkedChild = n;
                }
            }
        }

        void ensureBuilt() {
            if (orderDirty) {
                uint32_t seq = 0;
                assignOrder(&root, seq);
                orderDirty = false;
            }
            if (bvhDirty) {
                bvhBuildScratch.clear();
                maxHitSlopPx = 0.0f;
                collectBvhNodes(&root);
                bvh.build(bvhBuildScratch);
                bvhDirty = false;
            }
        }

        static void assignOrder(Node* n, uint32_t& seq, uint32_t depth = 0) {
            if (!n || depth > 128) { return; }
            n->drawOrder = seq++;
            for (Node* c = n->firstChild; c; c = c->nextSibling) {
                assignOrder(c, seq, depth + 1);
            }
        }

        void collectBvhNodes(Node* n, uint32_t depth = 0) {
            if (!n || depth > 128) { return; }
            for (Node* c = n->firstChild; c; c = c->nextSibling) {
                if (!c->hidden) {
                    if (c->bounds.w > 0.0f || c->bounds.h > 0.0f || c->hitSlopPx > 0.0f || c->shape == Shape::Custom) {
                        c->inBvh = true;
                        if (c->hitSlopPx > maxHitSlopPx) { maxHitSlopPx = c->hitSlopPx; }
                        bvhBuildScratch.push_back(c);
                    }
                    else {
                        c->inBvh = false;
                    }
                    collectBvhNodes(c, depth + 1);
                }
                else {
                    c->inBvh = false;
                }
            }
        }

        // Exact mirror of Rev::Element's virtual event methods
        //--------------------------------------------------

        void dispatchGainFocus(Node* n, Event& e) {
            if (!n->targetFlags.focus) {
                n->targetFlags.focus = true;
                if (n != &root) { addUnique(activeFocus, n); }
            }
            if (n->handler && n->handler->onGainFocus) { n->handler->onGainFocus(*n, e); }
            if (n->callbacks && n->callbacks->onGainFocus) { n->callbacks->onGainFocus(*n, e); }
            if (!e.propagate) { return; }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                if (c->targetFlags.hit && !c->targetFlags.focus) {
                    dispatchGainFocus(c, e);
                }
                if (!e.propagate) { return; }
            }
        }

        void dispatchLoseFocus(Node* n, Event& e) {
            if (n->targetFlags.focus) {
                n->targetFlags.focus = false;
                eraseOne(activeFocus, n);
            }
            if (n->handler && n->handler->onLoseFocus) { n->handler->onLoseFocus(*n, e); }
            if (n->callbacks && n->callbacks->onLoseFocus) { n->callbacks->onLoseFocus(*n, e); }
            if (!e.propagate) { return; }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                if (!c->targetFlags.hit && c->targetFlags.focus) {
                    dispatchLoseFocus(c, e);
                }
                if (!e.propagate) { return; }
            }
        }

        void dispatchClick(Node* n, Event& e) {
            if (n->handler && n->handler->onClick) { n->handler->onClick(*n, e); }
            if (n->callbacks && n->callbacks->onClick) { n->callbacks->onClick(*n, e); }
        }

        void dispatchMouseDown(Node* n, Event& e) {
            if (n != &root) {
                if (!n->targetFlags.drag) {
                    n->targetFlags.drag = true;
                    addUnique(activeDrag, n);
                }
                if (!n->targetFlags.press) {
                    n->targetFlags.press = true;
                    addUnique(activePress, n);
                }
                if (n->handler && n->handler->onMouseDown) { n->handler->onMouseDown(*n, e); }
                if (n->callbacks && n->callbacks->onMouseDown) { n->callbacks->onMouseDown(*n, e); }
                if (!e.propagate) { return; }
            }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                const bool isFocusTarget = c->targetFlags.focus;
                const bool containsEvent = c->targetFlags.hit;

                if (containsEvent) { dispatchMouseDown(c, e); }
                if (containsEvent && !isFocusTarget) { dispatchGainFocus(c, e); }
                if (!containsEvent && isFocusTarget) { dispatchLoseFocus(c, e); }
                if (!e.propagate) { return; }
            }
        }

        void dispatchMouseUp(Node* n, Event& e) {
            if (n != &root) {
                if (n->targetFlags.drag) {
                    n->targetFlags.drag = false;
                    eraseOne(activeDrag, n);
                }
                if (n->targetFlags.press) {
                    n->targetFlags.press = false;
                    eraseOne(activePress, n);
                }
                if (n->handler && n->handler->onMouseUp) { n->handler->onMouseUp(*n, e); }
                if (n->callbacks && n->callbacks->onMouseUp) { n->callbacks->onMouseUp(*n, e); }
                if (!e.propagate) { return; }
            }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                const bool isDragTarget = c->targetFlags.drag;
                const bool isPressTarget = c->targetFlags.press;
                const bool containsEvent = c->targetFlags.hit;

                if (containsEvent || isDragTarget) { dispatchMouseUp(c, e); }
                if (containsEvent && isPressTarget && !e.cancelled) { dispatchClick(c, e); }
                if (!e.propagate) { return; }
            }
        }

        void dispatchMouseMove(Node* n, Event& e) {
            if (n != &root) {
                if (n->cursor != Appearance::Cursor::Unset) {
                    e.mouse.cursor = n->cursor;
                }
                if (n->handler && n->handler->onMouseMove) { n->handler->onMouseMove(*n, e); }
                if (n->callbacks && n->callbacks->onMouseMove) { n->callbacks->onMouseMove(*n, e); }
                if (!e.propagate) { return; }
            }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                const bool isHoverTarget = c->targetFlags.hover;
                const bool containsEvent = c->targetFlags.hit;

                if (containsEvent && !isHoverTarget) { dispatchMouseEnter(c, e); }
                if (!containsEvent && isHoverTarget) { dispatchMouseLeave(c, e); }
                if (containsEvent) { dispatchMouseMove(c, e); }
                if (!e.propagate) { return; }
            }
        }

        void dispatchMouseEnter(Node* n, Event& e) {
            if (!n->targetFlags.hover) {
                n->targetFlags.hover = true;
                if (n != &root) { addUnique(activeHover, n); }
            }
            if (n->handler && n->handler->onMouseEnter) { n->handler->onMouseEnter(*n, e); }
            if (n->callbacks && n->callbacks->onMouseEnter) { n->callbacks->onMouseEnter(*n, e); }
            if (!e.propagate) { return; }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                if (c->targetFlags.hit && !c->targetFlags.hover) {
                    dispatchMouseEnter(c, e);
                }
                if (!e.propagate) { return; }
            }
        }

        void dispatchMouseLeave(Node* n, Event& e) {
            if (n->targetFlags.hover) {
                n->targetFlags.hover = false;
                eraseOne(activeHover, n);
            }
            if (n->handler && n->handler->onMouseLeave) { n->handler->onMouseLeave(*n, e); }
            if (n->callbacks && n->callbacks->onMouseLeave) { n->callbacks->onMouseLeave(*n, e); }
            if (!e.propagate) { return; }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                if (!c->targetFlags.hit && c->targetFlags.hover) {
                    dispatchMouseLeave(c, e);
                }
                if (!e.propagate) { return; }
            }
        }

        void dispatchMouseDrag(Node* n, Event& e) {
            if (n != &root) {
                if (n->handler && n->handler->onMouseDrag) { n->handler->onMouseDrag(*n, e); }
                if (n->callbacks && n->callbacks->onMouseDrag) { n->callbacks->onMouseDrag(*n, e); }
                if (!e.propagate) { return; }
            }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                if (c->targetFlags.drag) { dispatchMouseDrag(c, e); }
                if (!e.propagate) { return; }
            }
        }

        void dispatchMouseWheel(Node* n, Event& e) {
            if (n != &root) {
                if (n->handler && n->handler->onMouseWheel) { n->handler->onMouseWheel(*n, e); }
                if (n->callbacks && n->callbacks->onMouseWheel) { n->callbacks->onMouseWheel(*n, e); }
                if (!e.propagate) { return; }
            }

            for (Node* c = n->firstMarkedChild; c; c = c->nextMarkedSibling) {
                if (c->targetFlags.hit) { dispatchMouseWheel(c, e); }
                if (!e.propagate) { return; }
            }
        }
    };
}
