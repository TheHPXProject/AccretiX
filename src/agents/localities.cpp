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
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Supervision turns force_disconnect on, see HPX's CMakeLists.txt
#if !defined(HPX_HAVE_FORCE_DISCONNECT)
#error "the demonstrator needs HPX with HPX_WITH_SUPERVISION=ON"
#endif

namespace agents::detail {

    // On a started locality: the hub's request to leave. A promise gives
    // out its future only once, so it is kept next to it.
    struct leave_request
    {
        hpx::promise<void> promise;
        hpx::shared_future<void> future = promise.get_future();
        std::atomic<bool> requested{false};
    };

    leave_request& get_leave_request()
    {
        static leave_request request;
        return request;
    }

    // becomes ready when the hub asks this locality to leave
    hpx::shared_future<void> leave_requested()
    {
        return get_leave_request().future;
    }

    // Called by the hub. A second request is ignored.
    void request_leave()
    {
        leave_request& request = get_leave_request();
        if (!request.requested.exchange(true))
            request.promise.set_value();
    }

    // Ends this process at once, as a crash would: no answer, no goodbye.
    // SIGKILL can't be caught, so nothing of HPX runs any more.
    void crash()
    {
        std::raise(SIGKILL);
    }

    // Called by a started locality, to find out whether the hub is still
    // there: the call returns only if it is.
    void ping() {}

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
HPX_PLAIN_ACTION(agents::detail::ping, agents_ping_action)

namespace agents {

    namespace process = hpx::components::process;

    namespace {

        // A locality that the hub has started
        struct started_locality
        {
            hpx::id_type id;

            // the process that runs it. With ssh, this is ssh on this
            // machine, which ends together with the locality.
            process::child child;

            // ready when the locality is gone
            hpx::shared_future<hpx::id_type> gone;
        };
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

        // serializes start(): a new locality is found as the one that wasn't
        // there before
        hpx::mutex start_mtx;
        std::size_t next_host = 0;

        // the started localities, and those of them that are gone
        mutable hpx::mutex mtx;
        std::vector<started_locality> started;
        std::size_t gone = 0;
    };

    localities::localities(locality_options options)
      : data_(std::make_shared<data>(std::move(options)))
    {
        // There are no other localities yet, so this finds nobody to join.
        detail::set_detection_time(data_->options.detect);
        data_->registry = hpx::supervision::init(hpx::launch::sync);
    }

    localities::~localities()
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::vector<started_locality> started;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            started = d->started;
        }

        // Ask those that are still there to leave. Errors are ignored: a
        // locality can be gone in the meantime.
        for (started_locality& s : started)
        {
            if (!s.gone.is_ready())
            {
                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::async<agents_request_leave_action>(s.id).get(ec);
            }
        }

        // The runtime of locality 0 can only end once the others have
        // disconnected, so wait for their processes.
        for (started_locality& s : started)
        {
            // the future holds an error if the process is already gone
            s.child.wait_for_exit().wait();
        }

        // A locality that left has removed itself from AGAS. One that is
        // still listed there ended otherwise: it was killed, and supervision
        // hasn't noticed it yet. Without removing it, locality 0 would try to
        // reach it when it ends, and fail.
        std::vector<hpx::id_type> const listed = hpx::find_all_localities();
        for (started_locality const& s : started)
        {
            if (std::find(listed.begin(), listed.end(), s.id) != listed.end())
            {
                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::force_disconnect(s.id, ec);
            }
        }

        hpx::supervision::finalize();
    }

    hpx::id_type localities::start()
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->start_mtx);
        locality_options const& options = d->options;

        // The new locality is the one that isn't there yet
        std::vector<hpx::id_type> const before = hpx::find_remote_localities();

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
                process::on_host(host), options.program, arguments);
        });

        auto const deadline =
            std::chrono::steady_clock::now() + options.start_timeout;
        if (launched.wait_until(deadline) != hpx::future_status::ready)
        {
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::localities::start",
                "a new locality on {} hasn't connected within {} s",
                host.empty() ? "this machine" : host,
                options.start_timeout.count());
        }
        process::child child = launched.get();

        hpx::id_type id;
        for (hpx::id_type const& l : hpx::find_remote_localities())
        {
            if (std::ranges::find(before, l) == before.end())
            {
                id = l;
                break;
            }
        }
        if (!id)
        {
            HPX_THROW_EXCEPTION(hpx::error::invalid_status,
                "agents::localities::start",
                "the new locality on {} wasn't found",
                host.empty() ? "this machine" : host);
        }

        // Join it. HPX's supervision looks for other localities only when it
        // starts, so each new one has to be joined here. discover_and_join
        // waits, within the time left, until the new locality has started
        // its supervision as well (run_started_locality): it looks up the
        // name of the other's registry, which waits until that name exists.
        auto const left = deadline - std::chrono::steady_clock::now();
        auto const peers = hpx::supervision::discover_and_join(d->registry,
            hpx::chrono::steady_duration(
                left > std::chrono::steady_clock::duration::zero() ?
                    left :
                    std::chrono::steady_clock::duration::zero()));
        auto const it = std::ranges::find_if(
            peers, [&](auto const& p) { return p.locality == id; });
        if (it == peers.end())
        {
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::localities::start",
                "the new locality {} hasn't joined within {} s", id,
                options.start_timeout.count());
        }
        hpx::supervision::discovered_peer const peer = *it;

        // Supervision mirrors the state of the joined locality here. Once
        // it has ended, or doesn't answer any more, the promise is set.
        auto gone = std::make_shared<hpx::promise<hpx::id_type>>();
        hpx::shared_future<hpx::id_type> when_gone = gone->get_future();
        auto const set_gone = std::make_shared<std::atomic<bool>>(false);
        std::weak_ptr<data> const weak = d;
        hpx::supervision::register_observer(
            id,
            [=](hpx::supervision::lifecycle_event_notification const& n) {
                if (!hpx::supervision::is_terminal(n.event) &&
                    n.event != hpx::supervision::event::losing_locality)
                {
                    return true;    // keep watching
                }
                if (!set_gone->exchange(true))
                {
                    // only a weak reference: the callback must not keep
                    // the state alive after the hub has ended
                    if (auto const state = weak.lock())
                    {
                        std::lock_guard<hpx::mutex> l(state->mtx);
                        ++state->gone;
                    }
                    gone->set_value(id);

                    // A locality that has left disconnects itself. One that
                    // was killed has to be removed from AGAS and from the
                    // connections, or locality 0 waits for it when it ends.
                    // That takes a while, and the callback must not block.
                    if (n.event != hpx::supervision::event::completed)
                    {
                        hpx::post([id]() {
                            hpx::error_code ec(hpx::throwmode::lightweight);
                            hpx::force_disconnect(id, ec);
                        });
                    }
                }
                return false;    // nothing more to watch
            },
            peer.join_epoch);

        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            d->started.push_back(
                started_locality{id, std::move(child), when_gone});
        }
        return id;
    }

    std::vector<hpx::id_type> localities::alive() const
    {
        // A copy of the shared state: it stays valid while this function
        // runs, even if this object is destroyed in the meantime.
        auto const d = data_;

        std::lock_guard<hpx::mutex> l(d->mtx);
        std::vector<hpx::id_type> result;
        for (started_locality const& s : d->started)
        {
            if (!s.gone.is_ready())
                result.push_back(s.id);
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
        return d->gone;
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

    void localities::kill(hpx::id_type const& locality) const
    {
        // There is no answer, so nothing to wait for
        hpx::post<agents_crash_action>(locality);
    }

    int run_started_locality(std::chrono::milliseconds detect)
    {
        // Start the supervision here. It finds the hub, which joins this
        // locality in turn (see localities::start).
        detail::set_detection_time(detect);
        hpx::supervision::registry const registry =
            hpx::supervision::init(hpx::launch::sync);
        std::uint64_t const epoch =
            hpx::supervision::query_state(hpx::launch::sync, registry).epoch;
        hpx::supervision::publish_event(hpx::launch::sync, registry,
            hpx::supervision::event::running, epoch);

        // The agents run in actions of their own. This thread only waits
        // until the hub asks this locality to leave, and checks meanwhile that
        // the hub is still there. Without it, this locality could neither do
        // anything useful nor leave properly, and would wait for good: a hub
        // that was killed doesn't ask any more. It is checked as often as
        // supervision checks the localities.
        auto const period = detect.count() != 0 ?
            detect :
            std::chrono::milliseconds(std::chrono::seconds(60));
        hpx::id_type const hub = hpx::find_root_locality();
        while (detail::leave_requested().wait_for(period) !=
            hpx::future_status::ready)
        {
            hpx::future<void> f = hpx::async<agents_ping_action>(hub);
            if (f.wait_for(period) != hpx::future_status::ready ||
                f.has_exception())
            {
                // Nobody is left to tell, so end at once, without HPX's
                // shutdown, which would wait for the hub.
                std::fprintf(stderr,
                    "locality %u: the hub doesn't answer any more, ending\n",
                    hpx::get_locality_id());
                std::_Exit(EXIT_FAILURE);
            }
        }

        // Tell the hub that this locality ends normally, and disconnect.
        hpx::supervision::publish_event(hpx::launch::sync, registry,
            hpx::supervision::event::completed, epoch);
        hpx::supervision::finalize();

        hpx::error_code ec(hpx::throwmode::lightweight);
        return hpx::disconnect(ec);
    }
}    // namespace agents
