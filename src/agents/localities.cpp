//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/hpx_finalize.hpp>
#include <hpx/include/process.hpp>
#include <hpx/modules/supervision.hpp>
#include <hpx/supervision_dispatch.hpp>

#include "agents/localities.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Supervision turns force_disconnect on, see HPX's CMakeLists.txt
#if !defined(HPX_HAVE_FORCE_DISCONNECT)
#error "the demonstrator needs HPX with HPX_WITH_SUPERVISION=ON"
#endif

namespace agents::detail {

    // On a started locality: its supervision, and whether the hub has asked
    // it to leave. The request may come before run_started_locality() has
    // started the supervision; the locality leaves once both are there.
    struct leave_request
    {
        hpx::spinlock mtx;
        std::optional<hpx::supervision::registry> registry;
        std::uint64_t epoch = 0;
        bool requested = false;
        bool leaving = false;
    };

    leave_request& get_leave_request()
    {
        static leave_request request;
        return request;
    }

    // Leaves on purpose: tells the hub that this locality ends normally, and
    // disconnects.
    void leave(
        hpx::supervision::registry const& registry, std::uint64_t const epoch)
    {
        // Leaving can hang: now and then hpx::disconnect doesn't return (seen
        // on the card, for a locality that had joined shortly before). The
        // hub can end the process if it runs on the same machine, but on
        // another host it can only end ssh, and the program there would stay.
        // So this locality ends itself if it hasn't left after half of the
        // time the hub waits. This needs a thread of the operating system:
        // the HPX threads may be the ones that hang.
        std::uint32_t const here = hpx::get_locality_id();
        std::thread([here, timeout = locality_options{}.leave_timeout / 2]() {
            std::this_thread::sleep_for(timeout);
            std::fprintf(
                stderr, "locality %u: leaving takes too long, ending\n", here);
            std::_Exit(EXIT_FAILURE);
        }).detach();

        hpx::supervision::publish_event(hpx::launch::sync, registry,
            hpx::supervision::event::completed, epoch);
        hpx::supervision::finalize();

        hpx::error_code ec(hpx::throwmode::lightweight);
        hpx::disconnect(ec);
    }

    // Starts leaving once the hub has asked for it and the supervision runs,
    // in a thread of its own: the hub's request returns at once, and the
    // locality's hpx_main has returned already.
    void leave_if_ready(std::unique_lock<hpx::spinlock> l)
    {
        leave_request& request = get_leave_request();
        if (!request.requested || !request.registry || request.leaving)
            return;
        request.leaving = true;
        hpx::supervision::registry registry = *request.registry;
        std::uint64_t const epoch = request.epoch;
        l.unlock();

        hpx::post([registry = std::move(registry), epoch]() {
            leave(registry, epoch);
        });
    }

    // Called by the hub. A second request is ignored.
    void request_leave()
    {
        leave_request& request = get_leave_request();
        std::unique_lock<hpx::spinlock> l(request.mtx);
        request.requested = true;
        leave_if_ready(std::move(l));
    }

    // Called by run_started_locality() once the supervision runs
    void supervision_started(
        hpx::supervision::registry registry, std::uint64_t const epoch)
    {
        leave_request& request = get_leave_request();
        std::unique_lock<hpx::spinlock> l(request.mtx);
        request.registry = std::move(registry);
        request.epoch = epoch;
        leave_if_ready(std::move(l));
    }

    // The registry refers to this locality's supervision: release it before
    // HPX ends, not when the static object is destroyed
    void forget_supervision()
    {
        leave_request& request = get_leave_request();
        std::lock_guard<hpx::spinlock> l(request.mtx);
        request.registry.reset();
    }

    // Ends this process at once, as a crash would: no answer, no goodbye.
    // SIGKILL can't be caught, so nothing of HPX runs any more.
    void crash()
    {
        std::raise(SIGKILL);
    }

    // Sets how long supervision waits for an answer before it takes a
    // locality for gone. HPX offers this only for tests, its default is 60 s.
    // It has to be set before supervision starts.
    void set_detection_time(std::chrono::milliseconds detect)
    {
        if (detect.count() != 0)
        {
            hpx::supervision::testing::
                set_failure_detection_poll_timeout_for_testing(detect);
        }
    }
}    // namespace agents::detail

// The hub calls these on a started locality, to let it end or to kill it
HPX_PLAIN_ACTION(agents::detail::request_leave, agents_request_leave_action)
HPX_PLAIN_ACTION(agents::detail::crash, agents_crash_action)

// The started localities, which the hub uses from its own locality
HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::started_localities>,
    agents_started_localities)
HPX_REGISTER_ACTION(agents::server::started_localities::alive_action,
    agents_started_alive_action)
HPX_REGISTER_ACTION(agents::server::started_localities::started_action,
    agents_started_started_action)
HPX_REGISTER_ACTION(
    agents::server::started_localities::gone_action, agents_started_gone_action)
HPX_REGISTER_ACTION(agents::server::started_localities::start_action,
    agents_started_start_action)
HPX_REGISTER_ACTION(agents::server::started_localities::when_gone_action,
    agents_started_when_gone_action)
HPX_REGISTER_ACTION(
    agents::server::started_localities::wait_until_unusable_action,
    agents_started_wait_until_unusable_action)
HPX_REGISTER_ACTION(agents::server::started_localities::leaving_action,
    agents_started_leaving_action)
HPX_REGISTER_ACTION(agents::server::started_localities::leave_action,
    agents_started_leave_action)
HPX_REGISTER_ACTION(
    agents::server::started_localities::kill_action, agents_started_kill_action)
HPX_REGISTER_ACTION(agents::server::started_localities::finish_action,
    agents_started_finish_action)
HPX_REGISTER_ACTION(agents::server::started_localities::occupy_action,
    agents_started_occupy_action)
HPX_REGISTER_ACTION(agents::server::started_localities::release_action,
    agents_started_release_action)

namespace agents {

    // The localities that locality 0 has started, and the HPX supervision
    // that watches them. Only server::started_localities uses this, see the
    // client in localities.hpp for what the functions do.
    class localities
    {
    public:
        // Starts the supervision of this locality, which the localities that
        // are started later join.
        explicit localities(locality_options options);

        // Calls finish() if that hasn't happened yet
        ~localities();

        localities(localities const&) = delete;
        localities& operator=(localities const&) = delete;

        hpx::supervision::joined_peer start(bool for_agents) const;
        std::vector<hpx::supervision::joined_peer> alive() const;
        std::size_t started() const;
        std::size_t gone() const;

        // An empty future for a locality that wasn't started here
        hpx::shared_future<hpx::id_type> when_gone(
            hpx::id_type const& locality) const;
        bool wait_until_unusable(hpx::id_type const& locality) const;
        std::shared_ptr<void> occupy(hpx::id_type const& locality) const;
        bool leaving(hpx::id_type const& locality) const;
        hpx::future<void> leave(hpx::id_type const& locality) const;
        bool kill(hpx::id_type const& locality) const;

        // Asks all localities that are still there to leave, and waits until
        // they have ended. Does nothing the second time.
        void finish();

    private:
        struct data;    // the state, shared with the callbacks
        std::shared_ptr<data> data_;
    };

    namespace process = hpx::components::process;

    namespace {

        // The agents on a started locality, and whether it is about to leave.
        // Guarded by the mutex of localities::data.
        struct occupancy
        {
            std::size_t agents = 0;
            bool leaving = false;

            // set once the locality is leaving and has no agent any more
            hpx::promise<void> empty;
            hpx::shared_future<void> when_empty = empty.get_future();
            bool empty_set = false;

            void set_empty_if_done()
            {
                if (leaving && agents == 0 && !empty_set)
                {
                    empty_set = true;
                    empty.set_value();
                }
            }
        };

        // Becomes ready when a started locality is gone. Set by supervision
        // for a locality that was lost, and by localities::leave for one
        // that has left, whichever comes first.
        struct gone_state
        {
            hpx::promise<hpx::id_type> promise;
            hpx::shared_future<hpx::id_type> future = promise.get_future();
            std::atomic<bool> set{false};

            // Set once nothing of the locality is left in AGAS. A locality
            // that is started while one that is gone is still listed there
            // tries to reach it, and waits until its own timeout.
            hpx::promise<void> cleaned_promise;
            hpx::shared_future<void> cleaned = cleaned_promise.get_future();

            // whether the hub has killed it, for tests
            std::atomic<bool> killed{false};

            // whether it has left on purpose: it told supervision that it has
            // ended (event::completed). Otherwise it was lost.
            std::atomic<bool> left{false};

            // whether clean_up() has started, which runs only once
            std::atomic<bool> cleaning{false};

            // Whether supervision suspects the locality: it has missed
            // heartbeats, and is about to be taken for lost
            // (event::losing_locality). It may still recover. Guarded by
            // suspicion_mtx, changes are announced on suspicion_cv, as is
            // the locality being gone.
            hpx::spinlock suspicion_mtx;
            hpx::condition_variable_any suspicion_cv;
            bool suspected = false;

            // Records whether the locality is suspected, and wakes up those
            // waiting in wait_until_unusable(). Doesn't block for long, so
            // supervision's observer may call it.
            void suspect(bool const value)
            {
                {
                    std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                    suspected = value;
                }
                suspicion_cv.notify_all();
            }

            bool is_suspected()
            {
                std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                return suspected;
            }

            // Waits until the locality is suspected or gone, at most for the
            // given time. Returns whether it is.
            bool wait_until_unusable(std::chrono::milliseconds const timeout)
            {
                std::unique_lock<hpx::spinlock> l(suspicion_mtx);
                return suspicion_cv.wait_for(
                    l, timeout, [&] { return suspected || future.is_ready(); });
            }

            // Returns false if it was set already
            bool set_gone(hpx::id_type const& id)
            {
                // Only decides who sets the promise, see request_leave()
                if (set.exchange(true, std::memory_order_relaxed))
                    return false;
                promise.set_value(id);

                // Those waiting in wait_until_unusable() wake up as well.
                // Taking the lock once orders this after a waiter that has
                // just checked the future, but not started to wait yet: it
                // can't miss the notification.
                {
                    std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                }
                suspicion_cv.notify_all();
                return true;
            }

            // Removes what is left of a locality that is gone from AGAS: its
            // entry, and the name of its supervision registry. A locality that
            // has left has removed both itself already, and supervision removes
            // the name of one that it fenced. That may not have happened yet
            // when this runs, though, and removing a name twice does no harm.
            void clean_up(hpx::id_type const& id)
            {
                // Only decides who cleans up, see set_gone()
                if (cleaning.exchange(true, std::memory_order_relaxed))
                    return;

                std::vector<hpx::id_type> const listed =
                    hpx::find_all_localities();
                if (std::ranges::find(listed, id) != listed.end())
                {
                    hpx::error_code ec(hpx::throwmode::lightweight);
                    hpx::force_disconnect(id, ec);
                }

                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::agas::unregister_name(hpx::launch::sync,
                    hpx::supervision::registry_name(
                        hpx::naming::get_locality_id_from_id(id)),
                    ec);

                cleaned_promise.set_value();
            }
        };

        // A locality that the hub has started
        struct started_locality
        {
            hpx::id_type id;

            // the process that runs it. With ssh, this is ssh on this
            // machine, which ends together with the locality.
            process::child child;

            // ready when the locality is gone
            std::shared_ptr<gone_state> on_gone;
            hpx::shared_future<hpx::id_type> gone = on_gone->future;

            // shared by the copies of this entry
            std::shared_ptr<occupancy> occupied = std::make_shared<occupancy>();

            // What the hub's join of the locality returned (see start()). The
            // hub leaves it again once the locality is gone (see leave() and
            // the destructor): each join holds a reference to the locality's
            // entry in the hub's registry, which only a leave releases.
            hpx::supervision::joined_peer joined;

            // false for the hub's own locality, which gets no agents
            bool for_agents = true;
        };

        // Waits until the process of a locality has ended, and ends it if it
        // takes longer than the given time. A locality that leaves can hang
        // while it ends: HPX may crash then, and its handler of the crash
        // waits for good.
        void wait_for_end(process::child& child, std::chrono::seconds timeout)
        {
            // the futures hold an error if the process is already gone
            hpx::future<int> exited = child.wait_for_exit();
            if (exited.wait_for(timeout) != hpx::future_status::ready)
            {
                child.terminate().wait();
                exited.wait();
            }
        }
    }    // namespace

    struct localities::data
    {
        explicit data(locality_options o)
          : options(std::move(o))
        {
        }

        locality_options const options;

        // the supervision of this locality, which the others join
        hpx::supervision::registry registry;

        // serializes start(): the localities are started one after the
        // other, each on the next host in turn
        hpx::mutex start_mtx;
        std::size_t next_host = 0;

        // the started localities
        mutable hpx::mutex mtx;
        std::vector<started_locality> started;

        // whether finish() has run
        std::atomic<bool> finished{false};
    };

    localities::localities(locality_options options)
      : data_(std::make_shared<data>(std::move(options)))
    {
        // There are no other localities yet, so this finds nobody to join.
        // The hub joins each locality it starts later itself, once that
        // locality's supervision runs (see start()), and leaves it again
        // once it is gone. So it joins nobody else, and nobody it doesn't
        // know of: no auto_join.
        detail::set_detection_time(data_->options.detect);
        data_->registry = hpx::supervision::init(hpx::launch::sync);
    }

    localities::~localities()
    {
        finish();
    }

    void localities::finish()
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        // Only orders the calls, it publishes nothing: the mutex below does
        if (d->finished.exchange(true, std::memory_order_relaxed))
            return;

        std::vector<started_locality> started;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            started = d->started;
        }

        // The localities that are still there end together with this one:
        // hpx::finalize on locality 0 shuts all of them down, and their
        // supervision stops by itself then. Before that, all that may still
        // run has to be one of them:
        //
        // - One that leaves ends on its own (leave()): wait for it.
        // - One that supervision took for lost may still run, for instance
        //   if it didn't answer in time: end it.
        // - One that was killed has ended, supervision may not have noticed
        //   it yet.
        auto const ends_before = [](started_locality const& s) {
            // flags only: the futures waited for below synchronize
            return s.gone.is_ready() ||
                s.on_gone->killed.load(std::memory_order_relaxed) ||
                s.occupied->leaving;
        };
        for (started_locality& s : started)
        {
            if (!ends_before(s))
                continue;
            if (s.occupied->leaving)
                s.gone.wait_for(d->options.leave_timeout);
            else if (s.gone.is_ready() &&
                !s.on_gone->left.load(std::memory_order_acquire))
                s.child.terminate().wait();
            wait_for_end(s.child, d->options.leave_timeout);
        }

        // A locality that left has removed itself from AGAS. One that is
        // still listed there ended otherwise: it was killed, and supervision
        // hasn't noticed it yet. Without removing it, hpx::finalize would try
        // to reach it, and fail. clean_up() runs only once, so this does
        // nothing for those supervision has removed already.
        for (started_locality const& s : started)
        {
            if (ends_before(s))
            {
                s.on_gone->set_gone(s.id);
                s.on_gone->clean_up(s.id);
            }
        }
        for (started_locality const& s : started)
        {
            if (ends_before(s))
                s.on_gone->cleaned.wait();
        }

        // Leave the joins of start() that leave() hasn't left already. The
        // localities are gone by now, so most of them are evicted, and there
        // is nothing to release for those; the others are released here.
        // Errors are ignored: nothing depends on them anymore.
        for (started_locality const& s : started)
        {
            if (!s.occupied->leaving)
                d->registry.leave(s.id, s.joined).wait();
        }

        // Supervision here isn't finalized: the started localities that are
        // still there watch it until hpx::finalize ends them, and would take
        // this locality for lost. hpx::finalize stops it as well.
    }

    hpx::supervision::joined_peer localities::start(bool const for_agents) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->start_mtx);
        locality_options const& options = d->options;
        auto const deadline =
            std::chrono::steady_clock::now() + options.start_timeout;

        // A new locality joins the supervision of all others it finds, and
        // waits for those that are gone but still listed until its own
        // timeout. So first wait until those that are gone, or were killed
        // and will be gone soon, are cleaned up.
        std::vector<hpx::shared_future<void>> pending;
        {
            std::lock_guard<hpx::mutex> l2(d->mtx);
            for (started_locality const& s : d->started)
            {
                // a flag only: the future waited for below synchronizes
                if (s.gone.is_ready() ||
                    s.on_gone->killed.load(std::memory_order_relaxed))
                    pending.push_back(s.on_gone->cleaned);
            }
        }
        if (hpx::wait_all_for(hpx::chrono::steady_duration(
                                  deadline - std::chrono::steady_clock::now()),
                pending) != hpx::future_status::ready)
        {
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::localities::start",
                "localities that are gone weren't cleaned up within {} s",
                options.start_timeout.count());
        }

        // It connects to this one, and runs hpx_main as well: there it
        // calls run_started_locality()
        std::vector<std::string> arguments = options.arguments;
        arguments.emplace_back("--hpx:connect");

        // launch_connecting_locality waits without a limit until the
        // locality has connected, so it runs in a task of its own
        std::string host;
        if (!options.hosts.empty())
        {
            host = options.hosts[d->next_host++ % options.hosts.size()];
        }
        hpx::future<process::child> launched = hpx::async([=]() {
            if (host.empty())
            {
                return process::launch_connecting_locality(
                    options.program, arguments);
            }
            return process::launch_connecting_locality(
                process::on_host(host, hpx::process::ssh(options.ssh_options)),
                options.program, arguments);
        });

        if (launched.wait_until(deadline) != hpx::future_status::ready)
        {
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::localities::start",
                "a new locality on {} hasn't connected within {} s",
                host.empty() ? "this machine" : host,
                options.start_timeout.count());
        }
        process::child child = launched.get();

        // The new locality tells its id when it has connected, so it is
        // known once launch_connecting_locality has returned. The process
        // component lives here, so asking for it doesn't wait.
        hpx::id_type const id = child.locality(hpx::launch::sync);
        if (!id)
        {
            HPX_THROW_EXCEPTION(hpx::error::invalid_status,
                "agents::localities::start",
                "the new locality on {} wasn't found",
                host.empty() ? "this machine" : host);
        }

        // Join the new locality. Its supervision may not run yet: it starts
        // in run_started_locality(), after the locality has connected.
        // discover_and_join() waits until the name of its registry is known
        // (within the first half of the remaining time), and joins it then.
        // A locality that hasn't been joined in time isn't returned; a join
        // that completes later is left again by discover_and_join() itself.
        auto const remaining = deadline - std::chrono::steady_clock::now();
        std::vector<hpx::supervision::discovered_peer> const discovered =
            hpx::supervision::discover_and_join(d->registry,
                hpx::supervision::discovery_policy::only({id}),
                hpx::chrono::steady_duration(remaining));
        if (discovered.empty())
        {
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::localities::start",
                "the new locality {} hasn't been joined within {} s", id,
                options.start_timeout.count());
        }
        hpx::supervision::joined_peer const joined =
            discovered.front().joined();
        std::uint64_t const join_epoch = joined.join_epoch;

        // Supervision mirrors the state of the joined locality here. Once
        // it has ended, or doesn't answer any more, the promise is set.
        auto const gone = std::make_shared<gone_state>();
        hpx::supervision::register_observer(
            id,
            [=](hpx::supervision::lifecycle_event_notification const& n) {
                // Supervision suspects it: no new agents go there (see
                // alive()). It may still recover, then it is running again
                // in the same epoch. Only a terminal event makes it gone.
                if (n.event == hpx::supervision::event::losing_locality)
                {
                    gone->suspect(true);
                    return true;    // keep watching
                }
                if (!hpx::supervision::is_terminal(n.event))
                {
                    if (n.event == hpx::supervision::event::running)
                        gone->suspect(false);    // it has recovered
                    return true;                 // keep watching
                }

                // It has left on purpose: it disconnects, and removes itself
                // from AGAS. What may be left of it is removed once its
                // process has ended (see leave() and the destructor).
                if (n.event == hpx::supervision::event::completed)
                {
                    // Release, before gone is set: whoever sees the
                    // locality gone sees whether it left, too.
                    gone->left.store(true, std::memory_order_release);
                    gone->set_gone(id);
                    return false;    // nothing more to watch
                }

                if (gone->set_gone(id))
                {
                    // A locality that was lost has to be removed from AGAS and
                    // from the connections, or locality 0 tries to reach it
                    // when it ends, and new localities when they start. That
                    // takes a while, and the callback must not block.
                    hpx::post([id, gone]() { gone->clean_up(id); });
                }
                return false;    // nothing more to watch
            },
            join_epoch);

        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            d->started.push_back(started_locality{.id = id,
                .child = std::move(child),
                .on_gone = gone,
                .joined = joined,
                .for_agents = for_agents});
        }
        return joined;
    }

    std::vector<hpx::supervision::joined_peer> localities::alive() const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        std::vector<hpx::supervision::joined_peer> result;
        for (started_locality const& s : d->started)
        {
            if (s.for_agents && !s.gone.is_ready() && !s.occupied->leaving &&
                !s.on_gone->is_suspected())
            {
                result.push_back(s.joined);
            }
        }
        return result;
    }

    std::size_t localities::started() const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        return d->started.size();
    }

    std::size_t localities::gone() const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        return static_cast<std::size_t>(std::ranges::count_if(d->started,
            [](started_locality const& s) { return s.gone.is_ready(); }));
    }

    hpx::shared_future<hpx::id_type> localities::when_gone(
        hpx::id_type const& locality) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        for (started_locality const& s : d->started)
        {
            if (s.id == locality)
                return s.gone;
        }

        // not one of those started here, for instance one of hpxrun.py:
        // never gone as far as the hub knows
        return hpx::shared_future<hpx::id_type>();
    }

    bool localities::wait_until_unusable(hpx::id_type const& locality) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::shared_ptr<gone_state> found;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            for (started_locality const& s : d->started)
            {
                if (s.id == locality)
                    found = s.on_gone;
            }
        }
        if (!found)
            return false;    // not one of those started here

        // Supervision suspects a locality after two heartbeat intervals,
        // which are a quarter of the detection time each. Waiting a little
        // longer than that is enough: a locality that isn't suspected by
        // then still answers.
        auto const detect = d->options.detect.count() != 0 ?
            d->options.detect :
            std::chrono::milliseconds(std::chrono::seconds(60));
        return found->wait_until_unusable(detect * 3 / 4);
    }

    std::shared_ptr<void> localities::occupy(hpx::id_type const& locality) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        for (started_locality const& s : d->started)
        {
            if (s.id != locality)
                continue;

            ++s.occupied->agents;

            // The token only counts, it points to nothing. Its deleter keeps
            // the entry alive, and may run after this object has ended.
            std::weak_ptr<data> const weak = d;
            return std::shared_ptr<void>(static_cast<void*>(nullptr),
                [weak, occupied = s.occupied](void*) {
                    auto const state = weak.lock();
                    if (!state)
                        return;
                    std::lock_guard<hpx::mutex> l(state->mtx);
                    --occupied->agents;
                    occupied->set_empty_if_done();
                });
        }
        return nullptr;    // not one of those started here
    }

    bool localities::leaving(hpx::id_type const& locality) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        for (started_locality const& s : d->started)
        {
            if (s.id == locality)
                return s.occupied->leaving;
        }
        return false;
    }

    hpx::future<void> localities::leave(hpx::id_type const& locality) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::optional<started_locality> found;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            auto const it = std::ranges::find_if(d->started,
                [&](started_locality const& e) { return e.id == locality; });
            if (it == d->started.end() || it->occupied->leaving)
                return hpx::make_ready_future();

            // From now on, alive() leaves it out, so no agent goes there
            // any more.
            it->occupied->leaving = true;
            it->occupied->set_empty_if_done();
            found = *it;
        }

        return hpx::async([s = *std::move(found), registry = d->registry,
                              timeout = d->options.leave_timeout]() mutable {
            // Wait until the agents there have moved away. If the locality
            // is gone meanwhile, there is nothing left to do.
            hpx::when_any(s.occupied->when_empty, s.gone).get();
            if (s.gone.is_ready())
                return;

            // It leaves on its own: it tells supervision that it has ended
            // (event::completed), which the observer passes on (see start()),
            // and disconnects. One that hasn't ended within the time is
            // ended here.
            hpx::error_code ec(hpx::throwmode::lightweight);
            hpx::async<agents_request_leave_action>(s.id).get(ec);
            if (s.gone.wait_for(timeout) != hpx::future_status::ready)
                s.child.terminate().wait();

            // Its process ends once it has disconnected
            wait_for_end(s.child, timeout);

            // In case it couldn't disconnect: remove what is left of it.
            // This does nothing if supervision lost it meanwhile, and has
            // removed it already.
            s.on_gone->set_gone(s.id);
            s.on_gone->clean_up(s.id);

            // Leave the join of start() only now: until the locality is gone,
            // the hub's observer has to learn of its end. A locality that
            // has ended or was lost is evicted already, then there is nothing
            // to release. Errors are ignored, as above.
            registry.leave(s.id, s.joined).wait();
        });
    }

    bool localities::kill(hpx::id_type const& locality) const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            auto const it = std::ranges::find_if(d->started,
                [&](started_locality const& e) { return e.id == locality; });
            if (it == d->started.end() ||
                it->on_gone->killed.exchange(true, std::memory_order_relaxed))
                return false;
        }

        // There is no answer, so nothing to wait for
        hpx::post<agents_crash_action>(locality);
        return true;
    }

    int run_started_locality(std::chrono::milliseconds detect)
    {
        // Start the supervision here. It joins only the hub: this locality
        // needs nobody else, and looking for the other started localities
        // could find one that is just leaving. Once this has started, the hub
        // finds the name of its registry and joins this locality in turn (see
        // localities::start).
        detail::set_detection_time(detect);
        hpx::supervision::registry registry =
            hpx::supervision::init(hpx::launch::sync,
                hpx::supervision::init_params{
                    .discovery = hpx::supervision::discovery_policy::only(
                        {hpx::find_root_locality()})});
        std::uint64_t const epoch =
            hpx::supervision::query_state(hpx::launch::sync, registry).epoch;
        hpx::supervision::publish_event(hpx::launch::sync, registry,
            hpx::supervision::event::running, epoch);

        hpx::register_shutdown_function(&detail::forget_supervision);
        detail::supervision_started(std::move(registry), epoch);

        // The agents run in actions of their own, and nothing has to wait
        // here: hpx_main returns at once. A suspended thread would keep the
        // termination detection of hpx::finalize from ending, which runs
        // before any shutdown function. This locality ends in one of three
        // ways:
        //
        // - the hub asks it to leave (localities::leave), and it leaves in a
        //   thread of its own (detail::leave);
        // - the application ends: hpx::finalize on locality 0 ends this
        //   locality as well, and its supervision stops by itself;
        // - the hub is lost: supervision here watches the hub, and once it
        //   finds the hub gone, its default handler ends this process with
        //   exit code 69 (hpx::supervision::root_locality_failed_exit_code),
        //   without HPX's shutdown, which would wait for the hub. It finds
        //   that out within the detection time, as the hub does for this
        //   locality.
        return 0;
    }

    // The tokens of occupy() that the hub holds, by their numbers
    struct server::started_localities::tokens
    {
        struct held
        {
            std::shared_ptr<void> token;    // from localities::occupy
            hpx::id_type holder;            // the locality of the hub
        };

        hpx::mutex mtx;
        std::uint64_t last = 0;
        std::map<std::uint64_t, held> by_number;

        // the holders whose end is watched already, each one only once
        std::vector<hpx::id_type> watched;

        // Takes the tokens of a holder that is gone out of the map. The caller
        // destroys them, after the lock is released: their deleters lock the
        // mutex of the localities.
        std::vector<std::shared_ptr<void>> take_all_of(
            hpx::id_type const& holder)
        {
            std::vector<std::shared_ptr<void>> result;
            std::lock_guard<hpx::mutex> l(mtx);
            for (auto it = by_number.begin(); it != by_number.end();)
            {
                if (it->second.holder == holder)
                {
                    result.push_back(std::move(it->second.token));
                    it = by_number.erase(it);
                }
                else
                {
                    ++it;
                }
            }
            return result;
        }
    };

    server::started_localities::started_localities() = default;

    server::started_localities::started_localities(locality_options options)
      : started_(std::make_shared<localities>(std::move(options)))
      , tokens_(std::make_shared<tokens>())
    {
    }

    // The tokens that are still held are released with tokens_, unless a
    // callback still refers to them. The localities end with started_, which
    // calls finish() if that hasn't happened yet.
    server::started_localities::~started_localities() = default;

    std::vector<hpx::supervision::joined_peer>
    server::started_localities::alive() const
    {
        return started_->alive();
    }

    std::size_t server::started_localities::started() const
    {
        return started_->started();
    }

    std::size_t server::started_localities::gone() const
    {
        return started_->gone();
    }

    void server::started_localities::finish()
    {
        started_->finish();
    }

    hpx::supervision::joined_peer server::started_localities::start(
        bool const for_agents) const
    {
        return started_->start(for_agents);
    }

    hpx::future<hpx::id_type> server::started_localities::when_gone(
        hpx::id_type const& locality) const
    {
        hpx::shared_future<hpx::id_type> gone = started_->when_gone(locality);

        // An empty future can't be sent back, it means "never" here
        if (!gone.valid())
        {
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::started_localities::when_gone",
                "the locality wasn't started here");
        }
        return gone.then(hpx::launch::sync,
            [](hpx::shared_future<hpx::id_type> const& f) { return f.get(); });
    }

    bool server::started_localities::wait_until_unusable(
        hpx::id_type const& locality) const
    {
        return started_->wait_until_unusable(locality);
    }

    bool server::started_localities::leaving(hpx::id_type const& locality) const
    {
        return started_->leaving(locality);
    }

    hpx::future<void> server::started_localities::leave(
        hpx::id_type const& locality) const
    {
        return started_->leave(locality);
    }

    bool server::started_localities::kill(hpx::id_type const& locality) const
    {
        return started_->kill(locality);
    }

    std::uint64_t server::started_localities::occupy(
        hpx::id_type const& locality, hpx::id_type const& holder)
    {
        // A token for a locality that wasn't started here has no control
        // block. A real one points to nothing as well, so the pointer itself
        // tells nothing.
        std::shared_ptr<void> token = started_->occupy(locality);
        if (token.use_count() == 0)
            return 0;

        std::uint64_t number = 0;
        bool watch = false;
        {
            std::lock_guard<hpx::mutex> l(tokens_->mtx);
            number = ++tokens_->last;
            tokens_->by_number.emplace(
                number, tokens::held{std::move(token), holder});
            if (std::ranges::find(tokens_->watched, holder) ==
                tokens_->watched.end())
            {
                tokens_->watched.push_back(holder);
                watch = true;
            }
        }

        // The first token of a holder: release all of its tokens once it is
        // gone. That works only for a holder that was started here, others
        // (like locality 0) can't be watched, and aren't expected to fail.
        if (watch)
        {
            hpx::shared_future<hpx::id_type> gone = started_->when_gone(holder);
            if (gone.valid())
            {
                std::weak_ptr<tokens> const weak = tokens_;
                gone.then(hpx::launch::sync,
                    [weak, holder](hpx::shared_future<hpx::id_type> const&) {
                        if (auto const t = weak.lock())
                            t->take_all_of(holder);    // destroyed here
                    });
            }
        }
        return number;
    }

    void server::started_localities::release(std::uint64_t const token)
    {
        std::shared_ptr<void> released;    // destroyed after the lock
        std::lock_guard<hpx::mutex> l(tokens_->mtx);
        auto const it = tokens_->by_number.find(token);
        if (it != tokens_->by_number.end())
        {
            released = std::move(it->second.token);
            tokens_->by_number.erase(it);
        }
    }

    // The client sends each call to locality 0 and waits for the answer
    std::vector<hpx::supervision::joined_peer> started_localities::alive() const
    {
        return hpx::async<server::started_localities::alive_action>(
            this->get_id())
            .get();
    }

    std::size_t started_localities::started() const
    {
        return hpx::async<server::started_localities::started_action>(
            this->get_id())
            .get();
    }

    std::size_t started_localities::gone() const
    {
        return hpx::async<server::started_localities::gone_action>(
            this->get_id())
            .get();
    }

    hpx::future<void> started_localities::finish() const
    {
        return hpx::async<server::started_localities::finish_action>(
            this->get_id());
    }

    hpx::supervision::joined_peer started_localities::start(
        bool const for_agents) const
    {
        return hpx::async<server::started_localities::start_action>(
            this->get_id(), for_agents)
            .get();
    }

    hpx::shared_future<hpx::id_type> started_localities::when_gone(
        hpx::id_type const& locality) const
    {
        // the action returns a future: this unwraps it
        hpx::future<hpx::id_type> gone =
            hpx::async<server::started_localities::when_gone_action>(
                this->get_id(), locality);
        return gone.share();
    }

    bool started_localities::wait_until_unusable(
        hpx::id_type const& locality) const
    {
        return hpx::async<
            server::started_localities::wait_until_unusable_action>(
            this->get_id(), locality)
            .get();
    }

    std::shared_ptr<void> started_localities::occupy(
        hpx::id_type const& locality) const
    {
        std::uint64_t const number =
            hpx::async<server::started_localities::occupy_action>(
                this->get_id(), locality, hpx::find_here())
                .get();
        if (number == 0)
            return nullptr;    // not one of those started on locality 0

        // Points to nothing, as the tokens of localities::occupy. Its deleter
        // doesn't wait for the answer, and mustn't throw, for instance if
        // locality 0 can't be reached any more.
        return std::shared_ptr<void>(
            static_cast<void*>(nullptr), [id = this->get_id(), number](void*) {
                try
                {
                    hpx::post<server::started_localities::release_action>(
                        id, number);
                }
                catch (...)
                {
                }
            });
    }

    bool started_localities::leaving(hpx::id_type const& locality) const
    {
        return hpx::async<server::started_localities::leaving_action>(
            this->get_id(), locality)
            .get();
    }

    hpx::future<void> started_localities::leave(
        hpx::id_type const& locality) const
    {
        return hpx::async<server::started_localities::leave_action>(
            this->get_id(), locality);
    }

    bool started_localities::kill(hpx::id_type const& locality) const
    {
        return hpx::async<server::started_localities::kill_action>(
            this->get_id(), locality)
            .get();
    }

    started_localities create_started_localities(locality_options options)
    {
        // local_new: the options don't have to be serialized
        return hpx::local_new<server::started_localities>(std::move(options));
    }
}    // namespace agents
