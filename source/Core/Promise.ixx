module;
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <concepts>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

export module Rev.Core.Promise;
import Rev.Core.MainDispatch;
export import Rev.Core.Error;

export namespace Rev::Core {

enum class AsyncExecutor { Promise };

// One cooperative scheduler services every blue-stack root. A coroutine owns
// this thread only while making immediate progress; an unresolved co_await
// parks its frame and returns the thread to this scheduler.
class PromiseManager {
public:
    static PromiseManager& instance() { static PromiseManager self; return self; }

    void attachMainThread() { MainDispatch::instance().attach(); }

    void schedule(std::coroutine_handle<> coroutine,
                  AsyncExecutor executor = AsyncExecutor::Promise) {
        if (!coroutine) return;
        { std::lock_guard lock(mutex); ready.push_back(coroutine); }
        wake.notify_one();
    }

    // Returns the timer's id, by which expire() can bring it due early.
    std::uint64_t scheduleAfter(std::chrono::steady_clock::duration delay,
                                std::coroutine_handle<> coroutine, AsyncExecutor executor) {
        std::uint64_t id = 0;
        { std::lock_guard lock(mutex); id = ++lastTimer;
          timers.push_back({std::chrono::steady_clock::now() + delay, coroutine, executor, id}); }
        wake.notify_one();
        return id;
    }

    // Brings a pending timer due now. A timer that has already fired is gone, so this is a no-op.
    void expire(std::uint64_t id) {
        {
            std::lock_guard lock(mutex);
            for (auto& timer : timers) {
                if (timer.id == id) {
                    timer.due = std::chrono::steady_clock::time_point::min();
                }
            }
        }
        wake.notify_one();
    }

    bool isPromiseThread() const { return std::this_thread::get_id() == worker.get_id(); }
    bool isMainThread() const { return MainDispatch::instance().isMainThread(); }
    static AsyncExecutor currentExecutor() { return executingOn; }
    void setExecutionBoundary(std::function<void(const std::function<void()>&)> boundary) {
        std::lock_guard lock(mutex); executionBoundary = std::move(boundary);
    }

private:
    struct Timer { std::chrono::steady_clock::time_point due; std::coroutine_handle<> coroutine; AsyncExecutor executor; std::uint64_t id; };
    PromiseManager() : worker([this](std::stop_token stop) { run(stop); }) {}
    ~PromiseManager() { worker.request_stop(); wake.notify_all(); }

    static void resume(std::coroutine_handle<> coroutine, AsyncExecutor executor) {
        const auto previous = executingOn; executingOn = executor;
        coroutine.resume();
        if (coroutine.done()) coroutine.destroy();
        executingOn = previous;
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::coroutine_handle<> next;
            std::vector<Timer> due;
            std::function<void(const std::function<void()>&)> boundary;
            {
                std::unique_lock lock(mutex);
                while (!stop.stop_requested()) {
                    const auto now = std::chrono::steady_clock::now();
                    auto deadline = std::chrono::steady_clock::time_point::max();
                    for (auto it = timers.begin(); it != timers.end();) {
                        if (it->due <= now) { due.push_back(*it); it = timers.erase(it); }
                        else { deadline = std::min(deadline, it->due); ++it; }
                    }
                    if (!ready.empty() || !due.empty()) break;
                    if (deadline == std::chrono::steady_clock::time_point::max()) wake.wait(lock);
                    else wake.wait_until(lock, deadline);
                }
                if (!ready.empty()) { next = ready.front(); ready.pop_front(); }
                boundary = executionBoundary;
            }
            for (const auto& timer : due) schedule(timer.coroutine, timer.executor);
            if (next) {
                if (boundary) boundary([next] { resume(next, AsyncExecutor::Promise); });
                else resume(next, AsyncExecutor::Promise);
            }
        }
    }

    static inline thread_local AsyncExecutor executingOn = AsyncExecutor::Promise;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::coroutine_handle<>> ready;
    std::vector<Timer> timers;
    std::uint64_t lastTimer = 0;
    std::function<void(const std::function<void()>&)> executionBoundary;
    // Construct synchronization state before starting the worker. Declaring
    // the thread last also makes it join before that state is destroyed.
    std::jthread worker;
};

// What an awaiter of a cancelled Promise receives: a cancel is a rejection of
// this one kind, so every try/catch and PromiseGroup path already carries it.
struct Cancelled : std::exception {
    const char* what() const noexcept override { return "Cancelled"; }
};

// How a Promise settled; what co_await promise.cancel() returns.
enum class Outcome { Resolved, Rejected, Cancelled };

template<typename T> class Promise;
namespace Async { struct Delay; }

namespace Detail {
struct Continuation { std::coroutine_handle<> coroutine; AsyncExecutor executor; };
// The untyped part of a Promise's state. A cancel travels down `children` to
// every leaf; each leaf's `onCancel` stops its act, and settling comes back up.
struct StateCore {
    mutable std::mutex mutex; std::condition_variable settled; bool complete = false;
    std::exception_ptr error; std::vector<Continuation> continuations;
    bool frame = false;                                 // a coroutine's state; otherwise a Source's leaf
    bool cancelling = false;                            // cancel() was asked; sticky
    bool cancelled = false;                             // settled as cancelled
    std::vector<std::shared_ptr<StateCore>> children;   // the Promises a frame awaits or adopted
    std::function<void()> onCancel;                     // a leaf's stop, or a frame's pending timer
};
template<typename T> struct PromiseState : StateCore { std::optional<T> value; };
template<> struct PromiseState<void> : StateCore {};
template<typename> struct IsPromise : std::false_type {};
template<typename T> struct IsPromise<Promise<T>> : std::true_type {};
// A coroutine frame's state: marked as a frame (it settles in FinalSchedule).
template<typename T> std::shared_ptr<PromiseState<T>> FrameState() {
    std::shared_ptr<PromiseState<T>> state = std::make_shared<PromiseState<T>>();
    state->frame = true;
    return state;
}
template<typename T> struct CoroutineResult {
    std::shared_ptr<PromiseState<T>> state = FrameState<T>();
    template<typename U> void return_value(U&& value) {
        std::lock_guard lock(state->mutex); state->value.emplace(std::forward<U>(value));
    }
};
template<> struct CoroutineResult<void> {
    std::shared_ptr<PromiseState<void>> state = FrameState<void>();
    template<typename Dummy = void> void return_void() const noexcept {}
};
template<typename State, typename Complete>
bool settle(const std::shared_ptr<State>& state, Complete&& complete) {
    std::vector<Continuation> continuations;
    std::vector<std::shared_ptr<StateCore>> children;   // released outside the lock
    std::function<void()> stop;
    {
        std::lock_guard lock(state->mutex);
        if (state->complete) return false;
        std::forward<Complete>(complete)();
        state->complete = true;
        continuations.swap(state->continuations);
        children.swap(state->children);
        stop.swap(state->onCancel);
    }
    state->settled.notify_all();
    for (const auto& continuation : continuations)
        PromiseManager::instance().schedule(continuation.coroutine, continuation.executor);
    return true;
}
template<typename State> void finish(const std::shared_ptr<State>& state) {
    settle(state, [] {});
}
// Copyable results remain reusable. Move-only results have one consumer,
// including when multiple Promise handles share the same state.
template<typename T> T consume(PromiseState<T>& state) {
    if constexpr (std::is_copy_constructible_v<T>) {
        return *state.value;
    } else {
        if (!state.value) throw std::logic_error("Promise result already consumed.");
        T result = std::move(*state.value);
        state.value.reset();
        return result;
    }
}
struct InitialSchedule {
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> coroutine) const { PromiseManager::instance().schedule(coroutine); }
    void await_resume() const noexcept {}
};
// A frame asked to cancel settles Cancelled, whatever its body did on the way out.
template<typename State> struct FinalSchedule {
    std::shared_ptr<State> state;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<>) const noexcept {
        settle(state, [this] {
            if (state->cancelling) {
                state->cancelled = true;
                state->error = std::make_exception_ptr(Cancelled{});
            }
        });
    }
    void await_resume() const noexcept {}
};

// Marks the state cancelling, runs its stop and passes the cancel to every
// child. A leaf settles Cancelled at once; a frame settles when its body has
// unwound. Holds one lock at a time, so it is safe from any thread.
inline void cancel(const std::shared_ptr<StateCore>& state) {
    std::vector<std::shared_ptr<StateCore>> children;
    std::function<void()> stop;
    {
        std::lock_guard lock(state->mutex);
        if (state->complete || state->cancelling) {
            return;
        }
        state->cancelling = true;
        children = state->children;
        stop = state->onCancel;
    }
    if (stop) {
        stop();
    }
    for (const auto& child : children) {
        cancel(child);
    }
    if (!state->frame) {
        settle(state, [&] {
            state->cancelled = true;
            state->error = std::make_exception_ptr(Cancelled{});
        });
    }
}

// Awaits a Promise's own settlement without consuming its result.
struct Settlement {
    std::shared_ptr<StateCore> state;
    bool await_ready() const { std::lock_guard lock(state->mutex); return state->complete; }
    bool await_suspend(std::coroutine_handle<> coroutine) {
        std::lock_guard lock(state->mutex);
        if (state->complete) {
            return false;
        }
        state->continuations.push_back({coroutine, PromiseManager::currentExecutor()});
        return true;
    }
    Outcome await_resume() const {
        std::lock_guard lock(state->mutex);
        if (state->cancelled) {
            return Outcome::Cancelled;
        }
        if (state->error) {
            return Outcome::Rejected;
        }
        return Outcome::Resolved;
    }
};

// A child Promise awaited by a frame. It is in the frame's children while
// awaited, so a cancel reaches it; the frame throws Cancelled on resuming.
template<typename Inner> struct AwaitChild {
    std::shared_ptr<StateCore> owner; Inner inner;
    bool await_ready() { return inner.await_ready(); }
    bool await_suspend(std::coroutine_handle<> coroutine) { return inner.await_suspend(coroutine); }
    decltype(auto) await_resume() {
        bool cancelling = false;
        {
            std::lock_guard lock(owner->mutex);
            auto& children = owner->children;
            for (auto it = children.begin(); it != children.end(); ++it) {
                if (*it == inner.state) {
                    children.erase(it);
                    break;
                }
            }
            cancelling = owner->cancelling;
        }
        if (cancelling) {
            throw Cancelled{};
        }
        return inner.await_resume();
    }
};

// A delay awaited by a frame. Its timer is the frame's stop: a cancel brings
// it due now, and the frame throws Cancelled on resuming.
struct AwaitDelay {
    std::shared_ptr<StateCore> owner; std::chrono::steady_clock::duration duration;
    bool await_ready() const {
        std::lock_guard lock(owner->mutex); return owner->cancelling || duration <= duration.zero();
    }
    bool await_suspend(std::coroutine_handle<> coroutine) {
        std::lock_guard lock(owner->mutex);
        if (owner->cancelling) {
            return false;
        }
        auto& manager = PromiseManager::instance();
        const std::uint64_t timer = manager.scheduleAfter(duration, coroutine, PromiseManager::currentExecutor());
        owner->onCancel = [timer] { PromiseManager::instance().expire(timer); };
        return true;
    }
    void await_resume() {
        bool cancelling = false;
        {
            std::lock_guard lock(owner->mutex);
            owner->onCancel = nullptr;
            cancelling = owner->cancelling;
        }
        if (cancelling) {
            throw Cancelled{};
        }
    }
};

// Any other awaitable: it runs as before, and the frame throws Cancelled on resuming.
template<typename Inner> struct AwaitOther {
    std::shared_ptr<StateCore> owner; Inner inner;
    bool await_ready() { return inner.await_ready(); }
    template<typename Handle> auto await_suspend(Handle coroutine) { return inner.await_suspend(coroutine); }
    decltype(auto) await_resume() {
        bool cancelling = false;
        {
            std::lock_guard lock(owner->mutex);
            cancelling = owner->cancelling;
        }
        if (cancelling) {
            throw Cancelled{};
        }
        return inner.await_resume();
    }
};

// Makes Promises a frame's children before it awaits them, so a cancel reaches
// them all at once (PromiseGroup::all, whose members run in parallel).
struct Adopt { std::vector<std::shared_ptr<StateCore>> children; };
}

template<typename T = void>
class Promise {
public:
    using State = Detail::PromiseState<T>;
    using Result = Detail::CoroutineResult<T>;
    struct promise_type : Result {
        Promise get_return_object() { return Promise(this->state); }
        Detail::InitialSchedule initial_suspend() const noexcept { return {}; }
        Detail::FinalSchedule<State> final_suspend() const noexcept { return {this->state}; }
        void unhandled_exception() noexcept {
            std::lock_guard lock(this->state->mutex); this->state->error = std::current_exception();
        }
        // Every co_await in a Promise body is a point where a cancel is seen.
        // Nothing changes unless someone cancels.
        template<typename Awaitable> auto await_transform(Awaitable&& awaitable) {
            using Plain = std::decay_t<Awaitable>;
            if constexpr (Detail::IsPromise<Plain>::value) {
                auto inner = awaitable.operator co_await();
                bool cancelling = false;
                {
                    std::lock_guard lock(this->state->mutex);
                    this->state->children.push_back(inner.state);
                    cancelling = this->state->cancelling;
                }
                if (cancelling) {
                    Detail::cancel(inner.state);
                }
                return Detail::AwaitChild<decltype(inner)>{this->state, std::move(inner)};
            } else if constexpr (std::is_same_v<Plain, Detail::Adopt>) {
                bool cancelling = false;
                {
                    std::lock_guard lock(this->state->mutex);
                    for (const auto& child : awaitable.children) {
                        this->state->children.push_back(child);
                    }
                    cancelling = this->state->cancelling;
                }
                if (cancelling) {
                    for (const auto& child : awaitable.children) {
                        Detail::cancel(child);
                    }
                }
                return std::suspend_never{};
            } else if constexpr (std::is_same_v<Plain, Async::Delay>) {
                return Detail::AwaitDelay{this->state, awaitable.duration};
            } else if constexpr (requires { std::forward<Awaitable>(awaitable).operator co_await(); }) {
                auto inner = std::forward<Awaitable>(awaitable).operator co_await();
                return Detail::AwaitOther<decltype(inner)>{this->state, std::move(inner)};
            } else {
                return Detail::AwaitOther<Awaitable>{this->state, std::forward<Awaitable>(awaitable)};
            }
        }
    };

    // Explicitly settles a leaf Promise from an event callback. Copies share
    // one state, and the first resolve/reject operation wins atomically.
    class Source {
    public:
        Source() : state(std::make_shared<State>()) {}
        Promise promise() const { return Promise(state); }
        bool complete() const {
            std::lock_guard lock(state->mutex); return state->complete;
        }
        template<typename U> requires (!std::is_void_v<T>)
        void resolve(U&& value) const {
            Detail::settle(state, [&] {
                state->value.emplace(std::forward<U>(value));
            });
        }
        void resolve() const requires std::is_void_v<T> { Detail::finish(state); }
        void reject(std::exception_ptr error) const {
            Detail::settle(state, [&] {
                state->error = std::move(error);
            });
        }
        template<typename Error> void reject(Error&& error) const {
            reject(std::make_exception_ptr(std::forward<Error>(error)));
        }
        // The leaf's stop: runs once, on the cancelling thread, when the Promise
        // is cancelled (at once if it already was). The leaf then settles
        // Cancelled. Undo is not its job; it only stops the act.
        void onCancel(std::function<void()> stop) const {
            {
                std::lock_guard lock(state->mutex);
                if (!state->cancelling) {
                    state->onCancel = std::move(stop);
                    return;
                }
            }
            stop();
        }
        // Identity: two Sources are equal when they share one state (copies
        // of the same Source), so a registry can unregister a waiter.
        bool operator==(const Source&) const = default;
    private:
        std::shared_ptr<State> state;
    };

    Promise() = default;
    bool valid() const noexcept { return static_cast<bool>(state); }
    bool ready() const { if (!state) return false; std::lock_guard lock(state->mutex); return state->complete; }

    // Asks this Promise, and every Promise below it, to stop. Idempotent, from
    // any thread. co_await the result to wait until every leaf has unwound; on
    // a settled Promise it returns that outcome at once. Final: a cancelled
    // Promise is not resumed; continuing means a new Promise.
    Detail::Settlement cancel() const { requireState(); Detail::cancel(state); return {state}; }
    bool cancelling() const { if (!state) return false; std::lock_guard lock(state->mutex); return state->cancelling && !state->complete; }
    bool cancelled() const { if (!state) return false; std::lock_guard lock(state->mutex); return state->cancelled; }

    void wait() const {
        requireState(); auto& manager = PromiseManager::instance();
        if (manager.isPromiseThread() || manager.isMainThread())
            throw std::logic_error("Promise::wait() cannot block an async executor; use co_await.");
        std::unique_lock lock(state->mutex);
        state->settled.wait(lock, [this] { return state->complete; });
        if (state->error) std::rethrow_exception(state->error);
    }
    T get() const requires (!std::is_void_v<T>) { wait(); std::lock_guard lock(state->mutex); return Detail::consume(*state); }
    void get() const requires std::is_void_v<T> { wait(); }

    struct Awaiter {
        std::shared_ptr<State> state;
        bool await_ready() const { std::lock_guard lock(state->mutex); return state->complete; }
        bool await_suspend(std::coroutine_handle<> coroutine) {
            std::lock_guard lock(state->mutex); if (state->complete) return false;
            state->continuations.push_back({coroutine, PromiseManager::currentExecutor()}); return true;
        }
        T await_resume() requires (!std::is_void_v<T>) {
            std::lock_guard lock(state->mutex); if (state->error) std::rethrow_exception(state->error); return Detail::consume(*state);
        }
        void await_resume() requires std::is_void_v<T> {
            std::lock_guard lock(state->mutex); if (state->error) std::rethrow_exception(state->error);
        }
    };
    Awaiter operator co_await() const { requireState(); return {state}; }

private:
    explicit Promise(std::shared_ptr<State> value) : state(std::move(value)) {}
    void requireState() const { if (!state) throw std::logic_error("Operation requires a valid Promise."); }
    std::shared_ptr<State> state;
};

// A heterogeneous completion group is represented internally by void adapters;
// the original typed promises continue to own and expose their results.
class PromiseGroup {
public:
    PromiseGroup() = default;
    PromiseGroup(std::initializer_list<Promise<void>> list) {
        for (const auto& p : list) {
            add(p);
        }
    }
    // `source` names the member in the group's Error ("HomeCamera").
    template<typename T> void add(Promise<T> promise, std::string source = {}) {
        members.push_back(asVoid(std::move(promise)));
        sources.push_back(std::move(source));
    }
    bool empty() const noexcept { return members.empty(); }
    std::size_t size() const noexcept { return members.size(); }
    void wait() const { for (const auto& member : members) member.wait(); }
    // Settles once every member has settled, resolved or rejected. If any
    // were rejected it then throws one Error whose causes are each rejection
    // (in add order), by its member's source. A failure never leaves the
    // other members unawaited.
    // Cancelling it cancels every member at once, and it settles Cancelled
    // once every member has settled.
    Promise<void> all() const {
        Detail::Adopt adopt;
        for (const auto& member : members) {
            adopt.children.push_back(member.operator co_await().state);
        }
        co_await adopt;
        Error failed;
        for (std::size_t i = 0; i < members.size(); ++i) {
            try {
                co_await members[i];
            }
            catch (...) {
                failed.because(Error::From(std::current_exception()).by(sources[i]));
            }
        }
        if (!failed.causes.empty()) {
            throw failed;
        }
    }
private:
    template<typename T> static Promise<void> asVoid(Promise<T> promise) {
        co_await promise;
    }
    std::vector<Promise<void>> members;
    std::vector<std::string> sources;   // one per member; may be empty
};

namespace Async {
inline Promise<void> WaitAll(std::initializer_list<Promise<void>> promises) {
    PromiseGroup group(promises);
    co_await group.all();
}
struct SwitchExecutor {
    AsyncExecutor target;
    bool await_ready() const noexcept { return PromiseManager::currentExecutor() == target; }
    void await_suspend(std::coroutine_handle<> coroutine) const { PromiseManager::instance().schedule(coroutine, target); }
    void await_resume() const noexcept {}
};
// GUI publication is a discrete callback, never a coroutine executor switch.
template<typename Function> void postMain(Function&& function) {
    MainDispatch::instance().post(std::forward<Function>(function));
}
inline SwitchExecutor promiseThread() { return {AsyncExecutor::Promise}; }

struct Delay {
    std::chrono::steady_clock::duration duration;
    bool await_ready() const noexcept { return duration <= duration.zero(); }
    void await_suspend(std::coroutine_handle<> coroutine) const {
        PromiseManager::instance().scheduleAfter(duration, coroutine, PromiseManager::currentExecutor());
    }
    void await_resume() const noexcept {}
};
template<typename Rep, typename Period> Delay delay(std::chrono::duration<Rep, Period> duration) {
    return {std::chrono::duration_cast<std::chrono::steady_clock::duration>(duration)};
}

namespace Detail {
// A coroutine lambda's frame refers to its closure object; it does not own a
// second copy of the captures. Keep that closure in this outer coroutine's
// frame until the promise returned by the callable has finished.
template<typename Function>
Promise<void> own(Function function) {
    co_await std::invoke(function);
}
}

template<typename Function> void Do(Function&& function) {
    using OwnedFunction = std::decay_t<Function>;
    [[maybe_unused]] auto root = Detail::own(
        OwnedFunction(std::forward<Function>(function)));
}
}
}
