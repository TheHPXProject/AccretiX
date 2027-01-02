//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/include/process.hpp>
#include <hpx/modules/init_runtime.hpp>
#include <hpx/modules/supervision.hpp>
#include <hpx/supervision_dispatch.hpp>

#include "agents/futures.hpp"
#include "agents/localities.hpp"
#include "agents/process_end.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// Supervision turns force_disconnect on, see HPX's CMakeLists.txt
#if !defined(HPX_HAVE_FORCE_DISCONNECT)
#error "the demonstrator needs HPX with HPX_WITH_SUPERVISION=ON"
#endif

namespace agents::detail {

    // On a started locality: its supervision, whether locality 0 has asked it
    // to leave, and how long that waits. The request may come before
    // run_started_locality() has started the supervision; the locality leaves
    // once both are there.
    struct leave_request
    {
        hpx::spinlock mtx;
        std::optional<hpx::supervision::registry> registry;
        std::uint64_t epoch = 0;
        std::chrono::seconds timeout{0};
        bool requested = false;
        bool leaving = false;
    };

    leave_request& get_leave_request()
    {
        static leave_request request;
        return request;
    }

    // Writes the message for certain ends: whoever reads stderr may be gone, or
    // not read any more, and that must not keep this process from ending.
    void report_end(std::uint32_t const here, char const* const what) noexcept
    {
        std::signal(SIGPIPE, SIG_IGN);
        try
        {
            std::packaged_task<void()> write([here, what] {
                std::fprintf(stderr, "locality %u: %s takes too long, ending\n",
                    here, what);
            });
            std::future<void> const written = write.get_future();
            std::thread(std::move(write)).detach();
            (void) written.wait_for(std::chrono::seconds(1));
        }
        catch (...)
        {
            // no thread could be started: end without the message
        }
    }

    // Ends this process if the returned flag isn't set in time: what may wait
    // for a locality 0 that is gone can hang for good. This needs a thread of
    // the operating system: the HPX threads may be the ones that hang.
    std::shared_ptr<std::atomic<bool>> end_unless_done(
        std::chrono::milliseconds const timeout, char const* const what)
    {
        auto done = std::make_shared<std::atomic<bool>>(false);
        std::thread([done, here = hpx::get_locality_id(), timeout, what]() {
            std::this_thread::sleep_for(timeout);
            // (the flag guards nothing else)
            if (done->load(std::memory_order_relaxed))
                return;
            report_end(here, what);
            std::_Exit(EXIT_FAILURE);
        }).detach();
        return done;
    }

    // Leaves on purpose: tells locality 0 that this locality ends normally,
    // and disconnects.
    void leave(hpx::supervision::registry const& registry,
        std::uint64_t const epoch, std::chrono::seconds const leave_timeout)
    {
        // Leaving can hang: now and then hpx::disconnect doesn't return (seen
        // on the card, for a locality that had joined shortly before).
        // Locality 0 ends the process then, but on another host it can do so
        // only if that host still answers (see started_process). So this
        // locality ends itself if it hasn't left after half of the time
        // locality 0 waits.
        end_unless_done(leave_timeout / 2, "leaving");

        hpx::supervision::publish_event(hpx::launch::sync, registry,
            hpx::supervision::event::completed, epoch);
        hpx::supervision::finalize();

        hpx::error_code ec(hpx::throwmode::lightweight);
        hpx::disconnect(ec);
    }

    // Starts leaving once locality 0 has asked for it and the supervision
    // runs, in a thread of its own: the request returns at once, and the
    // locality's hpx_main has returned already.
    void leave_if_ready(std::unique_lock<hpx::spinlock> l)
    {
        leave_request& request = get_leave_request();
        if (!request.requested || !request.registry || request.leaving)
            return;
        request.leaving = true;
        hpx::supervision::registry registry = *request.registry;
        std::uint64_t const epoch = request.epoch;
        std::chrono::seconds const timeout = request.timeout;
        l.unlock();

        hpx::post(hpx::annotated_function(
            [registry = std::move(registry), epoch, timeout]() {
                leave(registry, epoch, timeout);
            },
            "leave application"));
    }

    // Called by locality 0 (started_localities::leave). A second request is
    // ignored. leave_timeout: in seconds, see locality_options
    void request_leave(std::int64_t const leave_timeout)
    {
        leave_request& request = get_leave_request();
        std::unique_lock<hpx::spinlock> l(request.mtx);
        request.requested = true;
        request.timeout = std::chrono::seconds(leave_timeout);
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

    // Whether this machine has a Tenstorrent card, or is a node of one
    bool has_card()
    {
#if defined(__riscv)
        return true;
#else
        std::error_code ec;
        return std::filesystem::exists("/dev/tenstorrent", ec) || ec;
#endif
    }
}    // namespace agents::detail

// Locality 0 calls these on a started locality, to let it end or to kill it
HPX_PLAIN_ACTION(agents::detail::request_leave, agents_request_leave_action)
HPX_PLAIN_ACTION(agents::detail::crash, agents_crash_action)

// and this one to learn which process it has to end
HPX_PLAIN_ACTION(agents::detail::this_process, agents_this_process_action)

// and this one to learn whether a new locality may follow a lost one at once
HPX_PLAIN_ACTION(agents::detail::has_card, agents_has_card_action)

// The started localities, which the hub uses from any locality
HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::started_localities>,
    agents_started_localities)
HPX_REGISTER_ACTION(agents::server::started_localities::alive_action,
    agents_started_alive_action)
HPX_REGISTER_ACTION(agents::server::started_localities::counts_action,
    agents_started_counts_action)
HPX_REGISTER_ACTION(agents::server::started_localities::start_action,
    agents_started_start_action)
HPX_REGISTER_ACTION(agents::server::started_localities::when_gone_action,
    agents_started_when_gone_action)
HPX_REGISTER_ACTION(agents::server::started_localities::wait_for_fate_action,
    agents_started_wait_for_fate_action)
HPX_REGISTER_ACTION(agents::server::started_localities::leaving_action,
    agents_started_leaving_action)
HPX_REGISTER_ACTION(agents::server::started_localities::leave_action,
    agents_started_leave_action)
HPX_REGISTER_ACTION(
    agents::server::started_localities::kill_action, agents_started_kill_action)
HPX_REGISTER_ACTION(agents::server::started_localities::end_process_action,
    agents_started_end_process_action)
HPX_REGISTER_ACTION(agents::server::started_localities::finish_action,
    agents_started_finish_action)
HPX_REGISTER_ACTION(agents::server::started_localities::occupy_action,
    agents_started_occupy_action)
HPX_REGISTER_ACTION(agents::server::started_localities::release_action,
    agents_started_release_action)

namespace agents {

    namespace process = hpx::components::process;

    namespace {

        // The agents on a started locality, and whether it is about to leave.
        // Guarded by the mutex of started_localities::data.
        struct occupancy
        {
            std::size_t agents = 0;

            // set once the locality is leaving and has no agent any more
            hpx::promise<void> empty;
            hpx::shared_future<void> when_empty = empty.get_future();

            bool leaving = false;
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

        // HPX's limit for the start of a locality, in seconds
        constexpr char const* startup_timeout_entry = "hpx.startup_timeout";

        // locality_options::leave_timeout of locality 0, in seconds
        constexpr char const* leave_timeout_entry = "accretix.leave_timeout";

        // Whether HPX records from the start, see trace_from_creation in
        // model/model.hpp
        constexpr char const* tracing_entry = "hpx.tracing.enabled";

        // Whether HPX records its rounds of background work. Only HPX with
        // Tracy has this entry.
        constexpr char const* background_work_entry =
            "hpx.tracing.background_work";

        // The configuration entry that locality 0 has given to this locality
        std::chrono::seconds get_seconds(
            char const* const entry, std::chrono::seconds const otherwise)
        {
            return std::chrono::seconds(hpx::util::from_string<std::int64_t>(
                hpx::get_config_entry(entry, ""), otherwise.count()));
        }

        // How much later than locality 0 gives up a new locality may end
        // itself (hpx.startup_timeout): its time starts once ssh has reached
        // its host and HPX starts there
        constexpr std::chrono::seconds end_margin{15};

        // Removes the localities from AGAS that aren't among the given ones and
        // don't answer: one that has connected from elsewhere does.
        void remove_dead(std::vector<hpx::id_type> const& known)
        {
            for (hpx::id_type const& id : hpx::find_all_localities())
            {
                if (std::ranges::find(known, id) != known.end())
                    continue;

                hpx::future<detail::process_identity> const answer =
                    hpx::async<agents_this_process_action>(id);
                if (answer.wait_for(std::chrono::seconds(5)) ==
                        hpx::future_status::ready &&
                    !answer.has_exception())
                    continue;

                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::force_disconnect(id, ec);
            }
        }

        // How long ending the process of a lost locality may take. Reaching
        // another host takes most of it.
        constexpr std::chrono::seconds end_timeout{10};

        // The process of a started locality
        struct started_process
        {
            // The process itself if it runs on this machine. For one on another
            // host, ssh on this machine: it usually ends together with the
            // process, but also when it loses the connection.
            process::child child;

            // What it has told about itself. An error if it was lost before.
            hpx::shared_future<detail::process_identity> identity;

            // How to reach the other host; its name is empty for a process on
            // this machine
            std::string host;
            std::vector<std::string> ssh_options;

            // Whether the process has ended for certain. Leaves it alone.
            bool has_ended() const
            {
                if (!identity.is_ready() || identity.has_exception())
                    return false;

                detail::process_end const result = host.empty() ?
                    detail::look_at_process(identity.get(), end_timeout) :
                    detail::look_at_process(
                        hpx::process::initializers::on_host(
                            host, hpx::process::ssh(ssh_options)),
                        identity.get(), end_timeout);
                return result == detail::process_end::ended;
            }

            // Kills the process if it still runs, and waits until it has ended,
            // for end_timeout at most, or for twice that if its identity isn't
            // known
            detail::process_end end()
            {
                detail::process_identity which;
                if (identity.wait_for(end_timeout) ==
                        hpx::future_status::ready &&
                    !identity.has_exception())
                    which = identity.get();

                if (!host.empty())
                {
                    detail::process_end const result = detail::end_process(
                        hpx::process::initializers::on_host(
                            host, hpx::process::ssh(ssh_options)),
                        which, end_timeout);

                    // ssh may still wait for a host that doesn't answer
                    child.terminate().wait();
                    return result;
                }

                child.terminate().wait();
                detail::process_end const result =
                    detail::end_process(which, end_timeout);
                if (result != detail::process_end::unknown)
                    return result;

                // Without its identity, only the end of the child itself tells
                hpx::future<int> exited = child.wait_for_exit();
                bool const has_ended =
                    exited.wait_for(end_timeout) == hpx::future_status::ready &&
                    !exited.has_exception();
                return has_ended ? detail::process_end::ended : result;
            }
        };

        // Whether a new locality may follow a lost one at once, instead of
        // after the time that HPX waits for the goodbye of the lost one. Not
        // where a card is involved: writes of the lost process may still be on
        // their way to it.
        class cards
        {
        public:
            explicit cards(locality_options const& options)
              : hosts_(options.hosts)
              , holds_card_(options.holds_card)
            {
                if (!detail::has_card())
                    without_.emplace();
            }

            // A locality on the given host has told that there is no card
            void set_without(std::string const& host)
            {
                std::lock_guard<hpx::spinlock> l(mtx_);
                without_.insert(host);
            }

            // Whether there is no card, neither here nor on any host where a
            // locality can be. False as long as that isn't known.
            bool none() const
            {
                if (holds_card_)
                    return false;

                std::lock_guard<hpx::spinlock> l(mtx_);
                auto const without = [&](std::string const& host) {
                    return without_.contains(host);
                };
                return without("") && std::ranges::all_of(hosts_, without);
            }

        private:
            std::vector<std::string> const hosts_;
            mutable hpx::spinlock mtx_;
            bool const holds_card_;
            std::set<std::string> without_;    // empty for this machine
        };

        // Becomes ready when a started locality is gone. Set by whichever
        // comes first: supervision's observer, for a locality that was lost or
        // has ended (see start()), leave() for one that has left, and
        // finish() for one that was killed.
        struct gone_state
        {
            explicit gone_state(std::shared_ptr<cards const> c)
              : known_cards(std::move(c))
            {
            }

            std::shared_ptr<cards const> const known_cards;

            hpx::promise<hpx::id_type> promise;
            hpx::shared_future<hpx::id_type> future = promise.get_future();

            // Set once nothing of the locality is left in AGAS. A locality
            // that is started while one that is gone is still listed there
            // tries to reach it, and waits until its own timeout.
            hpx::promise<void> cleaned_promise;
            hpx::shared_future<void> cleaned = cleaned_promise.get_future();

            // What is known about the end of its process: a locality that was
            // lost may still run. Empty until somebody has looked. Guarded by
            // end_mtx, which is held while the process is ended.
            hpx::mutex end_mtx;
            std::optional<detail::process_end> process_state;

            // When it was known to have ended, which is later than its end.
            // Guarded by end_mtx.
            std::chrono::steady_clock::time_point ended_at;

            // Whether supervision suspects the locality: it has missed
            // heartbeats, and is about to be taken for lost
            // (event::losing_locality). It may still recover. Guarded by
            // suspicion_mtx, changes are announced on suspicion_cv, as is
            // the locality being gone.
            hpx::condition_variable_any suspicion_cv;
            hpx::spinlock suspicion_mtx;
            bool suspected = false;

            // whether finish() has begun, guarded by suspicion_mtx as well
            bool finishing = false;

            // how often the locality has recovered from a suspicion, guarded
            // by suspicion_mtx as well
            std::size_t recoveries = 0;

            // how often it has answered wait_for_fate(), guarded by
            // suspicion_mtx as well
            std::size_t answers = 0;

            // whether the promise is set, see set_gone()
            std::atomic<bool> set{false};

            // whether it was killed, for tests
            std::atomic<bool> killed{false};

            // whether it has left on purpose: it told supervision that it has
            // ended (event::completed). Otherwise it was lost.
            std::atomic<bool> left{false};

            // whether clean_up() has started, which runs only once
            std::atomic<bool> cleaning{false};

            // Records whether the locality is suspected, and wakes up those
            // waiting in wait_for_fate(). Returns whether it has recovered
            // from a suspicion. Doesn't block for long, so supervision's
            // observer may call it.
            bool suspect(bool const value)
            {
                bool recovered = false;
                {
                    std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                    recovered = suspected && !value;
                    if (recovered)
                        ++recoveries;
                    suspected = value;
                }
                suspicion_cv.notify_all();
                return recovered;
            }

            bool is_suspected()
            {
                std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                return suspected;
            }

            std::size_t count_answers()
            {
                std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                return answers;
            }

            // The locality has answered a call of wait_for_fate()
            void set_answered()
            {
                {
                    std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                    ++answers;
                }
                suspicion_cv.notify_all();
            }

            // See started_localities::wait_for_fate. Waits at most for the
            // given time for an answer or a suspicion, and then without a limit
            // for the end of the suspicion: supervision either fences the
            // locality or hears from it again. Only an answer after the given
            // number of them counts.
            locality_fate wait_for_fate(wait_until const until,
                std::size_t const answers_before,
                std::chrono::milliseconds const timeout)
            {
                bool const stop_early = until == wait_until::suspected;

                std::unique_lock<hpx::spinlock> l(suspicion_mtx);
                auto const decided = [&, before = recoveries] {
                    return future.is_ready() ||
                        (stop_early ? suspected : recoveries != before);
                };
                auto const has_answered = [&] {
                    return !suspected && answers != answers_before;
                };
                suspicion_cv.wait_for(
                    l, timeout, [&] { return decided() || has_answered(); });
                if (!decided() && suspected)
                    suspicion_cv.wait(l, decided);

                if (future.is_ready())
                    return locality_fate::gone;
                if (!decided())
                    return locality_fate::answers;
                return stop_early ? locality_fate::suspected :
                                    locality_fate::recovered;
            }

            // Returns false if it was set already
            bool set_gone(hpx::id_type const& id)
            {
                // Only decides who sets the promise, see gone_state
                if (set.exchange(true, std::memory_order_relaxed))
                    return false;
                promise.set_value(id);

                // Those waiting for it with suspicion_cv wake up as well.
                // Taking the lock once orders this after a waiter that has
                // just checked the future, but not started to wait yet: it
                // can't miss the notification.
                {
                    std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                }
                suspicion_cv.notify_all();
                return true;
            }

            // For watch_process(): waits for the given time, or until there is
            // nothing to watch any more. Returns whether there still is.
            bool keep_watching(std::chrono::milliseconds const pause)
            {
                std::unique_lock<hpx::spinlock> l(suspicion_mtx);
                return !suspicion_cv.wait_for(
                    l, pause, [&] { return finishing || future.is_ready(); });
            }

            // Supervision decides nothing any more once this program ends
            void stop_watching()
            {
                {
                    std::lock_guard<hpx::spinlock> l(suspicion_mtx);
                    finishing = true;
                }
                suspicion_cv.notify_all();
            }

            // Removes what is left of a locality that is gone from AGAS: its
            // entry, and the name of its supervision registry. A locality that
            // has left has removed both itself already, and supervision removes
            // the name of one that it fenced. That may not have happened yet
            // when this runs, though, and removing a name twice does no harm.
            //
            // HPX waits a few seconds for the locality's goodbye. None comes
            // from a process that has ended for certain, so this doesn't wait
            // for it then, unless there is a card (see cards).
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
                    if (known_cards->none() && is_known_to_have_ended())
                    {
                        hpx::force_disconnect(
                            id, std::chrono::milliseconds(0), ec);
                    }
                    else
                    {
                        hpx::force_disconnect(id, ec);
                    }
                }

                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::agas::unregister_name(hpx::launch::sync,
                    hpx::supervision::registry_name(
                        hpx::naming::get_locality_id_from_id(id)),
                    ec);

                cleaned_promise.set_value();
            }

            // Doesn't wait for an end_process() that is still at it
            bool is_known_to_have_ended()
            {
                std::unique_lock<hpx::mutex> const l(end_mtx, std::try_to_lock);
                return l.owns_lock() &&
                    process_state == detail::process_end::ended;
            }

            // Records that the process of the locality has ended by itself
            void set_ended()
            {
                std::lock_guard<hpx::mutex> l(end_mtx);
                if (process_state == detail::process_end::ended)
                    return;
                process_state = detail::process_end::ended;
                ended_at = std::chrono::steady_clock::now();
            }

            // Ends the process of the locality, unless that has happened
            // already: supervision may have taken it for lost while it only
            // didn't answer. Returns when it was known to have ended for
            // certain. Empty if it isn't, for instance as its host doesn't
            // answer: another call tries it again.
            std::optional<std::chrono::steady_clock::time_point> end_process(
                hpx::id_type const& id, started_process process)
            {
                std::lock_guard<hpx::mutex> l(end_mtx);
                if (process_state == detail::process_end::ended)
                    return ended_at;

                detail::process_end result = detail::process_end::unknown;
                try
                {
                    result = process.end();
                }
                catch (std::exception const& e)
                {
                    std::fprintf(stderr, "ending a lost locality failed: %s\n",
                        e.what());
                }

                if (process_state != result)
                {
                    char const* what = "may still run";
                    if (result == detail::process_end::ended)
                        what = "has ended";
                    else if (result == detail::process_end::running)
                        what = "still runs";
                    std::fprintf(stderr, "locality %u: its process on %s %s\n",
                        hpx::naming::get_locality_id_from_id(id),
                        process.host.empty() ? "this machine" :
                                               process.host.c_str(),
                        what);
                    process_state = result;
                }
                if (result != detail::process_end::ended)
                    return {};
                ended_at = std::chrono::steady_clock::now();
                return ended_at;
            }
        };

        // A locality that locality 0 has started
        struct started_locality
        {
            hpx::id_type id;

            started_process process;

            // ready when the locality is gone (on_gone->future)
            std::shared_ptr<gone_state> on_gone;

            // shared by the copies of this entry
            std::shared_ptr<occupancy> occupied = std::make_shared<occupancy>();

            // What locality 0's join of the locality returned (see start()).
            // Locality 0 leaves it again once the locality is gone (see leave()
            // and finish()): each join holds a reference to the locality's
            // entry in locality 0's registry, which only a leave releases.
            hpx::supervision::joined_peer joined = {};

            // false for a locality that alive() leaves out, like the hub's own
            bool for_agents = true;

            bool is_gone() const
            {
                return on_gone->future.is_ready();
            }

            // Whether it is gone, but hasn't left on purpose
            bool was_lost() const
            {
                return is_gone() &&
                    !on_gone->left.load(std::memory_order_acquire);
            }

            // Whether it is gone, or was killed and will be gone soon. Reads
            // flags only: whoever acts on it waits for a future, which
            // synchronizes.
            bool gone_or_killed() const
            {
                return is_gone() ||
                    on_gone->killed.load(std::memory_order_relaxed);
            }
        };

        // A locality was lost. It has to be removed from AGAS and from the
        // connections, or locality 0 tries to reach it when it ends, and new
        // localities when they start. That takes a while, and doesn't block the
        // caller. Only the first call has an effect.
        void remove_lost(hpx::id_type const& id,
            std::shared_ptr<gone_state> const& gone,
            started_process const& process)
        {
            if (!gone->set_gone(id))
                return;
            hpx::shared_future<void> const ended =
                hpx::async(hpx::annotated_function(
                    [id, gone, process]() { gone->end_process(id, process); },
                    "end process of lost locality"));
            hpx::post(hpx::annotated_function(
                [id, gone, ended]() {
                    // Knowing its end saves the wait for its goodbye. Ending it
                    // takes long only if its host doesn't answer.
                    if (gone->known_cards->none())
                        ended.wait_for(std::chrono::seconds(5));
                    gone->clean_up(id);
                },
                "clean up lost locality"));
        }

        // Supervision takes a silent locality for lost only after a long time:
        // it may just be busy. This watches the process of a started locality,
        // and removes the locality at once when it has ended for certain. It
        // looks for the process if the child that was started here (for another
        // host: ssh) has failed, or if supervision suspects the locality. If
        // the process still runs then, or nothing is known about it, this looks
        // again later, and supervision may decide first.
        void watch_process(hpx::id_type const& id,
            std::shared_ptr<gone_state> const& gone,
            started_process const& process)
        {
            constexpr std::chrono::milliseconds shortest(200);
            constexpr std::chrono::milliseconds longest(10000);

            // Asks the component itself, which lives here: its action
            // wait_for_exit occupies one of HPX's IO threads until the end
            auto const child = hpx::get_ptr<process::server::child>(
                hpx::launch::sync, process.child.get_id());

            bool has_failed = false;
            auto pause = shortest;
            while (gone->keep_watching(pause))
            {
                // A child that ends without an error has left on purpose
                if (!has_failed)
                    has_failed = child->try_get_exit_code().value_or(0) != 0;
                if (!has_failed && !gone->is_suspected())
                {
                    pause = shortest;
                    continue;
                }

                if (process.has_ended())
                {
                    remove_lost(id, gone, process);
                    return;
                }
                pause = (std::min) (2 * pause, longest);
            }
        }

        // Waits until the process of a locality has ended, and ends it if it
        // takes longer than the given time. A locality that leaves can hang
        // while it ends: HPX may crash then, and its handler of the crash
        // waits for good.
        void wait_for_end(
            started_locality const& s, std::chrono::seconds const timeout)
        {
            // With an exit code from this one on, ssh doesn't tell that the
            // process on the other host has ended: 255 if it has lost the
            // connection, 128 and more if it was killed itself
            constexpr int not_from_process = 128;

            process::child child = s.process.child;
            hpx::future<int> exited = child.wait_for_exit();
            if (exited.wait_for(timeout) == hpx::future_status::ready)
            {
                hpx::error_code ec(hpx::throwmode::lightweight);
                int const code = exited.get(ec);
                if (!ec && (s.process.host.empty() || code < not_from_process))
                {
                    s.on_gone->set_ended();
                    return;
                }
            }
            s.on_gone->end_process(s.id, s.process);
        }
    }    // namespace

    struct server::started_localities::data
    {
        explicit data(locality_options o)
          : options(std::move(o))
        {
        }

        locality_options const options;

        // shared with the callbacks that remove a lost locality
        std::shared_ptr<cards> const known_cards =
            std::make_shared<cards>(options);

        // the supervision of this locality, which the others join
        hpx::supervision::registry registry;

        // serializes start(): the localities are started one after the
        // other, each on the next host in turn
        hpx::mutex start_mtx;
        std::size_t next_host = 0;

        // the started localities
        mutable hpx::mutex mtx;
        std::vector<started_locality> started;

        // Those that have connected, but weren't joined in time, and whose
        // process may still run. Nobody uses them.
        std::vector<started_locality> unjoined;

        // Ends a locality that has connected, but that nobody will use or
        // watch, and removes it
        void discard(hpx::id_type const& id, started_process const& process)
        {
            auto const unused = std::make_shared<gone_state>(known_cards);
            unused->set_gone(id);
            bool const has_ended = unused->end_process(id, process).has_value();
            unused->clean_up(id);
            if (!has_ended)
            {
                std::lock_guard<hpx::mutex> l(mtx);
                unjoined.push_back(started_locality{
                    .id = id, .process = process, .on_gone = unused});
            }
        }

        // Creates the file for --end-processes if it isn't there (any more).
        // The localities work without it, so an error is only reported.
        bool create_list() const
        {
            try
            {
                detail::create_list(options.processes_file);
                return true;
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr,
                    "no list of the started processes, some may be left "
                    "behind if this one fails: %s\n",
                    e.what());
                return false;
            }
        }

        // Adds the process of a locality that hasn't listed itself
        void add_to_list(detail::listed_process const& process) const
        {
            if (!create_list())
                return;
            try
            {
                // (whether the list is still in use doesn't matter here: it is
                // as long as this program runs)
                detail::add_to_list(options.processes_file, process);
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr,
                    "a started process isn't listed, and may be left behind if "
                    "this one fails: %s\n",
                    e.what());
            }
        }

        // whether finish() has run
        std::atomic<bool> finished{false};

        // The entry of a started locality, nullptr for one that wasn't
        // started here. The caller holds mtx.
        started_locality* find(hpx::id_type const& locality)
        {
            auto const it = std::ranges::find_if(started,
                [&](started_locality const& s) { return s.id == locality; });
            return it == started.end() ? nullptr : &*it;
        }

        // The localities that were lost on the given host (empty: this machine)
        std::vector<started_locality> lost_on(std::string const& host) const
        {
            std::vector<started_locality> lost;
            std::lock_guard<hpx::mutex> l(mtx);
            for (std::vector<started_locality> const* const all :
                {&started, &unjoined})
            {
                std::ranges::copy_if(*all, std::back_inserter(lost),
                    [&](started_locality const& s) {
                        return s.process.host == host && s.was_lost();
                    });
            }
            return lost;
        }

        // Ends the processes of the localities that were lost on the given host
        // (empty: this machine). Returns whether none of them can still run.
        bool end_lost_on(std::string const& host)
        {
            // Ending them takes a while: others may have been lost meanwhile
            std::size_t before = 0;
            while (true)
            {
                std::vector<started_locality> const lost = lost_on(host);
                if (lost.size() == before)
                    return true;
                before = lost.size();

                auto const still_there =
                    std::ranges::count_if(lost, [](started_locality const& s) {
                        return !s.on_gone->end_process(s.id, s.process);
                    });
                if (still_there != 0)
                    return false;
            }
        }

        // The next host in turn, empty for this machine, once no lost locality
        // can run there any more. Two may not work side by side on one machine,
        // for instance two models on one card. Agents may, so they don't wait:
        // the lost ones are being ended anyway (see start()). Skips a host that
        // doesn't answer, and throws if there is no other one until the
        // deadline.
        std::string next_free_host(locality_use const use,
            locality_options::own_locality const& how,
            std::chrono::steady_clock::time_point const deadline)
        {
            while (true)
            {
                std::string host;
                if (how.on_hosts && !options.hosts.empty())
                {
                    host = how.on_first_host ?
                        options.hosts.front() :
                        options.hosts[next_host++ % options.hosts.size()];
                }
                if (use == locality_use::agents)
                    return host;

                // Ending them may have taken all of the time
                bool const is_free = end_lost_on(host);
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    HPX_THROW_EXCEPTION(hpx::error::network_error,
                        "agents::started_localities::start",
                        "a lost locality on {} hasn't ended in time",
                        host.empty() ? "this machine" : host);
                }
                if (is_free)
                    return host;
                hpx::this_thread::sleep_for(std::chrono::seconds(1));
            }
        }

        // What is known about the end of a started locality, empty for one
        // that wasn't started here
        std::shared_ptr<gone_state> find_gone(hpx::id_type const& locality)
        {
            std::lock_guard<hpx::mutex> l(mtx);
            started_locality const* const s = find(locality);
            return s != nullptr ? s->on_gone : nullptr;
        }

        // Ready when the given locality is gone; an empty future for one
        // that wasn't started here, for instance one of hpxrun.py: never gone
        // as far as the hub knows
        hpx::shared_future<hpx::id_type> when_gone(hpx::id_type const& locality)
        {
            std::shared_ptr<gone_state> const found = find_gone(locality);
            return found ? found->future : hpx::shared_future<hpx::id_type>();
        }
    };

    // The tokens of occupy() that the hub holds, by their numbers
    struct server::started_localities::tokens
    {
        struct held
        {
            std::shared_ptr<void> token;    // counts the agent, see occupy()
            hpx::id_type holder;            // the locality that holds it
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
            std::erase_if(by_number, [&](auto& entry) {
                if (entry.second.holder != holder)
                    return false;
                result.push_back(std::move(entry.second.token));
                return true;
            });
            return result;
        }
    };

    server::started_localities::started_localities() = default;

    server::started_localities::started_localities(locality_options options)
      : data_(std::make_shared<data>(std::move(options)))
      , tokens_(std::make_shared<tokens>())
    {
        // There are no other localities yet, so this finds nobody to join.
        // Locality 0 joins each locality it starts later itself, once that
        // locality's supervision runs (see start()), and leaves it again
        // once it is gone. So it joins nobody else, and nobody it doesn't
        // know of: no auto_join. The detection time has to be set before
        // supervision starts; 0 is ignored, and leaves HPX's.
        hpx::supervision::set_failure_detection_timeout(data_->options.detect);
        data_->registry = hpx::supervision::init(hpx::launch::sync);
    }

    // Releases the tokens that are still held first, unless a callback still
    // refers to them: a locality that is leaving can leave then, before
    // finish() waits for it
    server::started_localities::~started_localities()
    {
        tokens_.reset();
        finish();
    }

    void server::started_localities::finish()
    {
        auto const d = data_;    // see data_
        if (!d)
            return;    // refers to nothing

        // Only orders the calls, it publishes nothing: the mutex below does
        if (d->finished.exchange(true, std::memory_order_relaxed))
            return;

        // The started localities, each with whether it is leaving, which
        // the mutex guards (see occupancy)
        std::vector<std::pair<started_locality, bool>> started;
        std::vector<started_locality> unjoined;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            unjoined = d->unjoined;
            started.reserve(d->started.size());
            std::ranges::transform(d->started, std::back_inserter(started),
                [](started_locality const& s) {
                    return std::pair(s, s.occupied->leaving);
                });
        }

        for (auto const& [s, leaving] : started)
            s.on_gone->stop_watching();

        // Nothing else ends these
        for (started_locality const& s : unjoined)
            s.on_gone->end_process(s.id, s.process);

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
        auto const ends_before = [](started_locality const& s,
                                     bool const leaving) {
            return leaving || s.gone_or_killed();
        };
        for (auto& [s, leaving] : started)
        {
            if (!ends_before(s, leaving))
                continue;
            if (!leaving && s.was_lost())
            {
                s.on_gone->end_process(s.id, s.process);
                continue;
            }
            if (leaving)
                s.on_gone->future.wait_for(d->options.leave_timeout);
            wait_for_end(s, d->options.leave_timeout);
        }

        // A locality that left has removed itself from AGAS. One that is
        // still listed there ended otherwise: it was killed, and supervision
        // hasn't noticed it yet. Without removing it, hpx::finalize would try
        // to reach it, and fail. clean_up() runs only once, so this does
        // nothing for those supervision has removed already.
        for (auto const& [s, leaving] : started)
        {
            if (ends_before(s, leaving))
            {
                s.on_gone->set_gone(s.id);
                s.on_gone->clean_up(s.id);
            }
        }
        for (auto const& [s, leaving] : started)
        {
            if (ends_before(s, leaving))
                s.on_gone->cleaned.wait();
        }

        // Leave the joins of start() that leave() hasn't left already. The
        // localities are gone by now, so most of them are evicted, and there
        // is nothing to release for those; the others are released here.
        // Errors are ignored: nothing depends on them anymore.
        for (auto const& [s, leaving] : started)
        {
            if (!leaving)
                d->registry.leave(s.id, s.joined).wait();
        }

        // Supervision here isn't finalized: the started localities that are
        // still there watch it until hpx::finalize ends them, and would take
        // this locality for lost. hpx::finalize stops it as well.
    }

    // A new locality can be lost while it starts. Then this starts another
    // one, but not for good: it may end each time, for instance for want of
    // memory. One that has used up its time isn't followed by another one.
    hpx::supervision::joined_peer server::started_localities::start(
        locality_use const use) const
    {
        constexpr int max_tries = 3;
        auto const deadline =
            std::chrono::steady_clock::now() + data_->options.start_timeout;
        for (int tries = 1;; ++tries)
        {
            try
            {
                return start_once(use);
            }
            catch (hpx::exception const& e)
            {
                if (tries == max_tries ||
                    std::chrono::steady_clock::now() >= deadline)
                    throw;
                std::fprintf(stderr,
                    "a new locality was lost while it started, starting "
                    "another one: %s\n",
                    e.what());
            }
        }
    }

    hpx::supervision::joined_peer server::started_localities::start_once(
        locality_use const use) const
    {
        auto const d = data_;    // see data_

        std::lock_guard<hpx::mutex> l(d->start_mtx);
        locality_options const& options = d->options;
        auto const deadline =
            std::chrono::steady_clock::now() + options.start_timeout;

        // It connects to this one, and runs hpx_main as well: there it
        // calls run_started_locality()
        locality_options::own_locality how{.threads = options.threads,
            .on_hosts = use == locality_use::agents};
        if (use == locality_use::hub)
            how = options.hub;
        else if (use == locality_use::model)
            how = options.model;
        // A new locality joins the supervision of all others it finds, and
        // waits for those that are gone but still listed until its own
        // timeout. So first wait until those that are gone, or were killed
        // and will be gone soon, are cleaned up.
        std::vector<hpx::shared_future<void>> pending;
        {
            std::lock_guard<hpx::mutex> l2(d->mtx);
            for (started_locality const& s : d->started)
            {
                if (s.gone_or_killed())
                    pending.push_back(s.on_gone->cleaned);
            }
        }
        if (hpx::wait_all_for(hpx::chrono::steady_duration(
                                  deadline - std::chrono::steady_clock::now()),
                pending) != hpx::future_status::ready)
        {
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::started_localities::start",
                "localities that are gone weren't cleaned up within {} s",
                options.start_timeout.count());
        }
        std::string const host = d->next_free_host(use, how, deadline);
        std::string const where = host.empty() ? "this machine" : host;

        std::vector<std::string> arguments = options.arguments;
        arguments.push_back(hpx::util::format("--hpx:threads={}", how.threads));
        arguments.emplace_back("--hpx:connect");

        // It ends if there is no list, so that has to be there. Created each
        // time, as something may clean up /tmp while this program runs.
        bool const lists_itself = options.list_early && host.empty() &&
            !options.processes_file.empty() && d->create_list();
        if (lists_itself)
            arguments.push_back("--processes-file=" + options.processes_file);

        // The new locality ends itself if it hasn't started by then: nobody
        // waits for it any longer, or this one is gone. (!=: an HPX that
        // doesn't know this setting ignores it.) Some of the time has passed.
        auto const time_left = (std::max) (std::chrono::seconds(1),
            std::chrono::ceil<std::chrono::seconds>(
                deadline - std::chrono::steady_clock::now()));
        arguments.push_back(hpx::util::format(
            "--hpx:ini={}!={}", startup_timeout_entry, time_left.count()));
        arguments.push_back(hpx::util::format("--hpx:ini={}!={}",
            leave_timeout_entry, options.leave_timeout.count()));

        // Where no model will turn the recording on, it is on from the start,
        // also if this process has HPX_TRACING_ENABLED=0 in its environment,
        // which a new one on this machine inherits
        arguments.push_back(hpx::util::format("--hpx:ini={}!={}", tracing_entry,
            how.gets_model ? hpx::get_config_entry(tracing_entry, "1") :
                             std::string("1")));

        // As locality 0 has it, also from its command line (--hpx:ini or
        // --hpx:config), which a new locality doesn't get, or from
        // HPX_TRACING_BACKGROUND_WORK, which one on another host doesn't inherit
        if (std::string const background_work =
                hpx::get_config_entry(background_work_entry, "");
            !background_work.empty())
        {
            arguments.push_back(hpx::util::format(
                "--hpx:ini={}!={}", background_work_entry, background_work));
        }

        std::vector<hpx::id_type> const known = hpx::find_all_localities();

        // launch_connecting_locality waits until the locality has connected or
        // its process has ended, without a limit, so it runs in a task of its
        // own
        // The task may outlast this call and this object: it has copies of
        // what it needs
        hpx::future<process::child> launched =
            hpx::async(hpx::annotated_function(
                [host,
                    program = host.empty() ?
                        hpx::util::get_executable_filename() :
                        options.program,
                    ssh_options = options.ssh_options,
                    arguments = std::move(arguments)]() {
                    if (host.empty())
                    {
                        return process::launch_connecting_locality(
                            program, arguments);
                    }
                    return process::launch_connecting_locality(
                        process::on_host(host, hpx::process::ssh(ssh_options)),
                        program, arguments);
                },
                "launch locality"));

        // A locality that hasn't started in time ends itself, and the launch
        // fails then
        if (launched.wait_until(deadline + end_margin) !=
            hpx::future_status::ready)
        {
            // Should it connect after all, nobody uses it
            launched.then(hpx::annotated_function(
                [d, host, known = known](
                    hpx::future<process::child>&& late) mutable {
                    if (late.has_exception())
                    {
                        // It may have registered before it ended. No other one may
                        // be starting now, as that wouldn't answer either, and
                        // supervision takes care of those that have started.
                        std::lock_guard<hpx::mutex> l(d->start_mtx);
                        {
                            std::lock_guard<hpx::mutex> l2(d->mtx);
                            for (started_locality const& s : d->started)
                                known.push_back(s.id);
                        }
                        remove_dead(known);
                        return;
                    }
                    process::child child = late.get();
                    hpx::id_type const id = child.locality(hpx::launch::sync);
                    if (!id)
                        return;
                    d->discard(id,
                        started_process{.child = std::move(child),
                            .identity =
                                hpx::async<agents_this_process_action>(id),
                            .host = host,
                            .ssh_options = d->options.ssh_options});
                },
                "discard late locality"));
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::started_localities::start",
                "a new locality on {} hasn't connected within {} s", where,
                (options.start_timeout + end_margin).count());
        }
        if (launched.has_exception())
        {
            // It may have been registered already: hpx::finalize would wait for
            // it. (Only one locality is started at a time.)
            remove_dead(known);
        }
        process::child child = launched.get();

        // The new locality tells its id when it has connected, so it is
        // known once launch_connecting_locality has returned. The process
        // component lives here, so asking for it doesn't wait.
        hpx::id_type const id = child.locality(hpx::launch::sync);
        if (!id)
        {
            child.terminate().wait();
            HPX_THROW_EXCEPTION(hpx::error::invalid_status,
                "agents::started_localities::start",
                "the new locality on {} wasn't found", where);
        }

        // How to end its process, should it be lost
        started_process const process{.child = std::move(child),
            .identity = hpx::async<agents_this_process_action>(id),
            .host = host,
            .ssh_options = options.ssh_options};

        if (!host.empty())
        {
            hpx::async<agents_has_card_action>(id).then(
                [known = d->known_cards, host](hpx::future<bool>&& has_card) {
                    if (!has_card.has_exception() && !has_card.get())
                        known->set_without(host);
                });
        }

        // It can be ended from now on, also if this one fails
        if (!options.processes_file.empty() && !lists_itself)
        {
            process.identity.then(hpx::annotated_function(
                [d, host](hpx::shared_future<detail::process_identity> f) {
                    if (f.has_exception())
                        return;
                    d->add_to_list({.identity = f.get(),
                        .host = host,
                        .ssh_options = d->options.ssh_options});
                },
                "add process to list"));
        }

        // Join the new locality. Its supervision may not run yet: it starts
        // in run_started_locality(), after the locality has connected.
        // discover_and_join() waits until the name of its registry is known
        // (within the first half of the remaining time), and joins it then.
        // A locality that hasn't been joined in time isn't returned; a join
        // that completes later is left again by discover_and_join() itself.
        auto const remaining = deadline - std::chrono::steady_clock::now();
        std::vector<hpx::supervision::discovered_peer> discovered;
        std::exception_ptr failed;
        try
        {
            discovered = hpx::supervision::discover_and_join(d->registry,
                hpx::supervision::discovery_policy::only({id}),
                hpx::chrono::steady_duration(remaining));
        }
        catch (...)
        {
            failed = std::current_exception();
        }
        if (discovered.empty())
        {
            // Not in the catch block, as this waits
            d->discard(id, process);
            if (failed)
                std::rethrow_exception(failed);
            HPX_THROW_EXCEPTION(hpx::error::network_error,
                "agents::started_localities::start",
                "the new locality {} hasn't been joined within {} s", id,
                options.start_timeout.count());
        }
        hpx::supervision::joined_peer const joined =
            discovered.front().joined();
        std::uint64_t const join_epoch = joined.join_epoch;

        // Supervision mirrors the state of the joined locality here. Once
        // it has ended, or doesn't answer any more, the promise is set.
        auto const gone = std::make_shared<gone_state>(d->known_cards);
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
                    if (n.event == hpx::supervision::event::running &&
                        gone->suspect(false))
                    {
                        std::fprintf(stderr,
                            "locality %u was suspected of being lost, but goes "
                            "on\n",
                            hpx::naming::get_locality_id_from_id(id));
                    }
                    return true;    // keep watching
                }

                // It has left on purpose: it disconnects, and removes itself
                // from AGAS. What may be left of it is removed once its
                // process has ended (see leave() and finish()).
                if (n.event == hpx::supervision::event::completed)
                {
                    // Release, before gone is set: whoever sees the
                    // locality gone sees whether it left, too.
                    gone->left.store(true, std::memory_order_release);
                    gone->set_gone(id);
                    return false;    // nothing more to watch
                }

                remove_lost(id, gone, process);
                return false;    // nothing more to watch
            },
            join_epoch);

        hpx::post(hpx::annotated_function(
            [=]() {
                try
                {
                    watch_process(id, gone, process);
                }
                catch (std::exception const& e)
                {
                    // Supervision still notices a loss, only later
                    std::fprintf(stderr,
                        "watching the process of locality %u failed: %s\n",
                        hpx::naming::get_locality_id_from_id(id), e.what());
                }
            },
            "watch process of locality"));

        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            d->started.push_back(started_locality{.id = id,
                .process = process,
                .on_gone = gone,
                .joined = joined,
                .for_agents = use == locality_use::agents});
        }

        // Until it has told its identity, its end can't be made certain. If it
        // is lost before, whoever uses it learns that as at any other time.
        hpx::when_any(process.identity, gone->future).wait_until(deadline);
        return joined;
    }

    std::vector<hpx::supervision::joined_peer>
    server::started_localities::alive() const
    {
        auto const d = data_;    // see data_

        std::lock_guard<hpx::mutex> l(d->mtx);
        std::vector<hpx::supervision::joined_peer> result;
        for (started_locality const& s : d->started)
        {
            if (s.for_agents && !s.is_gone() && !s.occupied->leaving &&
                !s.on_gone->is_suspected())
            {
                result.push_back(s.joined);
            }
        }
        return result;
    }

    locality_counts server::started_localities::counts() const
    {
        auto const d = data_;    // see data_

        std::lock_guard<hpx::mutex> l(d->mtx);
        return {.started = d->started.size(),
            .gone = static_cast<std::size_t>(
                std::ranges::count_if(d->started, &started_locality::is_gone))};
    }

    hpx::future<hpx::id_type> server::started_localities::when_gone(
        hpx::id_type const& locality) const
    {
        auto const d = data_;    // see data_
        hpx::shared_future<hpx::id_type> gone = d->when_gone(locality);

        // An empty future can't be sent back, it means "never" here
        if (!gone.valid())
        {
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::started_localities::when_gone",
                "the locality wasn't started here");
        }
        return unshare(gone);
    }

    locality_fate server::started_localities::wait_for_fate(
        hpx::id_type const& locality, wait_until const until) const
    {
        auto const d = data_;    // see data_

        std::shared_ptr<gone_state> const found = d->find_gone(locality);
        if (!found)
            return locality_fate::answers;

        // Asks the locality for something, as an answer tells at once that it
        // isn't lost. On a thread of its own: connecting to a lost one takes a
        // while.
        std::size_t const answers_before = found->count_answers();
        hpx::post(hpx::annotated_function(
            [found, locality]() {
                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::async<agents_this_process_action>(locality).get(ec);
                if (!ec)
                    found->set_answered();
            },
            "ask suspected locality"));

        // Without an answer, it may only be busy. Supervision suspects a
        // locality that has missed two heartbeats, which takes half a detection
        // time. One that isn't suspected after a whole one is still there.
        return found->wait_for_fate(until, answers_before,
            hpx::supervision::get_failure_detection_timeout());
    }

    bool server::started_localities::leaving(hpx::id_type const& locality) const
    {
        auto const d = data_;    // see data_

        std::lock_guard<hpx::mutex> l(d->mtx);
        started_locality const* s = d->find(locality);
        return s != nullptr && s->occupied->leaving;
    }

    hpx::future<void> server::started_localities::leave(
        hpx::id_type const& locality) const
    {
        auto const d = data_;    // see data_

        std::optional<started_locality> found;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            started_locality* const s = d->find(locality);
            if (s == nullptr || s->occupied->leaving)
                return hpx::make_ready_future();

            // From now on, alive() leaves it out, so no agent goes there
            // any more.
            s->occupied->leaving = true;
            s->occupied->set_empty_if_done();
            found = *s;
        }

        return hpx::async(hpx::annotated_function(
            [s = *std::move(found), registry = d->registry,
                timeout = d->options.leave_timeout]() mutable {
                // Wait until the agents there have moved away. If the locality
                // is gone meanwhile, there is nothing left to do.
                hpx::when_any(s.occupied->when_empty, s.on_gone->future).get();
                if (s.is_gone())
                    return;

                // It leaves on its own: it tells supervision that it has ended
                // (event::completed), which the observer passes on (see
                // start()), and disconnects. One that hasn't ended within the
                // time is ended here.
                hpx::error_code ec(hpx::throwmode::lightweight);
                hpx::async<agents_request_leave_action>(
                    s.id, static_cast<std::int64_t>(timeout.count()))
                    .get(ec);
                if (s.on_gone->future.wait_for(timeout) !=
                    hpx::future_status::ready)
                    s.on_gone->end_process(s.id, s.process);

                // Its process ends once it has disconnected
                wait_for_end(s, timeout);

                // In case it couldn't disconnect: remove what is left of it.
                // This does nothing if supervision lost it meanwhile, and has
                // removed it already.
                s.on_gone->set_gone(s.id);
                s.on_gone->clean_up(s.id);

                // Leave the join of start() only now: until the locality is
                // gone, the observer here has to learn of its end. A locality
                // that has ended or was lost is evicted already, then there is
                // nothing to release. Errors are ignored, as above.
                registry.leave(s.id, s.joined).wait();
            },
            "stop locality"));
    }

    bool server::started_localities::kill(hpx::id_type const& locality) const
    {
        auto const d = data_;    // see data_
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            started_locality const* const s = d->find(locality);
            if (s == nullptr ||
                s->on_gone->killed.exchange(true, std::memory_order_relaxed))
                return false;
        }

        // There is no answer, so nothing to wait for
        hpx::post<agents_crash_action>(locality);
        return true;
    }

    std::optional<std::chrono::milliseconds>
    server::started_localities::end_process(hpx::id_type const& locality) const
    {
        auto const d = data_;    // see data_

        std::optional<started_locality> found;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            if (started_locality const* const s = d->find(locality))
                found = *s;
        }
        if (!found || !found->is_gone())
            return {};

        std::optional<std::chrono::steady_clock::time_point> const ended =
            found->on_gone->end_process(found->id, found->process);
        if (!ended)
            return {};
        return std::chrono::floor<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - *ended);
    }

    int run_started_locality(std::chrono::milliseconds detect)
    {
        // Start the supervision here. It joins only locality 0: this locality
        // needs nobody else, and looking for the other started localities
        // could find one that is just leaving. Once this has started,
        // locality 0 finds the name of its registry and joins this locality in
        // turn (see started_localities::start). 0 leaves HPX's detection time.
        //
        // Until then nobody notices if locality 0 is lost. HPX's limit for the
        // start (see started_localities::start) holds only until hpx_main has
        // begun, so this needs one of its own, as long as that. Together they
        // may take twice as long.
        std::chrono::seconds const start_timeout =
            get_seconds(startup_timeout_entry, std::chrono::seconds(0));
        std::shared_ptr<std::atomic<bool>> joined;
        if (start_timeout.count() > 0)
            joined = detail::end_unless_done(start_timeout, "starting");

        hpx::supervision::set_failure_detection_timeout(detect);
        hpx::supervision::registry registry =
            hpx::supervision::init(hpx::launch::sync,
                hpx::supervision::init_params{
                    .discovery = hpx::supervision::discovery_policy::only(
                        {hpx::find_root_locality()})});
        std::uint64_t const epoch =
            hpx::supervision::query_state(hpx::launch::sync, registry).epoch;
        hpx::supervision::publish_event(hpx::launch::sync, registry,
            hpx::supervision::event::running, epoch);
        if (joined)
            joined->store(true, std::memory_order_relaxed);

        // Supervision stops when the shutdown begins, which may then wait for
        // a locality 0 that is gone. So it gets as long as supervision would
        // have needed to notice that, and the time that leaving may take.
        hpx::register_pre_shutdown_function([] {
            detail::end_unless_done(
                2 * hpx::supervision::get_failure_detection_timeout() +
                    get_seconds(
                        leave_timeout_entry, locality_options{}.leave_timeout),
                "shutting down");
        });
        hpx::register_shutdown_function(&detail::forget_supervision);
        detail::supervision_started(std::move(registry), epoch);

        // The agents run in actions of their own, and nothing has to wait
        // here: hpx_main returns at once. A suspended thread would keep the
        // termination detection of hpx::finalize from ending, which runs
        // before any shutdown function. This locality ends in one of three
        // ways:
        //
        // - locality 0 asks it to leave (started_localities::leave), and it
        //   leaves in a thread of its own (detail::leave);
        // - the application ends: hpx::finalize on locality 0 ends this
        //   locality as well, and its supervision stops by itself;
        // - locality 0 is lost: supervision here watches it, and once it finds
        //   it gone, its default handler ends this process with exit code 69
        //   (hpx::supervision::root_locality_failed_exit_code), without HPX's
        //   shutdown, which would wait for locality 0. It finds that out
        //   within the detection time, as locality 0 does for this one.
        return 0;
    }

    std::uint64_t server::started_localities::occupy(
        hpx::id_type const& locality, hpx::id_type const& holder)
    {
        auto const d = data_;    // see data_

        std::shared_ptr<void> token;
        {
            std::lock_guard<hpx::mutex> l(d->mtx);
            started_locality const* const s = d->find(locality);
            if (s == nullptr)
                return 0;    // not one of those started here
            ++s->occupied->agents;

            // The token only counts, it points to nothing. Its deleter keeps
            // the entry alive, and may run after this object has ended.
            std::weak_ptr<data> const weak = d;
            token = std::shared_ptr<void>(static_cast<void*>(nullptr),
                [weak, occupied = s->occupied](void*) {
                    auto const state = weak.lock();
                    if (!state)
                        return;
                    std::lock_guard<hpx::mutex> l(state->mtx);
                    --occupied->agents;
                    occupied->set_empty_if_done();
                });
        }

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
            hpx::shared_future<hpx::id_type> gone = d->when_gone(holder);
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
        return call<server::started_localities::alive_action>();
    }

    locality_counts started_localities::counts() const
    {
        return call<server::started_localities::counts_action>();
    }

    hpx::future<void> started_localities::finish() const
    {
        return hpx::async<server::started_localities::finish_action>(
            this->get_id());
    }

    hpx::supervision::joined_peer started_localities::start(
        locality_use const use) const
    {
        return call<server::started_localities::start_action>(use);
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

    locality_fate started_localities::wait_for_fate(
        hpx::id_type const& locality, wait_until const until) const
    {
        return call<server::started_localities::wait_for_fate_action>(
            locality, until);
    }

    std::shared_ptr<void> started_localities::occupy(
        hpx::id_type const& locality) const
    {
        std::uint64_t const number =
            call<server::started_localities::occupy_action>(
                locality, hpx::find_here());
        if (number == 0)
            return nullptr;    // not one of those started on locality 0

        // Points to nothing, as the tokens on locality 0. Its deleter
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
        return call<server::started_localities::leaving_action>(locality);
    }

    hpx::future<void> started_localities::leave(
        hpx::id_type const& locality) const
    {
        return hpx::async<server::started_localities::leave_action>(
            this->get_id(), locality);
    }

    bool started_localities::kill(hpx::id_type const& locality) const
    {
        return call<server::started_localities::kill_action>(locality);
    }

    std::optional<std::chrono::milliseconds> started_localities::end_process(
        hpx::id_type const& locality) const
    {
        return call<server::started_localities::end_process_action>(locality);
    }

    started_localities create_started_localities(locality_options options)
    {
        // local_new: the options don't have to be serialized
        return hpx::local_new<server::started_localities>(std::move(options));
    }

    void watch_started_locality(started_localities const& started,
        hpx::id_type where, hpx::shared_future<void> const& stopped,
        std::function<hpx::id_type()> const& replace)
    {
        for (;;)
        {
            hpx::shared_future<hpx::id_type> const gone =
                started.when_gone(where);
            hpx::wait_any(gone, stopped);
            if (stopped.is_ready())
                return;
            where = replace();
        }
    }
}    // namespace agents
