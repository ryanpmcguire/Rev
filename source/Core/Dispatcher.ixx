module;

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>
#include <memory>
#include <atomic>
#include <mutex>
#include <type_traits>
#include <utility>
#include <unordered_set>

export module Rev.Core.Dispatcher;
import Rev.Core.MainDispatch;

export namespace Rev::Core {

    // Tickets: owner keys that are not an object's address. The Dispatcher only
    // ever compares an owner (never dereferences it), so any unique value works.
    // `this` is the usual owner; use a ticket instead when a subscriber may be
    // destroyed and a new one built at the same address before the next tell()
    // (unsubscribe is drained lazily, by owner, at that tell, so it would also
    // remove the newcomer's listener). A ticket is odd, so it never equals an
    // aligned object address. One non-template base, so the state is shared by
    // every Dispatcher<E>: a ticket is unique across all of them. The counter
    // only rises, so a released ticket is never issued again (a late drain of
    // it can never hit a newer subscriber); the set records the live ones.
    // Thread-safe. Usage: `void* const ticket = Dispatcher<E>::newTicket();`,
    // listen/unsubscribe with it, then `releaseTicket(ticket)` when done.
    struct DispatcherTickets {
        static void* newTicket() {
            std::lock_guard lock(ticketMutex);
            void* ticket = reinterpret_cast<void*>(static_cast<std::uintptr_t>((++ticketsIssued << 1) | 1u));
            liveTickets.insert(ticket);
            return ticket;
        }
        static void releaseTicket(void* ticket) {
            std::lock_guard lock(ticketMutex);
            liveTickets.erase(ticket);
        }
        static bool isTicket(void* owner) {
            std::lock_guard lock(ticketMutex);
            return liveTickets.contains(owner);
        }
    private:
        static inline std::mutex ticketMutex;
        static inline std::uint64_t ticketsIssued = 0;
        static inline std::unordered_set<void*> liveTickets;
    };

    template<typename EventType>
    struct Dispatcher : DispatcherTickets {

        static constexpr size_t ListenerKeySize = 32;
        using ListenerKey = std::array<std::byte, ListenerKeySize>;

        // One subscription: the callback plus the address of whoever registered
        // it (its `this`, or a ticket from newTicket()). The owner is how a
        // subscriber later unsubscribes -- a single pointer per listener, no
        // extra allocation. It is only compared, never dereferenced.
        struct Listener {
            void* owner = nullptr;
            std::function<void(EventType&)> fn;
            std::shared_ptr<std::atomic<bool>> active = std::make_shared<std::atomic<bool>>(true);
            bool main = false;
        };

        struct ListenerGroup {
            ListenerKey key{};
            std::vector<Listener> listeners;
        };

        mutable std::recursive_mutex mutex;
        std::vector<ListenerGroup> listenerGroups;
        Dispatcher() = default;
        Dispatcher(const Dispatcher& other) {
            std::lock_guard lock(other.mutex);
            listenerGroups = other.listenerGroups;
            pendingUnsubscribe = other.pendingUnsubscribe;
            for (auto& group : listenerGroups) for (auto& listener : group.listeners)
                listener.active = std::make_shared<std::atomic<bool>>(listener.active->load());
        }
        Dispatcher(Dispatcher&& other) {
            std::lock_guard lock(other.mutex);
            listenerGroups = std::move(other.listenerGroups);
            pendingUnsubscribe = std::move(other.pendingUnsubscribe);
            other.listenerGroups.clear();
        }
        Dispatcher& operator=(const Dispatcher& other) {
            if (this == &other) return *this;
            Dispatcher copy(other);
            return *this = std::move(copy);
        }
        Dispatcher& operator=(Dispatcher&& other) {
            if (this == &other) return *this;
            std::scoped_lock lock(mutex, other.mutex);
            for (auto& group : listenerGroups) for (auto& listener : group.listeners) *listener.active = false;
            listenerGroups = std::move(other.listenerGroups);
            pendingUnsubscribe = std::move(other.pendingUnsubscribe);
            other.listenerGroups.clear();
            return *this;
        }
        ~Dispatcher() { for (auto& group : listenerGroups) for (auto& listener : group.listeners) *listener.active = false; }

        // Deferred unsubscription. tell() iterates a group's listener vector by reference,
        // so a listener that unsubscribes mid-dispatch (a common, legitimate thing — e.g. a
        // one-shot subscriber that fires then detaches) would invalidate that iteration. So
        // unsubscribe() never removes inline — it only queues here, and tell() drains the
        // queue before it walks. The vector is therefore never mutated under a dispatch.
        std::vector<void*> pendingUnsubscribe;

        template<typename Owner>
        static ListenerKey listenerKey(void (Owner::*func)(EventType&)) {
            static_assert(sizeof(func) <= ListenerKeySize, "Member function pointer is larger than Dispatcher::ListenerKey");

            ListenerKey key{};
            std::memcpy(key.data(), &func, sizeof(func));
            return key;
        }

        // Listen
        //--------------------------------------------------

        void listen(
            ListenerKey listenerKey,
            void* owner,
            const std::function<void(EventType&)>& listener,
            bool main = false
        ) {
            std::lock_guard lock(mutex);
            if (tellDepth > 0) {
                pendingListen.push_back({ listenerKey, { owner, listener, std::make_shared<std::atomic<bool>>(true), main } });
                return;
            }
            auto it = std::find_if(
                listenerGroups.begin(),
                listenerGroups.end(),
                [listenerKey](const ListenerGroup& group) {
                    return listenerKey == group.key;
                }
            );

            if (it != listenerGroups.end()) {
                it->listeners.push_back({ owner, listener, std::make_shared<std::atomic<bool>>(true), main });
                return;
            }

            ListenerGroup group;
            group.key = listenerKey;
            group.listeners.push_back({ owner, listener, std::make_shared<std::atomic<bool>>(true), main });
            listenerGroups.push_back(group);
        }

        // Owner-less convenience (a subscription that is never individually removed).
        void listen(
            ListenerKey listenerKey,
            const std::function<void(EventType&)>& listener
        ) {
            listen(listenerKey, nullptr, listener);
        }

        template<typename Owner>
        void listen(
            void (Owner::*func)(EventType&),
            void* owner,
            const std::function<void(EventType&)>& listener
        ) {
            listen(listenerKey(func), owner, listener);
        }

        template<typename Owner>
        void listen(
            void (Owner::*func)(EventType&),
            const std::function<void(EventType&)>& listener
        ) {
            listen(listenerKey(func), nullptr, listener);
        }

        // GUI subscribers receive a copied event in the main-thread mailbox.
        template<typename Owner>
        void listenMain(void (Owner::*func)(EventType&), void* owner,
                        const std::function<void(EventType&)>& listener) {
            static_assert(std::is_copy_constructible_v<EventType>);
            listen(listenerKey(func), owner, listener, true);
        }

        template<typename Enum> requires std::is_enum_v<Enum>
        static ListenerKey enumKey(Enum value) {
            ListenerKey key{};
            static_assert(sizeof(value) <= ListenerKeySize);
            std::memcpy(key.data(), &value, sizeof(value));
            return key;
        }

        template<typename Enum> requires std::is_enum_v<Enum>
        void listen(Enum channel, void* owner, const std::function<void(EventType&)>& listener) {
            listen(enumKey(channel), owner, listener, false);
        }

        template<typename Enum> requires std::is_enum_v<Enum>
        void listenMain(Enum channel, void* owner, const std::function<void(EventType&)>& listener) {
            static_assert(std::is_copy_constructible_v<EventType>);
            listen(enumKey(channel), owner, listener, true);
        }

        // Unsubscribe
        //--------------------------------------------------

        // Queue removal of every listener registered by `owner`. A subscriber calls this
        // with its own `this` (or its ticket) as it is destroyed; a listener may even call it from inside
        // its own callback. Removal is always deferred (drained at the next tell(), before
        // it walks), so it never disturbs a dispatch in flight or holds a dangling callback.
        void unsubscribe(void* owner) {
            if (!owner) { return; }
            std::lock_guard lock(mutex);
            for (auto& group : listenerGroups) for (auto& listener : group.listeners)
                if (listener.owner == owner) *listener.active = false;
            pendingListen.erase(std::remove_if(pendingListen.begin(), pendingListen.end(),
                [owner](const std::pair<ListenerKey, Listener>& entry) { return entry.second.owner == owner; }),
                pendingListen.end());
            pendingUnsubscribe.push_back(owner);
        }

        void removeOwner(void* owner) {
            for (auto& group : listenerGroups) {
                auto& listeners = group.listeners;
                listeners.erase(
                    std::remove_if(
                        listeners.begin(),
                        listeners.end(),
                        [owner](const Listener& l) { return l.owner == owner && !*l.active; }
                    ),
                    listeners.end()
                );
            }
        }

        // Tell
        //--------------------------------------------------

        // tell() walks the listener vector by reference, without the lock while callbacks run.
        // While any tell is walking (tellDepth > 0), listen() queues here and unsubscribe()
        // only queues, so neither listenerGroups nor any listeners vector is mutated under a
        // walk, from this thread or another. The outermost next tell() drains both first.
        size_t tellDepth = 0;
        std::vector<std::pair<ListenerKey, Listener>> pendingListen;

        void tell(ListenerKey tellingKey, EventType& event) {
            std::vector<Listener>* listeners = nullptr;
            {
                std::lock_guard lock(mutex);
                if (tellDepth == 0) {
                    for (void* owner : pendingUnsubscribe) removeOwner(owner);
                    pendingUnsubscribe.clear();
                    std::vector<std::pair<ListenerKey, Listener>> added = std::move(pendingListen);
                    pendingListen.clear();
                    for (auto& entry : added) listen(entry.first, entry.second.owner, entry.second.fn, entry.second.main);
                }
                auto it = std::find_if(listenerGroups.begin(), listenerGroups.end(),
                    [&](const ListenerGroup& group) { return group.key == tellingKey; });
                if (it == listenerGroups.end()) return;
                listeners = &it->listeners;
                ++tellDepth;
            }
            try {
                for (const Listener& listener : *listeners) {
                    if (!*listener.active) continue;
                    if (listener.main) {
                        if constexpr (std::is_copy_constructible_v<EventType>) {
                            MainDispatch::instance().post([listener, event]() mutable {
                                if (*listener.active) listener.fn(event);
                            });
                        }
                    } else {
                        listener.fn(event);
                    }
                }
            } catch (...) {
                std::lock_guard lock(mutex);
                --tellDepth;
                throw;
            }
            std::lock_guard lock(mutex);
            --tellDepth;
        }

        template<typename Owner>
        void tell(void (Owner::*func)(EventType&), EventType& event) {
            tell(listenerKey(func), event);
        }

        template<typename Enum> requires std::is_enum_v<Enum>
        void tell(Enum channel, EventType& event) {
            tell(enumKey(channel), event);
        }
    };
}
