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
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    namespace {

        // Where the next agent lives: on the other localities in turn. Without
        // any, all agents stay here.
        //
        // This asks HPX each time, as localities can join and leave while the
        // application runs. The host itself is only used if it is alone: it
        // must not fail, so it shouldn't do more than managing the agents.
        hpx::id_type next_place()
        {
            static std::atomic<std::size_t> next{0};

            auto const places = hpx::find_remote_localities();
            if (places.empty())
                return hpx::find_here();
            return places[next++ % places.size()];
        }

        // Moves an agent to another locality. Its id stays the same.
        agent move(agent const& a)
        {
            return agent(hpx::components::migrate<server::agent>(
                a.get_id(), next_place()));
        }

        // Creates an agent that starts with the given state.
        //
        // It is created here and moves away at once. The locality that creates
        // a component manages its name for good, and messages to components
        // that can migrate go through there. If an agent were created on the
        // card, its name would be lost when that locality ends.
        agent create(conversation const& c, model const& m)
        {
            return move(agent(
                hpx::new_<server::agent>(hpx::find_here(), c, m.get_id())));
        }

        // Parks an agent: HPX serializes it and keeps the bytes in the storage.
        // The agent itself is gone then, and needs no thread and no locality.
        // This is for agents that wait for a long time, and to clear a locality
        // before it leaves.
        //
        // The returned id is the only thing that is left of the agent, and is
        // needed to get it back.
        hpx::id_type park(
            agent const& a, hpx::components::component_storage const& storage)
        {
            hpx::id_type const id = a.get_id();
            hpx::components::migrate_to_storage<server::agent>(
                id, storage.get_id())
                .get();
            return id;
        }

        // Creates a parked agent again, on any locality. It has the same id as
        // before, so everybody who knows the agent can go on using it.
        agent unpark(hpx::id_type const& id)
        {
            return agent(hpx::components::migrate_from_storage<server::agent>(
                id, next_place()));
        }

        // The life of an agent, from the question to the answer. One HPX thread
        // runs this for each agent, and is suspended most of the time.
        outcome answer_question(std::string const& question, model const& m,
            hpx::components::component_storage const& storage,
            hub_options const& options)
        {
            outcome o;
            conversation& c = o.history;    // the latest state of the agent
            c.question = question;

            agent a = create(c, m);

            // The limit is for real models, which can go round in circles.
            while (!c.is_done() && c.steps.size() != options.max_steps)
            {
                try
                {
                    c = a.do_step().get();
                    if (c.is_done())
                        break;

                    // The rest of this block only happens if it is asked for.
                    std::size_t const n = c.steps.size();
                    if (options.lose_every != 0 && n % options.lose_every == 0)
                    {
                        // Stands in for a locality that has ended. Only the
                        // hub gives up the agent, it isn't really gone.
                        HPX_THROW_EXCEPTION(hpx::error::network_error,
                            "answer_question", "the agent is lost");
                    }
                    if (options.move_every != 0 && n % options.move_every == 0)
                    {
                        a = move(a);
                        ++o.moved;
                    }
                    if (options.park_every != 0 && n % options.park_every == 0)
                    {
                        // A real hub would wait here until there is something
                        // to do for the agent, or a locality to live on.
                        hpx::id_type const id = park(a, storage);
                        a = unpark(id);
                        ++o.parked;
                    }
                }
                catch (hpx::exception const& e)
                {
                    // The agent can't be reached any more. A new one continues
                    // after the last step that the hub knows of. At most one
                    // step is done twice, which does no harm: all tools give
                    // the same result again.
                    a = create(c, m);
                    ++o.restored;
                    o.reasons.push_back(hpx::get_error_what(e));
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
                    answer_question(questions[i], m, storage, options);
            }));
        }

        // Wait for all of them before looking for errors: the others still use
        // the local variables of this function.
        hpx::wait_all(done);
        for (auto& f : done)
            f.get();
        return outcomes;
    }
}    // namespace agents
