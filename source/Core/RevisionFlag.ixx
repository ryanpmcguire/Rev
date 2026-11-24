module;

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

export module Rev.Core.RevisionFlag;
import Rev.Core.MainDispatch;

export namespace Rev::Core {

    // A monotonic logical clock -- the real dirty flag.
    // See ReadMe/Rev.Core.RevisionFlag.md for the model and rationale.
    // INVARIANT: the count only ever moves up; setCount is the sole guard.
    struct RevisionFlag {

        using Count = uint64_t;

        // A callback plus its owner (the registrant's `this`), so a subscriber
        // can remove its callback via unsubscribe(owner) before it dies.
        struct Callback {
            void* owner = nullptr;
            std::function<void()> fn;
        };

        // THREADING: the count may advance from any thread (inc/set/setCount are
        // lock-free). Everything else -- targets, callbacks, cursors, registration,
        // check(), unsubscribe() -- is main-thread only. Connect targets before a
        // worker starts advancing the source. onUpdate callbacks run on whichever
        // thread advanced the count; onUpdateMain callbacks always run on the main
        // thread (posted, coalesced to one pending post per flag, when off-thread).
        // The count sits on its own cache line so a worker's inc() never false-
        // shares with the main thread's container reads.
        alignas(64) std::atomic<Count> count = 0;
        std::vector<RevisionFlag*> targets;
        std::vector<Callback> callbacks;      // synchronous (mutating thread)
        std::vector<Callback> mainCallbacks;  // main thread

        // Hosted read cursors: the count each checking party last saw, keyed by an
        // arbitrary token (usually the checker's `this`). See check(). Main thread.
        std::unordered_map<void*, Count> cursors;

        // Lifetime token for queued main-thread deliveries (Dispatcher's `active`
        // mechanism): the destructor clears `alive`, so a post queued before the
        // flag died does nothing. `posted` coalesces posts.
        struct Delivery {
            std::atomic<bool> alive = true;
            std::atomic<bool> posted = false;
        };
        std::shared_ptr<Delivery> delivery = std::make_shared<Delivery>();

        RevisionFlag() = default;

        // Copies carry the count and the graph (as before) but get their own
        // delivery token; a pending post belongs to the original only.
        RevisionFlag(const RevisionFlag& other)
            : count(other.count.load()), targets(other.targets), callbacks(other.callbacks),
              mainCallbacks(other.mainCallbacks), cursors(other.cursors) {}

        RevisionFlag& operator=(const RevisionFlag& other) {
            if (this == &other) { return *this; }
            count = other.count.load();
            targets = other.targets;
            callbacks = other.callbacks;
            mainCallbacks = other.mainCallbacks;
            cursors = other.cursors;
            return *this;
        }

        ~RevisionFlag() { delivery->alive = false; }

        [[nodiscard]] Count get() const noexcept {
            return count.load();
        }

        // The single mutation path and the monotonic guard: a value takes effect
        // only if strictly greater (CAS loop, safe from any thread). Also guards
        // propagation to subscribers.
        void setCount(Count value) {

            Count current = count.load();
            while (value > current) {
                if (count.compare_exchange_weak(current, value)) {
                    advanced(value);
                    return;
                }
            }
        }

        // Increment helpers. inc/+= are one atomic add, so concurrent increments
        // are never lost; set funnels through the setCount guard.
        void inc() { advanced(count.fetch_add(1) + 1); }
        void markDirty() { inc(); }                 // legacy alias
        void set(Count value) { setCount(value); }

        // Post-increment returns by reference on purpose: copying the flag would
        // duplicate its connection graph and callbacks, which is never intended.
        RevisionFlag& operator++() { inc(); return *this; }
        RevisionFlag& operator++(int) { inc(); return *this; }
        RevisionFlag& operator+=(Count n) { if (n) { advanced(count.fetch_add(n) + n); } return *this; }
        RevisionFlag& operator=(Count value) { setCount(value); return *this; }

        // The count has just become `value`: notify and propagate.
        void advanced(Count value) {

            callListeners();

            if (!mainCallbacks.empty()) {
                if (MainDispatch::instance().isMainThread()) {
                    callMainListeners();
                } else if (!delivery->posted.exchange(true)) {
                    std::shared_ptr<Delivery> token = delivery;
                    MainDispatch::instance().post([this, token]() {
                        token->posted = false;
                        if (token->alive) { callMainListeners(); }
                    });
                }
            }

            for (RevisionFlag* flag : targets) {
                if (flag) { flag->setCount(value); }
            }
        }

        // Register a callback; pass `this` as owner to allow later removal.
        // The owner-less overload is for callbacks that outlive nothing.
        // onUpdate runs on the thread that advanced the count. Main thread only.
        template <typename Func>
        void onUpdate(void* owner, Func&& func) {
            callbacks.push_back({ owner, std::forward<Func>(func) });
        }

        template <typename Func>
        void onUpdate(Func&& func) {
            callbacks.push_back({ nullptr, std::forward<Func>(func) });
        }

        // As onUpdate, but always delivered on the main thread. Advances off the
        // main thread coalesce: one delivery covers every advance since the last.
        // An owner unsubscribed before delivery is not called. Main thread only.
        template <typename Func>
        void onUpdateMain(void* owner, Func&& func) {
            mainCallbacks.push_back({ owner, std::forward<Func>(func) });
        }

        // "Has this advanced since `token` last checked?" A first visit records the
        // current count and reports dirty (the checker has never caught up); later
        // visits are the ordered (<) test, and the cursor snaps to the head either
        // way — checking IS acknowledging. The token is any stable address; a party
        // only ever checks flags it has a persistent, recurring interest in, so the
        // same discipline that unsubscribes callbacks clears the cursor (unsubscribe
        // does both).
        bool check(void* token) {

            auto it = cursors.find(token);
            if (it == cursors.end()) { cursors[token] = count; return true; }

            bool dirty = it->second < count;
            it->second = count;
            return dirty;
        }

        // Remove every callback registered by `owner`, and its check cursor
        // (call from its destructor).
        void unsubscribe(void* owner) {

            if (!owner) { return; }

            cursors.erase(owner);

            callbacks.erase(
                std::remove_if(
                    callbacks.begin(),
                    callbacks.end(),
                    [owner](const Callback& cb) { return cb.owner == owner; }
                ),
                callbacks.end()
            );

            mainCallbacks.erase(
                std::remove_if(
                    mainCallbacks.begin(),
                    mainCallbacks.end(),
                    [owner](const Callback& cb) { return cb.owner == owner; }
                ),
                mainCallbacks.end()
            );
        }

        void callListeners() {
            for (auto& cb : callbacks) {
                if (cb.fn) { cb.fn(); }
            }
        }

        void callMainListeners() {
            for (auto& cb : mainCallbacks) {
                if (cb.fn) { cb.fn(); }
            }
        }

        // Connection management. On connection the target tries to catch up to
        // the source's current count (guarded, so it only moves up).
        void subscribe(RevisionFlag* source) noexcept {
            if (source && source != this) { source->sendsTo(this); }
        }

        void sendsTo(RevisionFlag* target) noexcept {
            if (!target || target == this) { return; }

            auto it = std::find(targets.begin(), targets.end(), target);

            if (it == targets.end()) {
                targets.push_back(target);
                target->setCount(count);   // immediately try to catch up
            }
        }

        void disconnect(RevisionFlag* flag) noexcept {
            auto it = std::remove(targets.begin(), targets.end(), flag);
            if (it != targets.end()) { targets.erase(it, targets.end()); }
        }

        operator Count() const noexcept {
            return count.load();
        }
    };

    // A per-consumer read cursor against a RevisionFlag: advancing it is how a
    // reader acknowledges work without touching the shared source.
    struct RevisionObserver {

        RevisionFlag::Count count = 0;
        bool initialized = false;

        // "Am I behind the source?" -- an ordered (<) test, not inequality, so a
        // cursor ahead of the source does nothing and is never dragged backward.
        bool changed(const RevisionFlag& flag) {

            RevisionFlag::Count current = flag.get();

            if (!initialized || count < current) {
                count = current;
                initialized = true;
                return true;
            }

            return false;
        }

        void reset() {
            count = 0;
            initialized = false;
        }
    };
}
