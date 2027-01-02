//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/modules/format.hpp>

#include "agents/hub.hpp"

#include "agents/agent.hpp"
#include "agents/agent_factory.hpp"
#include "agents/conversation.hpp"
#include "agents/conversation_store.hpp"
#include "agents/definition.hpp"
#include "agents/futures.hpp"
#include "agents/router.hpp"
#include "agents/state_locality.hpp"
#include "model/model.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::hub>, agents_hub)
HPX_REGISTER_ACTION(agents::server::hub::ask_action, agents_hub_ask_action)
HPX_REGISTER_ACTION(
    agents::server::hub::finish_action, agents_hub_finish_action)
HPX_REGISTER_ACTION(
    agents::server::hub::replace_model_action, agents_hub_replace_model_action)
HPX_REGISTER_ACTION(
    agents::server::hub::fail_model_action, agents_hub_fail_model_action)
HPX_REGISTER_ACTION(agents::server::hub::replace_conversation_store_action,
    agents_hub_replace_conversation_store_action)

namespace agents {

    namespace {

        // A locality that supervision here hasn't joined: calls to it don't
        // go through supervision (see do_step)
        hpx::supervision::joined_peer unjoined(hpx::id_type const& locality)
        {
            return hpx::supervision::joined_peer{.target = locality,
                .join_epoch = hpx::supervision::unjoined_epoch};
        }

        // The names under which locality 0 keeps the references to the agents
        // of a hub: /0/accretix/hub-<id of the hub>/<number of the question>.
        // The hub itself holds no reference, only unmanaged ids, so nothing
        // of its agents is lost with its locality: HPX can't give back the
        // credits of a lost locality, and the agents would live for good.
        std::string agent_names(hpx::id_type const& hub)
        {
            // The id without the bits for credits and caching, so that it is
            // the same for every reference to the hub
            hpx::naming::gid_type const id =
                hpx::naming::detail::get_stripped_gid(hub.get_gid());
            return hpx::util::format("/0/accretix/hub-{:016" PRIx64
                                     "}{:016" PRIx64 "}",
                id.get_msb(), id.get_lsb());
        }

        // The name of the agent for the question with the given number
        std::string agent_name(
            hpx::id_type const& hub, std::uint64_t const number)
        {
            return hpx::util::format("{}/{}", agent_names(hub), number);
        }

        // Removes a name of an agent, which releases the agent if the name
        // held the last reference to it. A name that isn't there is no
        // error: the agent was released before.
        void forget_name(std::string const& name)
        {
            hpx::error_code ec(hpx::throwmode::lightweight);
            hpx::agas::unregister_name(hpx::launch::sync, name, ec);
        }

        // Releases the agents of a hub that was lost, by removing their names.
        // Returns how many there were.
        std::size_t release_agents(hpx::id_type const& hub)
        {
            // The references that find_symbols returns end with the map
            auto const names = hpx::agas::find_symbols(
                hpx::launch::sync, hpx::util::format("{}/*", agent_names(hub)));
            for (auto const& entry : names)
                forget_name(entry.first);
            return names.size();
        }

        // Refuses a question (see is_refused_question): throws the error code
        // of a refusal
        [[noreturn]] void refuse(std::string const& why)
        {
            HPX_THROW_EXCEPTION(hpx::error::version_unknown,
                "agents::server::hub::ask", "{}", why);
        }

        // Where the next agent lives: on the other localities in turn. Without
        // any, all agents stay here.
        //
        // This asks each time, as localities can join and leave while the
        // application runs. If the hub has started localities, only those
        // that were started for agents and are still there are used. The
        // hub's own locality is only used if there is no other: it must not
        // fail, so it shouldn't do more than managing the agents.
        //
        // Returns the locality with its epoch, for the calls through
        // supervision. Supervision here hasn't joined the localities of
        // hpxrun.py, nor this one: their epoch is unjoined_epoch, calls to
        // them don't go through supervision (see do_step).
        hpx::supervision::joined_peer next_place(hub_options const& options)
        {
            static std::atomic<std::size_t> next{0};

            std::vector<hpx::supervision::joined_peer> places;
            if (options.started)
            {
                places = options.started.alive();
            }
            else
            {
                std::ranges::transform(hpx::find_remote_localities(),
                    std::back_inserter(places), unjoined);
            }
            if (places.empty())
                return unjoined(hpx::find_here());
            // Only a counter: it orders nothing else, so relaxed suffices
            return places[next.fetch_add(1, std::memory_order_relaxed) %
                places.size()];
        }

        // An agent, and the locality it lives on. The hub chooses the place
        // itself, so it knows it without asking AGAS. Its id names locality 0,
        // which manages it, not the place (see create).
        struct placed_agent
        {
            agent a;

            // the locality, with the epoch for the calls through supervision
            // (see next_place)
            hpx::supervision::joined_peer place;

            // counts the agent on a started locality, which leaves only once
            // no agent is there any more (see started_localities::occupy)
            std::shared_ptr<void> occupancy;
        };

        // An agent that is placed on a locality
        placed_agent placed(agent a, hpx::supervision::joined_peer const& place,
            hub_options const& options)
        {
            std::shared_ptr<void> occupancy;
            if (options.started)
                occupancy = options.started.occupy(place.target);
            return {std::move(a), place, std::move(occupancy)};
        }

        // Moves an agent to the next place in turn. HPX migrates it, and its
        // name stays the same.
        //
        // Migration involves up to four localities: the one that asks (here),
        // the one managing the name (locality 0, see create), and the
        // old and the new place. If the new place is lost meanwhile, the
        // migration fails and the agent stays where it was. If the old place
        // is lost, the agent is lost with it, and the call throws; the caller
        // creates it anew from its last state then (see server::hub::answer).
        //
        // The agent's state is the same as its last step returned it: only
        // the hub calls an agent, and only one step at a time, so nothing of
        // the agent runs or waits while it moves.
        //
        // Returns once the agent has arrived: the caller gives up the old
        // place (its occupancy) only then, so a locality that leaves doesn't
        // end while the agent is still there. A failed migration throws.
        placed_agent move(placed_agent const& p, hub_options const& options)
        {
            hpx::supervision::joined_peer const place = next_place(options);
            hpx::id_type const id = hpx::components::migrate<server::agent>(
                p.a.get_id(), place.target)
                                        .get();
            return placed(agent(id), place, options);
        }

        // Creates an agent that starts with the given state, at its place.
        // It gets the hub's id, so that coordinators can ask the hub.
        //
        // Its name is managed by AGAS on locality 0, wherever the agent lives:
        // calls to an agent that can migrate go through the locality managing
        // its name. Locality 0 runs as long as the application, the hub's
        // locality may be lost. So the agents and their names outlive the hub,
        // and no code of the agent runs on locality 0.
        //
        // Locality 0 holds the only reference to it, under the given name
        // (see agent_names), and the hub gets an unmanaged id. An agent the
        // name referred to before, one that was lost, is released.
        placed_agent create(conversation const& c, model const& m,
            hpx::id_type const& hub, std::string const& name,
            hub_options const& options)
        {
            hpx::supervision::joined_peer const place = next_place(options);
            // by the factory of its kind, which knows its type
            agent const a(get_agent_factory(c.kind).create(
                hpx::named_target(place.target, hpx::find_root_locality()), c,
                m.get_id(), hub));

            forget_name(name);
            hpx::agas::register_name(hpx::launch::sync, name, a.get_id());

            // a's reference ends here, the name keeps the agent alive
            return placed(agent(a.get_id().make_unmanaged()), place, options);
        }

        // Parks an agent and gets it back: HPX serializes it, keeps the bytes
        // in the storage, and creates it again, on the next place in turn,
        // with the same name. While it is parked, the agent needs no thread
        // and no locality: this is for agents that wait for a long time. A
        // real hub would wait in between until there is something to do for
        // the agent, or a locality to live on.
        placed_agent park_and_unpark(placed_agent const& p,
            hpx::components::component_storage const& storage,
            hub_options const& options)
        {
            hpx::components::migrate_to_storage<server::agent>(
                p.a.get_id(), storage.get_id())
                .get();
            hpx::supervision::joined_peer const place = next_place(options);
            return placed(
                agent(hpx::components::migrate_from_storage<server::agent>(
                    p.a.get_id(), place.target)),
                place, options);
        }

        // Whether supervision suspects the agent's locality of being lost. Then
        // its call may never end.
        bool is_suspected(placed_agent const& p, hub_options const& options)
        {
            hpx::id_type const& where = p.place.target;
            if (!options.started || where == hpx::find_here() ||
                std::ranges::any_of(options.started.alive(),
                    [&](hpx::supervision::joined_peer const& peer) {
                        return peer.target == where;
                    }))
            {
                return false;
            }

            // alive() also leaves out a locality that is about to leave, but
            // that one waits for its agents. Asked last, as it may begin to
            // leave at any time.
            return !options.started.leaving(where);
        }

        // Cancels the request of an agent that is given up, if there is one.
        // Doesn't wait for that, and doesn't mind if the model is lost.
        void cancel_request(model const& m, requester const& who)
        {
            try
            {
                [[maybe_unused]] auto const cancelled = m.cancel(who);
            }
            catch (hpx::exception const&)
            {
                // the request is gone with the model
            }
        }

        // Waits for the step of an agent.
        //
        // The timeout is for a model or a tool that hangs, not for a model that
        // has too much to do: with many questions, most of a step is waiting
        // for a place there. An agent that is given up for that asks again, and
        // the model gets even more to do. So once the time is over, the model
        // tells what it does with the request:
        // - It waits: the step gets the timeout once more, as often as needed,
        //   unless no request at all gets or leaves a place. As each may take
        //   the timeout, the model hangs if nothing changes for twice as long.
        // - The model works on it: that may take the timeout.
        // - It doesn't know it. The agent waits for others that it has asked
        //   (asks_others), which have time limits of their own. Or its tool has
        //   started just now, after a long wait, or hangs: the step gets the
        //   timeout once more, but only once.
        // A model that doesn't tell in time hangs itself.
        //
        // A step that runs an announced call (runs_announced) has no request.
        // The model isn't asked then: if it is lost meanwhile, the tool still
        // runs, and nobody would know whether it has. The step gets the timeout
        // twice, like any other whose tool takes long.
        conversation wait_for_step(hpx::future<conversation> step,
            placed_agent const& p, model const& m, bool const runs_announced,
            hpx::function<bool()> const& asks_others,
            hub_options const& options)
        {
            using phase = request_state::phase;
            using std::chrono::microseconds;

            microseconds const timeout = options.step_timeout;
            auto const give_up = [](char const* why) {
                HPX_THROW_EXCEPTION(hpx::error::future_wait_timed_out,
                    "agents::wait_for_step", "{}", why);
            };

            microseconds next = timeout;
            bool last = false;
            while (step.wait_for(next) == hpx::future_status::timeout)
            {
                if (is_suspected(p, options))
                    give_up("the agent's locality doesn't answer");

                if (runs_announced)
                {
                    if (last)
                    {
                        give_up("the agent or its tool takes longer than "
                                "--step-timeout");
                    }
                    last = true;
                    continue;
                }

                hpx::future<request_state> asked =
                    m.look(to_requester(p.a.get_id()));
                if (asked.wait_for((std::min) (timeout,
                        microseconds(std::chrono::seconds(10)))) ==
                    hpx::future_status::timeout)
                {
                    give_up("the model doesn't answer");
                }
                request_state const state = asked.get();
                microseconds const worked(state.working_us);

                next = timeout;
                if (state.now == phase::waiting)
                {
                    if (microseconds(state.unchanged_us) > 2 * timeout)
                        give_up("the model hangs, no request gets a place");
                }
                else if (state.now == phase::working)
                {
                    if (worked >= timeout)
                        give_up("the model takes longer than --step-timeout");
                    next = timeout - worked;
                }
                else if (!asks_others())
                {
                    if (last)
                    {
                        give_up("the agent or its tool takes longer than "
                                "--step-timeout");
                    }
                    last = true;
                    continue;
                }
                last = false;
            }
            return step.get();
        }

        // One step of the agent. If its locality is lost before the step has
        // ended, this throws: HPX completes the calls to a component that can
        // migrate once the locality it lives on is lost.
        //
        // On a locality that supervision has joined, the step goes through
        // supervision: it doesn't run if that locality is no longer the
        // incarnation that was joined, or supervision there has latched a
        // terminal event for it. Then this throws hpx::error::target_fenced:
        // the agent is treated as lost, and a new one continues, as for any
        // other error. The check is made on the agent's locality only, as
        // the agent's id names locality 0 (see
        // hpx::supervision::dispatch_work). If the agent itself is gone, it
        // can't be resolved any more, and this throws another error.
        //
        // If the agent's locality is lost, the call may not end before HPX
        // notices it, or at all. So the hub gives the agent up as well if the
        // step takes too long (see wait_for_step): this throws
        // hpx::error::future_wait_timed_out then.
        conversation do_step(placed_agent const& p, model const& m,
            bool const runs_announced, hpx::function<bool()> const& asks_others,
            hub_options const& options)
        {
            hpx::future<conversation> step =
                p.place.join_epoch == hpx::supervision::unjoined_epoch ?
                p.a.do_step() :
                p.a.do_step(p.place.join_epoch);
            return wait_for_step(
                std::move(step), p, m, runs_announced, asks_others, options);
        }

        // The outcome stands, the hub won't ask for this conversation again:
        // the hub's model, whichever it is now, forgets it (its KV store), also
        // without an answer. If that fails, or if there is no model any more,
        // it only costs memory, so the hub waits for it no longer than for a
        // step, the wait for the next model included, and only reports a
        // failure.
        void end_conversation(detail::current_model& models,
            conversation const& c, std::uint64_t const number,
            std::chrono::seconds const timeout)
        {
            try
            {
                auto const until = std::chrono::steady_clock::now() + timeout;
                hpx::future<void> ended = models.get(until).m.end(c);
                if (ended.wait_until(until) == hpx::future_status::timeout)
                {
                    std::fprintf(stderr,
                        "hub: the model doesn't end conversation %" PRIu64
                        " in time\n",
                        number);
                }
                else
                {
                    ended.get();
                }
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr,
                    "hub: the model keeps conversation %" PRIu64 ": %s\n",
                    number, e.what());
            }
        }

        // Stops a model that isn't used any more, see server::model::stop. If
        // that fails, the program may not end, so this reports it. A lost
        // locality has nothing left to stop.
        void stop_model(model const& m)
        {
            // The model first answers the requests of steps that were given up,
            // if there are any. After this time it goes on with them, and the
            // program ends once it is done.
            constexpr std::chrono::seconds timeout{60};
            try
            {
                hpx::future<void> stopped = m.stop();
                if (stopped.wait_for(timeout) == hpx::future_status::timeout)
                    std::fprintf(stderr, "the model still answers requests\n");
                else
                    stopped.get();
            }
            catch (std::exception const& e)
            {
                std::fprintf(
                    stderr, "the model couldn't be stopped: %s\n", e.what());
            }
        }

        // The requests to a model that isn't used any more. 0 if its locality
        // was lost after the last answer (an empty model: that is known
        // already): the answers don't depend on it.
        std::size_t count_requests(model const& m)
        {
            try
            {
                if (m)
                    return m.get_requests();
                std::fprintf(stderr,
                    "the requests to the model aren't known: its locality was "
                    "lost\n");
                return 0;
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr,
                    "the requests to the model aren't known: %s\n", e.what());
                return 0;
            }
        }

        // Asks the hub's model, for the router. If the model's locality is
        // lost (see kept_model), asks the next model once it is there.
        tool_call ask_model(detail::current_model& models,
            conversation const& c, hub_options const& options)
        {
            for (;;)
            {
                detail::model_in_use const used = models.get();
                std::exception_ptr failed;
                try
                {
                    return used.m.ask(c).get();
                }
                catch (hpx::exception const& e)
                {
                    if (is_refused_question(e))
                        throw;
                    failed = std::current_exception();
                }

                // Not in the catch block: a thread that waits there may go on
                // on another worker thread, which has no exception to rethrow
                if (!models.wait_to_ask_again(used, options.started))
                    std::rethrow_exception(failed);
            }
        }

        // Decides the kind of the agent for a question without one: asks the
        // model once (see router.hpp). The decision stays in the
        // conversation, also when the agent moves or is lost. Returns false
        // without a valid decision.
        bool decide_kind(
            outcome& o, detail::current_model& models, hub_options const& opts)
        {
            o.routing = route(o.history.question, [&](conversation const& r) {
                return ask_model(models, r, opts);
            });
            definition const* const d = get_decision(o.routing);
            if (d == nullptr)
                return false;
            o.history.kind = d->kind();
            return true;
        }

        // Once gone is ready, starts a new locality if the options ask for it
        template <typename T>
        hpx::future<void> replace_when_gone(
            hpx::future<T> gone, hub_options const& options)
        {
            if (!options.replace_gone)
                return hpx::future<void>(std::move(gone));
            return gone.then(hpx::annotated_function(
                [started = options.started](auto&& f) {
                    f.get();
                    started.start();
                },
                "start locality again"));
        }

        // Kills one of the started localities that are still there, for
        // tests. Its agents have to go on elsewhere.
        void kill_one(hub_options const& options, detail::shared_state& shared)
        {
            // A killed locality counts as alive until supervision notices
            // that it is gone. Kill each one only once.
            for (hpx::supervision::joined_peer const& peer :
                options.started.alive())
            {
                hpx::id_type const& l = peer.target;
                if (options.started.kill(l))
                {
                    shared.run_in_background(replace_when_gone(
                        unshare(options.started.when_gone(l)), options));
                    return;
                }
            }
        }

        // Lets one of the started localities that are still there leave on
        // purpose. Its agents move away before it leaves, see
        // server::hub::answer. That takes a while, so it doesn't wait for it.
        void leave_one(hub_options const& options, detail::shared_state& shared)
        {
            auto const alive = options.started.alive();
            if (!alive.empty())
            {
                shared.run_in_background(replace_when_gone(
                    options.started.leave(alive.front().target), options));
            }
        }

        // What the tests ask for after a step of an agent (hub_options
        // move_every to leave_every). Returns false if the agent is to be
        // given up, as if its locality had ended.
        bool exercise(placed_agent& p, outcome& o,
            hpx::components::component_storage const& storage,
            hub_options const& options, detail::shared_state& shared)
        {
            // only a counter, see next_place()
            std::size_t const all =
                shared.steps.fetch_add(1, std::memory_order_relaxed) + 1;
            auto const every = [](std::size_t const n, std::size_t const k) {
                return k != 0 && n % k == 0;
            };
            if (options.started)
            {
                if (every(all, options.kill_every))
                    kill_one(options, shared);
                if (every(all, options.leave_every))
                    leave_one(options, shared);
            }

            std::size_t const n = o.history.steps.size();
            if (every(n, options.lose_every))
                return false;
            if (every(n, options.move_every))
            {
                p = move(p, options);
                ++o.moved;
            }
            if (every(n, options.park_every))
            {
                p = park_and_unpark(p, storage, options);
                ++o.parked;
            }
            return true;
        }

        // Keeps a numbered question in the hub's conversation store: reads it
        // when the question starts, writes its conversation after each step,
        // one write after the other without waiting for them (but see save),
        // and erases it once the outcome stands. A write that fails is dropped:
        // the store was lost, and the next one gets the conversation with the
        // next step. Does nothing without a store, or for a question the hub
        // numbered itself (see hub_options::conversations).
        class kept_conversation
        {
        public:
            kept_conversation(detail::current_conversations& stores,
                std::uint64_t const number, hub_options const& options)
              : stores_(stores)
              , number_(number)
              , timeout_(options.step_timeout)
              , generation_(stores.get().generation)
              , used_(number != 0 && number <= options.numbered &&
                    static_cast<bool>(stores.get().store))
            {
            }

            // The question's conversation as a lost hub left it; one with
            // number 0 if there is none, or the store can't be read in time.
            // If the store is replaced meanwhile, asks the next one.
            conversation read() const
            {
                if (!used_)
                    return {};
                auto const until = std::chrono::steady_clock::now() + timeout_;
                try
                {
                    while (true)
                    {
                        auto const from = stores_.get();
                        auto any = hpx::when_any(
                            from.store.read(number_), from.replaced);
                        if (any.wait_until(until) ==
                            hpx::future_status::timeout)
                            return {};
                        auto result = any.get();
                        if (result.index == 0)
                            return hpx::get<0>(result.futures).get();
                    }
                }
                catch (std::exception const&)
                {
                    return {};
                }
            }

            void write(conversation const& c)
            {
                if (!used_)
                    return;
                auto to = current();
                last_ = after(std::move(last_), [to = std::move(to), c]() {
                    return to.store.write(c, to.owner);
                });
            }

            // Writes the conversation and waits until the store has it. If the
            // store is lost, the next one gets it. Returns false if none has it
            // in time.
            bool save(conversation const& c)
            {
                if (!used_)
                    return true;
                auto const until = std::chrono::steady_clock::now() + timeout_;
                while (true)
                {
                    auto const to = current();
                    hpx::shared_future<void> const written =
                        after(std::move(last_), [to, c]() {
                            return to.store.write(c, to.owner);
                        }).share();
                    last_ = unshare(written);

                    // a call to a lost store may never complete, but then the
                    // store is replaced
                    while (written.wait_for(std::chrono::milliseconds(10)) ==
                            hpx::future_status::timeout &&
                        !to.replaced.is_ready())
                    {
                        if (std::chrono::steady_clock::now() >= until)
                            return false;
                    }
                    if (written.has_value())
                        return true;

                    // lost, or it belongs to another hub now
                    if (to.replaced.wait_until(until) ==
                        hpx::future_status::timeout)
                        return false;
                }
            }

            // Doesn't wait for the erasure: the question has its answer, and
            // isn't asked again
            void erase()
            {
                if (!used_)
                    return;
                auto to = current();
                [[maybe_unused]] hpx::future<void> erased = after(
                    std::move(last_), [to = std::move(to), number = number_]() {
                        return to.store.erase(number, to.owner);
                    });
            }

        private:
            // The store to call next. The calls to a lost one may never
            // complete (those HPX forwards through locality 0 lose their
            // errors), so the calls to the next one don't wait for them.
            detail::current_conversations::in_use current()
            {
                auto to = stores_.get();
                if (to.generation != generation_)
                {
                    last_ = {};
                    generation_ = to.generation;
                }
                return to;
            }

            // Calls send once the previous call is done, and gives its error.
            // The next call doesn't look at the result of the previous one. No
            // thread waits for a call without a limit (one to a lost store may
            // never complete, and a thread waiting for it would keep HPX from
            // ending).
            template <typename Send>
            static hpx::future<void> after(
                hpx::future<void> previous, Send send)
            {
                if (!previous.valid())
                    previous = hpx::make_ready_future();
                return previous.then(hpx::annotated_function(
                    [send = std::move(send)](
                        hpx::future<void>&&) -> hpx::future<void> {
                        try
                        {
                            return send();
                        }
                        catch (std::exception const&)
                        {
                            return hpx::make_exceptional_future<void>(
                                std::current_exception());
                        }
                    },
                    "update conversation store"));
            }

            detail::current_conversations& stores_;
            std::uint64_t const number_;
            std::chrono::seconds const timeout_;
            std::uint64_t generation_;    // of the store last_ calls
            hpx::future<void> last_;
            bool const used_;
        };

        // The announced call of a tool that must not run twice has ended
        // without a result: the model reads why, and decides what to do
        void end_announced(conversation& c, char const* why)
        {
            step s;
            s.call = std::move(c.announced);
            s.error = why;
            c.add(std::move(s));
        }

        // The agent was lost after the call was announced. The tool may have
        // run, or may still be running.
        constexpr char const* maybe_run =
            "it isn't known whether the tool has run, as the agent was lost "
            "meanwhile: don't call it again if that could do harm";

        // Throws if there is a failure, without the lock: the exception is
        // made and thrown without it held
        void throw_if_failed(
            std::unique_lock<hpx::mutex>& l, std::string const& failure)
        {
            if (failure.empty())
                return;
            std::string const what = failure;
            l.unlock();
            HPX_THROW_EXCEPTION(hpx::error::service_unavailable,
                "agents::throw_if_failed", "{}", what);
        }
    }    // namespace

    bool is_refused_question(hpx::exception const& e)
    {
        return e.get_error() == hpx::error::version_unknown;
    }

    detail::current_model::current_model(
        model const& m, hpx::id_type const& where)
      : current{m, where, 0}
    {
    }

    detail::model_in_use detail::current_model::get()
    {
        std::unique_lock<hpx::mutex> l(mtx);
        changed.wait(l, [&]() { return current.m || !failure.empty(); });
        throw_if_failed(l, failure);
        return current;
    }

    detail::model_in_use detail::current_model::get(
        std::chrono::steady_clock::time_point const until)
    {
        std::unique_lock<hpx::mutex> l(mtx);
        if (!changed.wait_until(
                l, until, [&]() { return current.m || !failure.empty(); }))
        {
            l.unlock();
            HPX_THROW_EXCEPTION(hpx::error::future_wait_timed_out,
                "agents::current_model::get", "there is no next model yet");
        }
        throw_if_failed(l, failure);
        return current;
    }

    void detail::current_model::wait_after(std::uint64_t const generation)
    {
        std::unique_lock<hpx::mutex> l(mtx);
        changed.wait(l, [&]() {
            return !failure.empty() ||
                (current.generation > generation && current.m);
        });
        throw_if_failed(l, failure);
    }

    bool detail::current_model::wait_to_ask_again(
        model_in_use const& used, started_localities const& started)
    {
        if (!used.where || !started)
            return false;
        locality_fate const fate =
            started.wait_for_fate(used.where, wait_until::settled);
        if (fate == locality_fate::gone)
            wait_after(used.generation);
        return fate != locality_fate::answers;
    }

    void detail::current_model::replace(
        model const& m, hpx::id_type const& where)
    {
        {
            std::lock_guard<hpx::mutex> l(mtx);

            // Nobody creates models any more (see fail): this one is an older
            // one, whose call was overtaken
            if (!failure.empty())
                return;
            current.m = m;
            current.where = where;
            ++current.generation;
        }
        changed.notify_all();
    }

    void detail::current_model::fail(std::string const& why)
    {
        {
            std::lock_guard<hpx::mutex> l(mtx);
            current.m = model();
            ++current.generation;
            failure = why.empty() ? "the hub has no model" : why;
        }
        changed.notify_all();
    }

    detail::current_conversations::current_conversations()
    {
        current.replaced = replacing.get_future().share();
    }

    detail::current_conversations::current_conversations(
        hpx::id_type const& store, std::uint64_t const generation)
      : current_conversations()
    {
        if (!store)
            return;
        current.store = conversation_store(store);
        current.generation = generation;

        // The store may have been lost already. Then what is read or written
        // fails as with one that is lost later, until the hub gets the next
        // one (see replace).
        try
        {
            current.owner = current.store.claim().get();
        }
        catch (hpx::exception const& e)
        {
            std::fprintf(stderr,
                "the hub can't use its conversation store yet: %s\n", e.what());
        }
    }

    detail::current_conversations::in_use detail::current_conversations::get()
        const
    {
        std::lock_guard<hpx::mutex> l(mtx);
        return current;
    }

    void detail::current_conversations::replace(
        hpx::id_type const& store, std::uint64_t const generation)
    {
        if (generation <= get().generation)
            return;
        conversation_store next(store);
        std::uint64_t const owner = next.claim().get();
        std::lock_guard<hpx::mutex> l(mtx);
        if (generation <= current.generation)
            return;
        hpx::promise<void> replaced = std::exchange(replacing, {});
        current = {
            std::move(next), owner, generation, replacing.get_future().share()};
        replaced.set_value();
    }

    server::hub::state::state(
        agents::model const& m, hub_options const& options)
      : model(m, options.model_locality)
      , options(options)
      , conversations(
            options.conversations.store, options.conversations.generation)
      , storage(hpx::new_<hpx::components::component_storage>(hpx::named_target(
            hpx::find_root_locality(), hpx::find_root_locality())))
      , places(static_cast<std::ptrdiff_t>(options.agents))
      , last_number(options.numbered)
    {
    }

    server::hub::hub() = default;

    server::hub::hub(agents::model const& m, hub_options const& options)
      : state_(m, options)
    {
    }

    // The threads of the questions use the hub: wait until they have ended,
    // as finish() does. What runs in the background isn't waited for.
    server::hub::~hub()
    {
        close_and_wait();
    }

    void server::hub::close_and_wait()
    {
        std::unique_lock<hpx::mutex> l(state_.mtx);
        state_.finished = true;
        state_.all_answered.wait(l, [&]() { return state_.open == 0; });
    }

    void server::hub::replace_model(agents::model m, hpx::id_type where)
    {
        state_.model.replace(m, where);
    }

    void server::hub::fail_model(std::string const& why)
    {
        state_.model.fail(why);
    }

    void server::hub::replace_conversation_store(
        hpx::id_type store, std::uint64_t const generation)
    {
        state_.conversations.replace(store, generation);

        // The store may come from a checkpoint that still has questions
        // answered since. Nobody waits for the calls: the store may be lost
        // again, and one that stays there isn't asked again.
        std::vector<std::uint64_t> answered;
        {
            std::lock_guard<hpx::mutex> l(state_.mtx);
            std::ranges::set_difference(state_.used_numbers,
                state_.open_numbers, std::back_inserter(answered));
        }
        auto const to = state_.conversations.get();
        for (std::uint64_t const number : answered) [[maybe_unused]]
            auto const erased = to.store.erase(number, to.owner);
    }

    outcome server::hub::answer(std::string const& question,
        agent_kind const& kind, std::uint64_t const number,
        hpx::id_type const& self)
    {
        hub_options const& options = state_.options;
        detail::current_model& models = state_.model;

        outcome o;
        conversation& c = o.history;    // the latest state of the agent
        c.kind = kind;
        c.question = question;
        c.number = number;

        // A lost hub worked on this question: go on from its last step.
        // The store forgets the question once its outcome stands.
        kept_conversation stored(state_.conversations, number, options);
        if (conversation last = stored.read(); last.number != 0 &&
            last.number == number && last.question == question)
        {
            c = std::move(last);
            o.continued = c.steps.size();

            // The lost hub may have let the tool run
            if (c.has_announced())
            {
                end_announced(c, maybe_run);
                stored.write(c);
            }
        }
        auto const forget_at_end =
            hpx::experimental::scope_exit([&stored]() { stored.erase(); });

        if (c.kind.name.empty() && !decide_kind(o, models, options))
            return o;

        // Waits until there is room for one more agent. Only this thread
        // is suspended. Not for a coordinator: if all places were taken by
        // coordinators, the agents they wait for would never start.
        bool const counts = !get_definition(c.kind).coordinates;
        if (counts)
            state_.places.acquire();
        auto const release = hpx::experimental::scope_exit([&]() {
            if (counts)
                state_.places.release();
        });

        // The name under which locality 0 keeps the agent (see create).
        // Removing it at the end releases the agent, wherever it is: on a
        // locality or in the storage.
        std::string const name = agent_name(self, number);
        auto const release_agent =
            hpx::experimental::scope_exit([&]() { forget_name(name); });

        // without an agent (p.a is empty) at the start, and after one was
        // lost
        placed_agent p;
        // the model that p asks
        detail::model_in_use used;

        // How often the next step has failed although nobody was lost: the
        // agent's tool or the model hangs, or the model fails. A step that
        // fails because a locality is lost doesn't count.
        std::size_t failures = 0;
        constexpr std::size_t max_failures = 3;

        // A coordinator waits for the answers to its questions
        auto const asks_others = [&] {
            std::lock_guard<hpx::mutex> l(state_.mtx);
            return std::ranges::any_of(state_.keyed, [&](auto const& e) {
                return e.first.first == number && !e.second.is_ready();
            });
        };

        // The limit is for real models, which can go round in circles.
        while (!c.is_done() && c.steps.size() < options.max_steps)
        {
            // Not below, where every error means a new agent: if there will
            // be no model any more, the question ends with that error
            if (!p.a)
                used = models.get();

            // the agent's locality if the agent is lost, empty if there was
            // no agent
            hpx::id_type where;
            bool in_step = false;
            bool runs_announced = false;
            requester who;    // the agent, once it is known
            try
            {
                // Creating can fail: the chosen locality may have ended just
                // now, before supervision has noticed it.
                if (!p.a)
                    p = create(c, used.m, self, name, options);

                // A locality that is about to leave waits until its
                // agents have gone. They move to another locality, with
                // all their state (next_place leaves out a locality that
                // leaves). The old place is given up only once the agent
                // has arrived, so the locality doesn't leave while the
                // agent is still there. If the move fails, a new agent
                // continues from the last step elsewhere, as for one
                // that is lost (see below).
                if (options.started && options.started.leaving(p.place.target))
                {
                    p = move(p, options);
                    ++o.cleared;
                }

                in_step = true;
                runs_announced = c.has_announced();
                who = to_requester(p.a.get_id());
                c = do_step(p, used.m, runs_announced, asks_others, options);
                in_step = false;
                runs_announced = false;
                if (!c.has_announced())
                {
                    failures = 0;
                    stored.write(c);
                }
                else if (!stored.save(c))
                {
                    // Another hub couldn't know that the tool may have run.
                    // This agent would run it with its next step.
                    end_announced(c,
                        "the tool wasn't run, as the call couldn't be saved");
                    o.reasons.emplace_back(
                        "the call of a tool that must not run twice couldn't "
                        "be saved");
                    ++o.restored;
                    p = {};
                    continue;
                }
                if (!c.is_done() &&
                    !exercise(p, o, state_.storage, options, state_.shared))
                {
                    // Stands in for a locality that has ended. Only the hub
                    // gives up the agent, it isn't really gone, so there is
                    // nothing to wait for.
                    o.reasons.emplace_back(
                        "the agent is lost: HPX(network_error)");
                    ++o.restored;
                    p = {};
                }
                continue;
            }
            catch (hpx::exception const& e)
            {
                // A question of the agent that the hub has refused, which
                // its tool hasn't reported: it would be refused again.
                if (is_refused_question(e))
                    throw;

                // The agent can't be reached any more. A new one continues
                // after the last step that the hub knows of. At most one
                // step is done twice, which does no harm: all tools give
                // the same result again, but for those that must not run
                // twice (see below).
                o.reasons.push_back(hpx::get_error_what(e));
                if (p.a)
                {
                    ++o.restored;
                    // Next to the hub, its locality isn't lost: this code
                    // still runs there
                    if (p.place.target != hpx::find_here())
                        where = p.place.target;
                }
            }

            p = {};

            // Nobody waits for the agent's request any more. The hub doesn't
            // wait for the call either: the model may be lost, and it can't
            // concern the request of the next agent.
            if (in_step)
                cancel_request(used.m, who);

            // Such a tool doesn't run again by itself. If the call was only
            // announced, it hasn't run, and the next agent makes it.
            if (runs_announced)
            {
                end_announced(c, maybe_run);
                stored.write(c);
            }

            // Only after an error. Not in the catch block, as this waits (see
            // ask_model).
            //
            // The locality of the agent may have ended just now. Until
            // supervision suspects it, it stays among those agents are placed
            // on (see started_localities::alive), and the next agent could go
            // there again. So wait until it is suspected, or until it is clear
            // that it still answers. Not for an agent that wasn't on a started
            // locality, or that lived next to the hub.
            //
            // Or the model's locality may be the one that is lost (see
            // kept_model): then the next agent asks the next model, once
            // locality 0 has created it.
            bool const agent_lost = where && options.started &&
                options.started.wait_for_fate(where, wait_until::suspected) !=
                    locality_fate::answers;
            if (agent_lost || models.wait_to_ask_again(used, options.started) ||
                !in_step)
                continue;

            if (++failures == max_failures)
            {
                o.failure =
                    hpx::util::format("the same step has failed {} times: {}",
                        failures, o.reasons.back());
                --o.restored;    // no new agent continues
                break;
            }
        }

        // The outcome stands: the model forgets the conversation
        end_conversation(models, c, number, options.step_timeout);
        return o;
    }

    hpx::future<outcome> server::hub::ask(std::string question, agent_kind kind,
        question_key key, std::uint64_t const given)
    {
        // A kind that a client gives may be wrong. Only an empty one is
        // decided later, by the model.
        if (!kind.name.empty())
        {
            try
            {
                get_definition(kind);
            }
            catch (std::runtime_error const& e)
            {
                refuse(e.what());
            }
        }

        std::unique_lock<hpx::mutex> l(state_.mtx);

        // Throws without the lock: the exception is made and thrown without
        // it held
        auto const fail = [&l](hpx::error const code, char const* why) {
            l.unlock();
            HPX_THROW_EXCEPTION(code, "agents::server::hub::ask", "{}", why);
        };
        if (state_.finished)
        {
            fail(hpx::error::invalid_status, "the hub takes no more questions");
        }
        // A numbered conversation is asked once on each hub: the model's
        // caches and the KV store know it by its number
        if (given > state_.options.numbered ||
            (given != 0 && state_.used_numbers.contains(given)))
        {
            fail(hpx::error::bad_parameter,
                "the number of a question is not one of the hub's numbered "
                "ones, or was given before");
        }

        // The same question of the same coordinator: the same answer
        bool const keyed =
            key.owner != 0 && state_.open_numbers.contains(key.owner);
        hpx::promise<outcome> promise;
        hpx::shared_future<outcome> answer;
        std::pair<std::uint64_t, std::string> k;
        if (keyed)
        {
            k = std::make_pair(key.owner, std::move(key.name));
            if (auto const it = state_.keyed.find(k); it != state_.keyed.end())
            {
                answer = it->second;
                l.unlock();
                return unshare(answer);
            }
        }

        // A new question: the hub numbers it unless it has a number, and
        // refuses it, without any change, if it has no number left. A
        // coordinator that asks it reports the refusal to its model, and the
        // hub doesn't do the step again.
        if (given == 0 &&
            state_.last_number == std::numeric_limits<std::uint64_t>::max())
        {
            l.unlock();
            refuse("the hub has no number left");
        }
        if (keyed)
        {
            // Stands for the answer until the thread for it exists, which is
            // created without the lock
            answer = promise.get_future().share();
            state_.keyed.emplace(std::move(k), answer);
        }

        std::uint64_t const number = given != 0 ? given : ++state_.last_number;
        if (given != 0)
            state_.used_numbers.insert(given);
        state_.open_numbers.insert(number);
        ++state_.open;
        l.unlock();

        // Counts the question as answered, whatever happens to it: also if the
        // agent fails, or if no thread can be created for it. The keys of the
        // questions it has asked are forgotten then.
        // The last the thread of the question does with the hub: finish()
        // and the destructor wait for it.
        auto answered = [number](state* s) {
            std::lock_guard<hpx::mutex> l(s->mtx);
            s->open_numbers.erase(number);
            std::erase_if(s->keyed,
                [&](auto const& e) { return e.first.first == number; });
            if (--s->open == 0)
                s->all_answered.notify_all();
        };
        std::unique_ptr<state, decltype(answered)> open(&state_, answered);

        // For the agents, so that coordinators can ask this hub. Unmanaged:
        // agents don't keep it alive, and it outlives them (see finish()).
        hpx::future<outcome> f = hpx::async(hpx::annotated_function(
            [this, open = std::move(open), question = std::move(question),
                kind = std::move(kind), number,
                self = this->get_unmanaged_id()]() mutable {
                // The future owns this function as long as somebody holds
                // it. So take this out of it: the question counts as
                // answered once the answer is there.
                auto const answered_at_end = std::move(open);
                return this->answer(question, kind, number, self);
            },
            "answer question"));
        if (!keyed)
            return f;

        f.then(hpx::launch::sync,
            [promise = std::move(promise)](hpx::future<outcome>&& r) mutable {
                try
                {
                    promise.set_value(r.get());
                }
                catch (...)
                {
                    promise.set_exception(std::current_exception());
                }
            });
        return unshare(answer);
    }

    void server::hub::finish()
    {
        close_and_wait();

        // The agents are done, so localities that leave have no agents left and
        // can go. No agent adds anything here any more.
        state_.shared.wait_background();
    }

    hub create_hub(
        model const& m, hub_options const& options, hpx::id_type const& where)
    {
        return hpx::new_<hub>(
            hpx::named_target(where, hpx::find_root_locality()), m, options);
    }

    struct kept_model::shared
    {
        model_maker make;
        started_localities started;

        hpx::mutex mtx;
        hpx::condition_variable changed;
        detail::model_in_use current;    // its m is empty while it is lost
        std::string failure;    // why there is no next model; empty: there is
                                // a model, or the next one follows
        hub served;
        std::size_t created = 0;

        hpx::promise<void> stop;
        hpx::shared_future<void> stopped = stop.get_future().share();

        hpx::id_type where()
        {
            std::lock_guard<hpx::mutex> l(mtx);
            return current.where;
        }
    };

    namespace {

        // Creates a model on a newly started locality, which gets no agents
        detail::model_in_use start_model(
            model_maker const& make, started_localities const& started)
        {
            hpx::id_type const where =
                started.start(locality_use::model).target;
            return {make(where), where, 0};
        }

        // Tells the hub about its model with the given call. The hub's
        // locality may be lost as well: a new hub gets the model when it is
        // created.
        template <typename Call>
        void tell(hub const& h, Call&& call)
        {
            if (!h)
                return;
            try
            {
                call(h).get();
            }
            catch (std::exception const& e)
            {
                std::fprintf(stderr, "kept model: the hub doesn't get it: %s\n",
                    e.what());
            }
        }

        // Gives the hub the model; an empty one: the next one follows
        void give(hub const& h, detail::model_in_use const& used)
        {
            tell(h, [&](hub const& to) {
                return to.replace_model(used.m, used.where);
            });
        }

        // Starts the next model, and waits until it is created. Tries again if
        // its locality is lost while the model is being created there, but not
        // for good: creating it may be what ends the locality, for want of
        // memory. If the program stops meanwhile, this still waits, so that
        // the model can be stopped afterwards, but doesn't try again.
        detail::model_in_use start_next_model(kept_model::shared& s)
        {
            constexpr int max_tries = 3;
            for (int tries = 1;; ++tries)
            {
                detail::model_in_use next = start_model(s.make, s.started);
                hpx::shared_future<hpx::id_type> const created = next.m.share();

                // the call to a lost locality may never complete
                hpx::shared_future<hpx::id_type> const gone =
                    s.started.when_gone(next.where);
                hpx::when_any(created, gone).wait();
                if (created.is_ready() && !created.has_exception())
                    return next;

                if (!gone.is_ready() &&
                    s.started.wait_for_fate(next.where, wait_until::settled) !=
                        locality_fate::gone)
                {
                    created.get();    // throws: the model's own error, unless
                                      // it is there after all
                    return next;
                }
                if (tries == max_tries || s.stopped.is_ready())
                {
                    HPX_THROW_EXCEPTION(hpx::error::network_error,
                        "agents::start_next_model",
                        "its locality was lost before it was created, tried {} "
                        "times",
                        tries);
                }
            }
        }

        // Creates the next model once the model's locality is gone (see
        // watch_started_locality), and returns its locality. If that fails,
        // tells everybody who waits for the model, and throws: there is
        // nothing to watch any more.
        hpx::id_type replace_model(kept_model::shared& s)
        {
            hpx::chrono::high_resolution_timer const timer;
            hub served;
            {
                std::lock_guard<hpx::mutex> l(s.mtx);
                s.current.m = model();
                served = s.served;
            }
            give(served, {});

            detail::model_in_use next;
            std::exception_ptr failed;
            try
            {
                next = start_next_model(s);
            }
            catch (std::exception const& e)
            {
                failed = std::current_exception();
                std::fprintf(stderr,
                    "kept model: the next model can't be created: %s\n",
                    e.what());
            }

            // Not in the catch block, as this waits (see ask_model)
            if (failed)
            {
                // Without the reason, which may name machines: whoever asked
                // may be a client of the MCP server
                std::string const why =
                    "the model was lost, and there is no next one";
                {
                    std::lock_guard<hpx::mutex> l(s.mtx);
                    s.failure = why;
                    served = s.served;
                }
                s.changed.notify_all();
                tell(served, [&](hub const& h) { return h.fail_model(why); });
                std::rethrow_exception(failed);
            }
            {
                std::lock_guard<hpx::mutex> l(s.mtx);
                next.generation = s.current.generation + 1;
                s.current = next;
                ++s.created;
                served = s.served;
            }
            s.changed.notify_all();
            give(served, next);
            std::printf("kept model: its locality was lost, the next "
                        "model is there after %.3f s\n",
                timer.elapsed());
            return next.where;
        }
    }    // namespace

    kept_model::kept_model(model_maker make, started_localities const& started)
      : shared_(std::make_shared<shared>())
    {
        if (!started)
        {
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::kept_model::kept_model",
                "the model's locality is started, this needs started "
                "localities");
        }
        shared_->make = std::move(make);
        shared_->started = started;
        shared_->current = start_model(shared_->make, started);
        shared_->created = 1;
        watching_ = hpx::async(hpx::annotated_function(
            [s = shared_]() {
                watch_started_locality(s->started, s->where(), s->stopped,
                    [&s]() { return replace_model(*s); });
            },
            "watch model locality"));
    }

    kept_model::~kept_model()
    {
        shared_->stop.set_value();
        try
        {
            watching_.get();
        }
        catch (std::exception const& e)
        {
            std::fprintf(stderr,
                "kept model: watching its locality failed: %s\n", e.what());
        }

        // Nobody replaces the model any more. It is empty if the last one was
        // lost and there is no next one.
        if (shared_->current.m)
            stop_model(shared_->current.m);
    }

    detail::model_in_use kept_model::get() const
    {
        std::unique_lock<hpx::mutex> l(shared_->mtx);
        shared_->changed.wait(l,
            [&]() { return shared_->current.m || !shared_->failure.empty(); });
        throw_if_failed(l, shared_->failure);
        return shared_->current;
    }

    bool kept_model::wait_if_lost(detail::model_in_use const& used) const
    {
        if (shared_->started.wait_for_fate(used.where, wait_until::settled) !=
            locality_fate::gone)
            return false;

        std::unique_lock<hpx::mutex> l(shared_->mtx);
        shared_->changed.wait(l, [&]() {
            return shared_->current.generation != used.generation ||
                !shared_->failure.empty();
        });
        return true;
    }

    void kept_model::serve(hub const& h, std::uint64_t const generation)
    {
        detail::model_in_use current;
        std::string failure;

        // Holds the previous hub afterwards: this may be its last reference,
        // which mustn't be released while the mutex is locked
        hub served = h;
        {
            std::lock_guard<hpx::mutex> l(shared_->mtx);
            std::swap(shared_->served, served);
            // A model that came after the one the hub got, or that none
            // comes. While that isn't known yet, this hub is told later.
            failure = shared_->failure;
            if (failure.empty() &&
                (!shared_->current.m ||
                    shared_->current.generation == generation))
                return;
            current = shared_->current;
        }
        if (failure.empty())
            give(h, current);
        else
            tell(h, [&](hub const& to) { return to.fail_model(failure); });
    }

    bool kept_model::kill() const
    {
        return shared_->started.kill(shared_->where());
    }

    std::size_t kept_model::get_requests() const
    {
        model m;
        {
            std::lock_guard<hpx::mutex> l(shared_->mtx);
            m = shared_->current.m;
        }
        return count_requests(m);
    }

    std::size_t kept_model::created() const
    {
        std::lock_guard<hpx::mutex> l(shared_->mtx);
        return shared_->created;
    }

    namespace {

        // Something the tests do once, as soon as so many answers are there.
        // 0: never.
        struct once_after
        {
            std::size_t after = 0;
            bool done = false;

            // Calls act once answered has reached after, until act returns
            // true (it may not have happened yet)
            template <typename Act>
            void operator()(std::size_t const answered, Act&& act)
            {
                if (!done && after != 0 && answered >= after)
                    done = act();
            }
        };

        // The model of a hub, with its locality if it has one of its own
        // (kept), and the hub with that model on the given locality, which
        // the kept model serves
        struct served_hub
        {
            detail::model_in_use used;
            hub h;
        };

        served_hub create_served_hub(model const& m, hub_options const& options,
            hpx::id_type const& where)
        {
            return {{m, hpx::invalid_id, 0}, create_hub(m, options, where)};
        }

        // Waits until the hub is there. If the model's locality is lost
        // meanwhile, the hub can't be created, and is created with the next
        // model.
        served_hub create_served_hub(
            kept_model& kept, hub_options options, hpx::id_type const& where)
        {
            for (;;)
            {
                detail::model_in_use used = kept.get();
                options.model_locality = used.where;
                hub h = create_hub(used.m, options, where);
                hpx::shared_future<hpx::id_type> const created = h.share();
                created.wait();
                if (!created.has_exception())
                {
                    kept.serve(h, used.generation);
                    return {std::move(used), std::move(h)};
                }
                if (!kept.wait_if_lost(used))
                    created.get();    // throws
            }
        }

        // Ends a kept model's service of its hub. Returns the requests to the
        // current model.
        std::size_t finish_serving(kept_model& kept)
        {
            kept.serve(hub(), 0);
            return kept.get_requests();
        }

        // Stops a hub's own model. Returns the requests to it.
        std::size_t finish_model(model const& m)
        {
            std::size_t const requests = count_requests(m);
            stop_model(m);
            return requests;
        }

        // Ends the hub once it has answered all questions: an error of a
        // locality, for instance one that doesn't start, ends the program.
        // Also ends a kept model's service of this hub, or stops the hub's
        // own model. Returns the requests to the model.
        std::size_t finish_hub(served_hub const& s, kept_model* const kept)
        {
            s.h.finish().get();
            return kept != nullptr ? finish_serving(*kept) :
                                     finish_model(s.used.m);
        }

        // Asks the hub the questions with the given indexes; numbered: each
        // with its index plus 1 as its number (see hub_options::numbered)
        std::vector<hpx::shared_future<outcome>> ask_all(hub const& h,
            std::vector<std::string> const& questions,
            std::vector<std::size_t> const& indexes, agent_kind const& kind,
            bool const numbered)
        {
            std::vector<hpx::shared_future<outcome>> answers;
            answers.reserve(indexes.size());
            std::ranges::transform(
                indexes, std::back_inserter(answers), [&](std::size_t const i) {
                    return h.ask(questions[i], kind, {}, numbered ? i + 1 : 0)
                        .share();
                });
            return answers;
        }

        // 0 to n - 1
        std::vector<std::size_t> all_indexes(std::size_t const n)
        {
            std::vector<std::size_t> indexes(n);
            std::iota(indexes.begin(), indexes.end(), std::size_t(0));
            return indexes;
        }

        // The outcomes of answers that are all ready
        std::vector<outcome> collect(
            std::vector<hpx::shared_future<outcome>> const& answers)
        {
            std::vector<outcome> outcomes;
            outcomes.reserve(answers.size());
            std::ranges::transform(answers, std::back_inserter(outcomes),
                [](hpx::shared_future<outcome> const& answer) {
                    return answer.get();
                });
            return outcomes;
        }

        // Calls on_ready with the index of each answer in the order the
        // answers come, not in the order of the questions: they are answered
        // at the same time, and the kills of the tests count them as they
        // come
        template <typename OnReady>
        void for_each_when_ready(
            std::vector<hpx::shared_future<outcome>> const& answers,
            OnReady&& on_ready)
        {
            std::vector<std::size_t> pending = all_indexes(answers.size());
            while (!pending.empty())
            {
                std::vector<hpx::shared_future<outcome>> open;
                open.reserve(pending.size());
                std::ranges::transform(pending, std::back_inserter(open),
                    [&](std::size_t const j) { return answers[j]; });
                // when_any doesn't throw for an answer that failed, as
                // wait_any does: those are handled by on_ready
                hpx::when_any(open).wait();

                auto const done = std::ranges::stable_partition(
                    pending, [&](std::size_t const j) {
                        return !answers[j].is_ready();
                    });
                std::ranges::for_each(done, on_ready);
                pending.erase(done.begin(), done.end());
            }
        }
    }    // namespace

    answered_questions answer_questions(
        std::vector<std::string> const& questions, agent_kind const& kind,
        model const& m, hub_options const& options)
    {
        served_hub const s = create_served_hub(m, options, hpx::find_here());
        auto answers =
            ask_all(s.h, questions, all_indexes(questions.size()), kind, false);

        // The hub takes no question once it finishes, so wait for the answers
        // before. Don't look for errors yet: the options have to exist until
        // the hub has finished.
        hpx::wait_all_nothrow(answers);

        answered_questions result;
        result.requests = finish_hub(s, nullptr);
        result.outcomes = collect(answers);
        return result;
    }

    answered_questions answer_questions(
        std::vector<std::string> const& questions, agent_kind const& kind,
        kept_model& kept, hub_options const& options,
        std::size_t const kill_model_after,
        kill_after_answers const& kill_state)
    {
        served_hub const s = create_served_hub(kept, options, hpx::find_here());
        auto answers =
            ask_all(s.h, questions, all_indexes(questions.size()), kind, false);

        // Kills the localities of the model and the state once so many
        // answers are there
        once_after kill_model{kill_model_after};
        once_after kill_store{kill_state.answers};
        std::size_t answered = 0;
        for_each_when_ready(answers, [&](std::size_t) {
            ++answered;
            kill_model(answered, [&] { return kept.kill(); });
            kill_store(answered, kill_state.kill);
        });

        answered_questions result;
        result.requests = finish_hub(s, &kept);
        result.outcomes = collect(answers);
        return result;
    }

    std::size_t serve_questions(model const& m, hub_options const& options,
        std::function<void(hub const&)> const& serve)
    {
        served_hub const s = create_served_hub(m, options, hpx::find_here());
        serve(s.h);
        return finish_hub(s, nullptr);
    }

    std::size_t serve_questions(kept_model& kept, hub_options const& options,
        std::function<void(hub const&)> const& serve)
    {
        served_hub const s = create_served_hub(kept, options, hpx::find_here());
        serve(s.h);
        return finish_hub(s, &kept);
    }

    std::size_t serve_questions_apart(model_maker const& make_model,
        hub_options const& options,
        std::function<void(hub_provider&)> const& serve,
        kept_model* const kept)
    {
        if (!options.started)
        {
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::serve_questions_apart",
                "the hub's locality is started, this needs started localities");
        }

        struct hub_manager : std::enable_shared_from_this<hub_manager>
        {
            model_maker const& make_model;
            hub_options const& options;
            kept_model* const kept;
            hub_provider provider;
            hpx::mutex mtx;
            bool stopping = false;
            bool replacing = false;
            std::size_t total_requests = 0;
            std::optional<served_hub> active_hub;
            hpx::id_type active_where = hpx::invalid_id;

            hub_manager(model_maker const& make_model,
                hub_options const& options, kept_model* const kept)
              : make_model(make_model)
              , options(options)
              , kept(kept)
            {
            }

            void start_hub()
            {
                try
                {
                    hpx::id_type const where =
                        options.started.start(locality_use::hub).target;
                    served_hub s = kept != nullptr ?
                        create_served_hub(*kept, options, where) :
                        create_served_hub(make_model(where), options, where);

                    std::optional<served_hub> previous;
                    {
                        std::lock_guard<hpx::mutex> lock(mtx);
                        if (stopping)
                        {
                            previous = std::move(s);
                        }
                        else
                        {
                            previous = std::move(active_hub);
                            active_hub = std::move(s);
                            active_where = where;
                            replacing = false;
                        }
                    }

                    if (previous)
                    {
                        try
                        {
                            std::size_t const n = finish_hub(*previous, kept);
                            std::lock_guard<hpx::mutex> lock(mtx);
                            total_requests += n;
                        }
                        catch (hpx::exception const&)
                        {
                            // The previous hub's locality was lost.
                        }
                    }

                    hub new_hub;
                    {
                        std::lock_guard<hpx::mutex> lock(mtx);
                        if (stopping)
                            return;
                        new_hub = active_hub->h;
                    }
                    provider.publish(std::move(new_hub));

                    std::weak_ptr<hub_manager> weak = shared_from_this();
                    hpx::supervision::register_observer(where,
                        [weak, where](hpx::supervision::
                                lifecycle_event_notification const& n) -> bool {
                            if (!hpx::supervision::is_terminal(n.event))
                                return true;
                            auto self = weak.lock();
                            if (!self)
                                return false;
                            {
                                std::lock_guard<hpx::mutex> lock(self->mtx);
                                if (self->stopping || self->replacing ||
                                    self->active_where != where)
                                    return false;
                                self->replacing = true;
                            }
                            // this print ensures that supervision module detected
                            std::fprintf(stderr,
                                "hub locality lost, replacing...\n");
                            hpx::post([self]() {
                                try
                                {
                                    self->start_hub();
                                }
                                catch (std::exception const& e)
                                {
                                    std::fprintf(stderr,
                                        "hub replacement failed: %s\n",
                                        e.what());
                                }
                            });
                            return false;
                        });
                }
                catch (...)
                {
                    {
                        std::lock_guard<hpx::mutex> lock(mtx);
                        replacing = false;
                    }
                    provider.shutdown();
                    throw;
                }
            }

            std::size_t stop()
            {
                provider.shutdown();
                std::optional<served_hub> to_finish;
                {
                    std::lock_guard<hpx::mutex> lock(mtx);
                    stopping = true;
                    to_finish = std::move(active_hub);
                }
                if (to_finish)
                {
                    std::size_t const n = finish_hub(*to_finish, kept);
                    std::lock_guard<hpx::mutex> lock(mtx);
                    total_requests += n;
                }
                std::lock_guard<hpx::mutex> lock(mtx);
                return total_requests;
            }
        };

        auto manager = std::make_shared<hub_manager>(make_model, options, kept);
        manager->start_hub();
        serve(manager->provider);
        return manager->stop();
    }

    std::size_t count_agent_names()
    {
        return hpx::agas::find_symbols(hpx::launch::sync, "/0/accretix/hub-*")
            .size();
    }

    answered_questions answer_questions_apart(
        std::vector<std::string> const& questions, agent_kind const& kind,
        model_maker const& make_model, hub_options const& options,
        std::size_t const kill_after, kept_model* const kept,
        std::size_t const kill_model_after,
        kill_after_answers const& kill_state, state_locality* const state)
    {
        if (!options.started)
        {
            HPX_THROW_EXCEPTION(hpx::error::bad_parameter,
                "agents::answer_questions_apart",
                "the hub's locality is started, this needs started localities");
        }

        answered_questions result;
        result.hubs = 0;
        std::vector<std::optional<outcome>> outcomes(questions.size());
        std::size_t answered = 0;
        once_after kill_hub{kill_after};
        once_after kill_model{kill_model_after};
        once_after kill_store{kill_state.answers};

        // A question has the same number on every hub, see hub_options
        hub_options numbered = options;
        numbered.numbered = questions.size();

        // How often in a row the hub's locality was lost before the hub was
        // there. Not for good: creating it may be what ends the locality.
        constexpr int max_tries = 3;
        int tries = 0;

        // One round for each hub: until all questions have an answer
        while (answered != questions.size())
        {
            hpx::id_type const where =
                options.started.start(locality_use::hub).target;
            ++result.hubs;
            // the conversation store, in which a new hub finds the questions
            // of a lost one
            state_locality::in_use stores;
            if (state != nullptr)
            {
                stores = state->get();
                numbered.conversations = {
                    stores.conversations, stores.generation};
            }
            // the kept model outlives a lost hub
            served_hub s;
            std::exception_ptr not_created;
            try
            {
                s = kept != nullptr ?
                    create_served_hub(*kept, numbered, where) :
                    create_served_hub(make_model(where), numbered, where);
                s.h.get_id();
            }
            catch (hpx::exception const&)
            {
                not_created = std::current_exception();
            }
            if (not_created)
            {
                // Not in the catch block, as this waits
                if (++tries == max_tries ||
                    options.started.wait_for_fate(
                        where, wait_until::suspected) == locality_fate::answers)
                    std::rethrow_exception(not_created);
                continue;
            }
            tries = 0;
            if (state != nullptr)
                state->serve(s.h, stores.generation);

            // The questions without an answer, and their futures
            std::vector<std::size_t> asked;
            std::ranges::copy_if(all_indexes(questions.size()),
                std::back_inserter(asked),
                [&](std::size_t const i) { return !outcomes[i]; });
            auto answers = ask_all(s.h, questions, asked, kind, true);

            // If the hub's locality is lost, HPX completes the calls to the
            // hub with an error, as for any component that can migrate. The
            // other answers are kept.
            std::exception_ptr error;
            for_each_when_ready(answers, [&](std::size_t const j) {
                if (answers[j].has_exception())
                {
                    if (!error)
                        error = answers[j].get_exception_ptr();
                    return;
                }

                outcomes[asked[j]] = answers[j].get();
                ++answered;
                kill_hub(answered, [&] { return options.started.kill(where); });
                if (kept != nullptr)
                    kill_model(answered, [&] { return kept->kill(); });
                kill_store(answered, kill_state.kill);
            });

            // All questions have an answer. The hub's locality can still be
            // lost before the hub has finished: that costs no answer, and
            // needs no new hub.
            if (!error)
            {
                try
                {
                    s.h.finish().get();
                    if (kept == nullptr)
                        result.requests += finish_model(s.used.m);
                    break;
                }
                catch (hpx::exception const& e)
                {
                    std::fprintf(stderr,
                        "the hub couldn't finish, all questions have an "
                        "answer: %s\n",
                        e.what());
                    error = std::current_exception();
                }
            }

            // An error that doesn't come from the loss of the hub's locality
            // belongs to the one who asked, for instance a wrong kind. The
            // next hub doesn't have to wait until the lost one is gone. The
            // end of the program does: HPX would try to reach the locality.
            wait_until const until = answered == questions.size() ?
                wait_until::settled :
                wait_until::suspected;
            if (options.started.wait_for_fate(where, until) ==
                locality_fate::answers)
            {
                // The hub still works: end it as usual, with its model and
                // what runs in the background. HPX would wait for them.
                try
                {
                    finish_hub(s, kept);
                }
                catch (std::exception const& e)
                {
                    std::fprintf(
                        stderr, "the hub couldn't finish: %s\n", e.what());
                }
                std::rethrow_exception(error);
            }

            // The new hub, if one is needed, starts the work of the lost one
            // over, so its agents aren't needed any more
            result.released += release_agents(s.h.get_id());
        }

        // There is no next hub that a new model or store would go to
        if (kept != nullptr)
            result.requests += finish_serving(*kept);
        if (state != nullptr)
            state->serve(hub(), 0);

        result.outcomes.reserve(outcomes.size());
        std::ranges::transform(outcomes, std::back_inserter(result.outcomes),
            [](std::optional<outcome>& o) { return *std::move(o); });
        return result;
    }
}    // namespace agents
