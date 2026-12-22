//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// An agent works on one question. In each step it thinks (asks the model what to
// do), acts (runs the tool), and remembers the result.
//
// It is a component that can migrate, as the localities on the card come and
// go. It doesn't work on its own: the hub asks it for each step.

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/supervision_dispatch.hpp>

#include "agents/agent_base.hpp"
#include "agents/conversation.hpp"
#include "agents/services.hpp"
#include "model/model.hpp"

#include <cstdint>
#include <utility>

namespace agents {

    namespace server {

        // An agent that asks the model what to do. Its definition (see
        // definition.hpp) makes it an agent for one kind of questions.
        //
        // With migration support, HPX waits until no action of the agent runs
        // before it moves the agent. So it only moves between two steps.
        // agent_base only declares what HPX needs for that, as virtual
        // functions. abstract_migration_support implements them for this
        // class, and derives from agent_base.
        class agent
          : public hpx::components::abstract_migration_support<
                hpx::components::component_base<agent>, agent_base>
        {
            using base_type = hpx::components::abstract_migration_support<
                hpx::components::component_base<agent>, agent_base>;

        public:
            // HPX has these twice: in agent_base for its actions, and in the
            // implementation for those of this class. It doesn't choose, so
            // this does, for do_step. Can go once abstract_migration_support
            // has these lines itself.
            using implementation = hpx::components::migration_support<
                hpx::components::component_base<agent>>;
            using implementation::decorate_action;
            using implementation::was_object_migrated;

            agent() = default;

            // \param c  can contain steps already: the agent continues from
            //           there, for instance in place of one that was lost
            // \param m  the model to ask
            // \param hub  the hub that coordinators ask (see services). Empty:
            //             a coordinator has no agents to ask
            agent(conversation c, hpx::id_type const& m,
                hpx::id_type const& hub = hpx::invalid_id)
              : conversation_(std::move(c))
              , model_(m)
              , hub_(hub)
            {
            }

            // One step: think, act, remember. Does nothing if the question is
            // answered. Returns a copy of the whole state, so that the caller
            // can continue from there if this agent is lost. A second step
            // waits for the first one. Throws if the agent was stopped.
            conversation do_step();

            HPX_DEFINE_COMPONENT_ACTION(agent, do_step)

            // HPX needs the rest for the migration: it serializes the agent,
            // moves the state into a new one on the other locality, and
            // deletes this one. The locks and the Tensix core don't go along,
            // see services_, and the new one isn't stopped.
            agent(agent&& rhs) noexcept
              : base_type(std::move(rhs))
              , conversation_(std::move(rhs.conversation_))
              , model_(std::move(rhs.model_))
              , hub_(std::move(rhs.hub_))
            {
            }
            agent& operator=(agent&&) = delete;

            template <typename Archive>
            void serialize(Archive& ar, unsigned)
            {
                // clang-format off
                ar & conversation_ & model_ & hub_;
                // clang-format on
            }

            // the address as this class, not as the base class
            hpx::naming::address get_current_address() const override
            {
                return hpx::naming::address(
                    hpx::naming::get_gid_from_locality_id(
                        hpx::get_locality_id()),
                    hpx::components::get_component_type<agent>(),
                    const_cast<agent*>(this));
            }

        private:
            // The conversation, which has the kind and the version of the
            // agent as well. The model isn't saved: a later program has
            // another one.
            saved_state do_save() const override;

            // gives back the Tensix core, once no step uses it any more
            void do_stop() override;

            // Held during a whole step, also while the agent waits for the
            // model: hpx::mutex suspends those who wait for it. Guards
            // services_ and stopped_.
            hpx::mutex step_mtx_;
            bool stopped_ = false;

            // Guards the conversation, as the agent can be saved while a step
            // runs. Held only for a moment, to copy or to change it. Only the
            // step changes it, so the step reads it without this lock.
            mutable hpx::spinlock mtx_;
            conversation conversation_;
            hpx::id_type model_;
            hpx::id_type hub_;

            // What the tools use. It runs their kernels on a Tensix core of this
            // locality that the agent has to itself. Not serialized: when the
            // agent moves or is parked, HPX destroys it here, which gives the
            // core back to the pool of this locality. On the new locality the
            // first call takes a core there.
            services services_;
        };
    }    // namespace server
}    // namespace agents

// do_step can be called through supervision as well (see agent::do_step). The
// client below uses the fenced action, so this has to come before it.
HPX_REGISTER_ACTION_AND_FENCED_DECLARATION(
    agents::server::agent::do_step_action, agents_agent_do_step_action)

namespace agents {

    // The client: refers to an agent wherever it is, also after it has moved
    class agent : public hpx::components::client_base<agent, server::agent>
    {
        using base_type = hpx::components::client_base<agent, server::agent>;

    public:
        agent() = default;
        agent(hpx::future<hpx::id_type>&& id)
          : base_type(std::move(id))
        {
        }
        explicit agent(hpx::id_type const& id)
          : base_type(id)
        {
        }

        hpx::future<conversation> do_step() const
        {
            return hpx::async<server::agent::do_step_action>(this->get_id());
        }

        // The same, through supervision, for an agent that lives on a
        // locality that was joined with the given epoch. HPX sends the step
        // there (hpx::colocated), and it runs only as long as that locality is
        // still the incarnation that was joined, and supervision has found
        // nothing wrong with it. Otherwise the future gets
        // hpx::error::target_fenced, and the step doesn't run.
        //
        // If the agent's locality is lost, the future gets another error once
        // HPX notices it, or may not become ready at all: wait for it with a
        // timeout (see do_step in hub.cpp).
        hpx::future<conversation> do_step(std::uint64_t const epoch) const
        {
            return hpx::supervision::dispatch_work<
                server::agent::do_step_action>(this->get_id(), epoch);
        }
    };

    // Creates an agent here again, from its saved state. It continues after the
    // last step that was saved, and asks the given model. The agent gets
    // ready with an exception if this program has none of this kind and version.
    agent restore_agent(saved_state const& s, hpx::id_type const& model,
        hpx::id_type const& hub = hpx::invalid_id);
}    // namespace agents
