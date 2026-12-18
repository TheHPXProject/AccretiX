//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/include/component_storage.hpp>

#include "agents/hub.hpp"

#include "agents/agent.hpp"
#include "agents/conversation.hpp"
#include "model/model.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    namespace {

        // Where the next agent lives: on the other localities in turn. Without
        // any, all agents stay here.
        //
        // This asks each time, as localities can join and leave while the
        // application runs. If the hub has started localities, only those
        // that are still there are used. The host itself is only used if it
        // is alone: it must not fail, so it shouldn't do more than managing
        // the agents.
        hpx::id_type next_place(hub_options const& options)
        {
            static std::atomic<std::size_t> next{0};

            auto const places =
                options.started != nullptr && options.started->started() != 0 ?
                options.started->alive() :
                hpx::find_remote_localities();
            if (places.empty())
                return hpx::find_here();
            return places[next++ % places.size()];
        }

        // An agent, and the locality it lives on. The hub chooses the place
        // itself, so it knows it without asking AGAS.
        struct placed_agent
        {
            agent a;
            hpx::id_type where;

            // counts the agent on a started locality, which leaves only once
            // no agent is there any more (see localities::occupy)
            std::shared_ptr<void> occupancy;
        };

        // An agent that is placed on a locality
        placed_agent placed(
            agent a, hpx::id_type const& where, hub_options const& options)
        {
            std::shared_ptr<void> occupancy;
            if (options.started != nullptr)
                occupancy = options.started->occupy(where);
            return {std::move(a), where, std::move(occupancy)};
        }

        // Whether a locality was started by the hub, and can be killed or
        // leave while the agents run.
        bool is_started(hub_options const& options, hpx::id_type const& where)
        {
            return options.started != nullptr && where != hpx::find_here();
        }

        // Creates an agent with the given state directly on a locality. Its
        // name is managed there and ends with that locality: calls to it go
        // straight there, and fail when it is gone instead of waiting.
        placed_agent create_on(conversation const& c, model const& m,
            hpx::id_type const& where, hub_options const& options)
        {
            return placed(agent(hpx::new_<server::agent>(where, c, m.get_id())),
                where, options);
        }

        // Moves an agent to another locality.
        //
        // Between localities that stay, HPX migrates it, and its name stays
        // the same. Migration involves up to four localities (the one that
        // asks, the home of the name, the old and the new place), and doesn't
        // recover if one of them is lost in between. So to or from a started
        // locality, the agent is created anew from its state, and the old one
        // is deleted when the last reference to it goes away. Its name changes
        // then, which is fine: only the hub knows it.
        //
        // \param c  the state of the agent, as its last step returned it. It
        //           is the same as the agent's own, as only the hub calls an
        //           agent, and only one step at a time: when the hub moves it,
        //           nothing of the agent runs or waits.
        placed_agent move(placed_agent const& p, conversation const& c,
            model const& m, hub_options const& options)
        {
            hpx::id_type const where = next_place(options);
            if (is_started(options, p.where) || is_started(options, where))
                return create_on(c, m, where, options);

            return placed(agent(hpx::components::migrate<server::agent>(
                              p.a.get_id(), where)),
                where, options);
        }

        // Creates an agent that starts with the given state.
        //
        // On a started locality it is created there. Otherwise it is created
        // here and moves away at once: the locality that creates a component
        // manages its name for good, and messages to components that can
        // migrate go through there. If an agent that migrates were created on
        // another locality, its name would be lost when that locality ends.
        placed_agent create(
            conversation const& c, model const& m, hub_options const& options)
        {
            hpx::id_type const where = next_place(options);
            if (is_started(options, where))
                return create_on(c, m, where, options);

            placed_agent const here =
                create_on(c, m, hpx::find_here(), options);
            if (where == hpx::find_here())
                return here;
            return placed(agent(hpx::components::migrate<server::agent>(
                              here.a.get_id(), where)),
                where, options);
        }

        // Parks an agent: HPX serializes it and keeps the bytes in the storage.
        // The agent itself is gone then, and needs no thread and no locality.
        // This is for agents that wait for a long time, and to clear a locality
        // before it leaves.
        //
        // Only an agent whose name is managed here can be parked, so that the
        // name outlives every other locality. One on a started locality is
        // first created anew here (see move).
        //
        // The returned id is the only thing that is left of the agent, and is
        // needed to get it back.
        hpx::id_type park(placed_agent const& p, conversation const& c,
            model const& m, hub_options const& options,
            hpx::components::component_storage const& storage)
        {
            hpx::id_type const id = is_started(options, p.where) ?
                create_on(c, m, hpx::find_here(), options).a.get_id() :
                p.a.get_id();
            hpx::components::migrate_to_storage<server::agent>(
                id, storage.get_id())
                .get();
            return id;
        }

        // Creates a parked agent again, on any locality. It has the same id as
        // before, so everybody who knows the agent can go on using it, unless
        // it goes to a started locality: then it comes back here, and is
        // created anew there (see move).
        placed_agent unpark(hpx::id_type const& id, conversation const& c,
            model const& m, hub_options const& options)
        {
            hpx::id_type const where = next_place(options);
            if (!is_started(options, where))
            {
                return placed(
                    agent(hpx::components::migrate_from_storage<server::agent>(
                        id, where)),
                    where, options);
            }

            // The agent here is deleted when this function returns.
            hpx::components::migrate_from_storage<server::agent>(
                id, hpx::find_here())
                .get();
            return create_on(c, m, where, options);
        }

        // One step of the agent. If its locality is gone before the step has
        // ended, this throws: the step's answer would never come, as HPX
        // doesn't cancel calls to a component that can migrate (see
        // hpx::force_disconnect).
        conversation do_step(placed_agent const& p, hub_options const& options)
        {
            hpx::future<conversation> step = p.a.do_step();

            hpx::shared_future<hpx::id_type> gone;
            if (options.started != nullptr)
                gone = options.started->when_gone(p.where);
            if (!gone.valid())    // not a started locality
                return step.get();

            // whichever comes first
            auto result = hpx::when_any(std::move(step), gone).get();
            if (result.index == 1)
            {
                HPX_THROW_EXCEPTION(hpx::error::network_error,
                    "answer_question", "the locality of the agent is gone");
            }
            return hpx::get<0>(result.futures).get();
        }

        // What all agents share while they run
        struct shared_state
        {
            // the steps of all agents so far, for kill_every and leave_every
            std::atomic<std::size_t> steps{0};

            // Work that goes on next to the agents: localities that leave,
            // and new ones that take the place of those that are gone. The
            // hub waits for it before it ends.
            hpx::mutex mtx;
            std::vector<hpx::future<void>> background;

            void run_in_background(hpx::future<void> f)
            {
                std::lock_guard<hpx::mutex> l(mtx);
                background.push_back(std::move(f));
            }
        };

        // Starts a new locality once the given one is gone, if the options
        // ask for it
        hpx::future<void> replace_when_gone(
            hpx::future<void> gone, hub_options const& options)
        {
            if (!options.replace_gone)
                return gone;
            return gone.then([started = options.started](auto&& f) {
                f.get();
                started->start();
            });
        }

        // Kills one of the started localities that are still there, for
        // tests. Its agents have to go on elsewhere.
        void kill_one(hub_options const& options, shared_state& shared)
        {
            if (options.started == nullptr)
                return;
            // A killed locality counts as alive until supervision notices
            // that it is gone. Kill each one only once.
            for (hpx::id_type const& l : options.started->alive())
            {
                if (!options.started->kill(l))
                    continue;

                shared.run_in_background(replace_when_gone(
                    options.started->when_gone(l).then(
                        hpx::launch::sync, [](auto&& f) { f.get(); }),
                    options));
                return;
            }
        }

        // Lets one of the started localities that are still there leave on
        // purpose. Its agents move away before it leaves, see answer_question.
        // That takes a while, so it doesn't wait for it.
        void leave_one(hub_options const& options, shared_state& shared)
        {
            if (options.started == nullptr)
                return;
            auto const alive = options.started->alive();
            if (alive.empty())
                return;

            shared.run_in_background(replace_when_gone(
                options.started->leave(alive.front()), options));
        }

        // The life of an agent, from the question to the answer. One HPX thread
        // runs this for each agent, and is suspended most of the time.
        outcome answer_question(std::string const& question, model const& m,
            hpx::components::component_storage const& storage,
            hub_options const& options, shared_state& shared)
        {
            outcome o;
            conversation& c = o.history;    // the latest state of the agent
            c.question = question;

            // empty while there is no agent: at the start, and after one was
            // lost
            std::optional<placed_agent> p;

            // whether the hub gave up the agent itself, for tests
            bool lost_on_purpose = false;

            // The limit is for real models, which can go round in circles.
            while (!c.is_done() && c.steps.size() != options.max_steps)
            {
                try
                {
                    // Creating can fail as well: the agent moves at once, and
                    // its new locality may have ended just now, before
                    // supervision has noticed it.
                    if (!p)
                        p = create(c, m, options);

                    // A locality that is about to leave waits until its
                    // agents have gone. They are parked here, with all their
                    // state, and come back on another locality.
                    if (options.started != nullptr &&
                        options.started->leaving(p->where))
                    {
                        hpx::id_type const id =
                            park(*p, c, m, options, storage);
                        p.reset();    // gives up its place there
                        p = unpark(id, c, m, options);
                        ++o.cleared;
                    }

                    c = do_step(*p, options);
                    if (c.is_done())
                        break;

                    // The rest of this block only happens if it is asked for.
                    std::size_t const all = ++shared.steps;
                    if (options.kill_every != 0 &&
                        all % options.kill_every == 0)
                    {
                        kill_one(options, shared);
                    }
                    if (options.leave_every != 0 &&
                        all % options.leave_every == 0)
                    {
                        leave_one(options, shared);
                    }

                    std::size_t const n = c.steps.size();
                    if (options.lose_every != 0 && n % options.lose_every == 0)
                    {
                        // Stands in for a locality that has ended. Only the
                        // hub gives up the agent, it isn't really gone.
                        lost_on_purpose = true;
                        HPX_THROW_EXCEPTION(hpx::error::network_error,
                            "answer_question", "the agent is lost");
                    }
                    if (options.move_every != 0 && n % options.move_every == 0)
                    {
                        p = move(*p, c, m, options);
                        ++o.moved;
                    }
                    if (options.park_every != 0 && n % options.park_every == 0)
                    {
                        // A real hub would wait here until there is something
                        // to do for the agent, or a locality to live on.
                        hpx::id_type const id =
                            park(*p, c, m, options, storage);
                        p = unpark(id, c, m, options);
                        ++o.parked;
                    }
                }
                catch (hpx::exception const& e)
                {
                    // The agent can't be reached any more. A new one continues
                    // after the last step that the hub knows of. At most one
                    // step is done twice, which does no harm: all tools give
                    // the same result again.
                    o.reasons.push_back(hpx::get_error_what(e));
                    if (p)
                    {
                        ++o.restored;
                        p.reset();
                    }

                    // The locality of the agent may have ended just now, and
                    // stays in the list until supervision notices it. The
                    // next agent may be placed there again, so don't try too
                    // often.
                    if (!std::exchange(lost_on_purpose, false))
                    {
                        hpx::this_thread::sleep_for(
                            std::chrono::milliseconds(100));
                    }
                }
            }
            return o;
        }
    }    // namespace

    std::vector<outcome> answer_questions(
        std::vector<std::string> const& questions, model const& m,
        hub_options const& options)
    {
        std::vector<outcome> outcomes(questions.size());

        // where parked agents are kept
        hpx::components::component_storage const storage(hpx::find_here());

        shared_state shared;

        // limits how many agents exist at the same time
        hpx::counting_semaphore_var<> places(
            static_cast<std::ptrdiff_t>(options.agents));

        std::vector<hpx::future<void>> done;
        done.reserve(questions.size());
        for (std::size_t i = 0; i != questions.size(); ++i)
        {
            // waits until there is room for one more agent
            places.acquire();
            done.push_back(hpx::async([&, i]() {
                auto const release =
                    hpx::experimental::scope_exit([&]() { places.release(); });
                outcomes[i] =
                    answer_question(questions[i], m, storage, options, shared);
            }));
        }

        // Wait for all of them before looking for errors: the others still use
        // the local variables of this function.
        hpx::wait_all(done);
        for (auto& f : done)
            f.get();

        // The agents are done, so localities that leave have no agents left
        // and can go. Errors, for instance a new locality that doesn't start,
        // end the program.
        hpx::wait_all(shared.background);
        for (auto& f : shared.background)
            f.get();
        return outcomes;
    }
}    // namespace agents
