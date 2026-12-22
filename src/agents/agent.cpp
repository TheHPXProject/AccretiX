//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>

#include "agents/agent.hpp"

#include "agents/agent_factory.hpp"
#include "agents/definition.hpp"
#include "agents/hub.hpp"

#include <exception>
#include <mutex>
#include <utility>

// agent_base is abstract, so it has actions, but there is no factory for it
HPX_DEFINE_GET_COMPONENT_TYPE(agents::server::agent_base)
HPX_REGISTER_ACTION(
    agents::server::agent_base::save_action, agents_agent_base_save_action)
HPX_REGISTER_ACTION(
    agents::server::agent_base::stop_action, agents_agent_base_stop_action)

HPX_REGISTER_DERIVED_COMPONENT_FACTORY(
    hpx::components::component<agents::server::agent>, agents_agent,
    "agents_agent_base")
HPX_REGISTER_ACTION_AND_FENCED(
    agents::server::agent::do_step_action, agents_agent_do_step_action)

namespace agents {

    namespace {

        // Asks the hub on behalf of the question with the given number. The
        // key makes sure that each question is asked only once, also if the
        // agent is lost and a new one continues its work.
        auto ask_hub(hpx::id_type const& id, std::uint64_t const owner)
        {
            return [h = hub(id), owner](
                       std::string const& question, agent_kind const& kind) {
                question_key key{owner, kind.name + ": " + question};
                return h.ask(question, kind, std::move(key))
                    .then(hpx::launch::sync,
                        [](hpx::future<outcome>&& f) -> std::optional<double> {
                            conversation const c = f.get().history;
                            if (!c.is_done())
                                return std::nullopt;
                            return c.answer();
                        });
            };
        }
    }    // namespace

    namespace server {

        conversation agent::do_step()
        {
            std::lock_guard<hpx::mutex> step_lock(step_mtx_);
            if (stopped_)
            {
                HPX_THROW_EXCEPTION(hpx::error::invalid_status,
                    "agents::server::agent::do_step", "the agent was stopped");
            }

            if (!conversation_.is_done())
            {
                // What this kind of agent can do. Checks the version, too: the
                // agent may come from another locality.
                definition const& d = get_definition(conversation_.kind);

                // Think. The model can be on another locality, and takes its
                // time. This thread is suspended meanwhile and uses no core, so
                // many agents can wait at the same time.
                tool_call call = agents::model(model_).ask(conversation_).get();

                // Act. The tool runs here, where the agent lives, and its
                // kernel on a Tensix core of this locality if it has one.
                if (d.coordinates && !services_.ask && hub_)
                    services_.ask = ask_hub(hub_, conversation_.number);
                step s = run_tool(d, conversation_, std::move(call), services_);

                // Remember, also where it was done.
                s.locality = hpx::get_locality_id();

                std::lock_guard<hpx::spinlock> l(mtx_);
                conversation_.steps.push_back(std::move(s));
            }
            return conversation_;
        }

        saved_state agent::do_save() const
        {
            conversation c;
            {
                std::lock_guard<hpx::spinlock> l(mtx_);
                c = conversation_;
            }
            return to_saved_state(c.kind, c);
        }

        void agent::do_stop()
        {
            std::lock_guard<hpx::mutex> step_lock(step_mtx_);
            stopped_ = true;
            services_ = services();
        }
    }    // namespace server

    agent restore_agent(saved_state const& s, hpx::id_type const& model,
        hpx::id_type const& hub)
    {
        try
        {
            // before reading the data: another version may have another form
            agent_factory_base const& factory = get_agent_factory(s.kind);

            // here, and named here
            return factory.create(hpx::named_target(hpx::find_here()),
                from_saved_state<conversation>(s), model, hub);
        }
        catch (...)
        {
            return hpx::make_exceptional_future<hpx::id_type>(
                std::current_exception());
        }
    }
}    // namespace agents
