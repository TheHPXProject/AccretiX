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

#include "agents/conversation.hpp"
#include "model/model.hpp"
#include "tools/tools.hpp"

#include <utility>

namespace agents {

    namespace server {

        // With migration_support, HPX waits until no action of the agent runs
        // before it moves the agent. So it only moves between two steps.
        struct agent
          : hpx::components::migration_support<
                hpx::components::component_base<agent>>
        {
            using base_type = hpx::components::migration_support<
                hpx::components::component_base<agent>>;

            agent() = default;

            // \param c  can contain steps already: the agent continues from
            //           there, for instance in place of one that was lost
            // \param m  the model to ask
            agent(conversation c, hpx::id_type const& m)
              : conversation_(std::move(c))
              , model_(m)
            {
            }

            // One step: think, act, remember. Does nothing if the question is
            // answered. Returns a copy of the whole state, so that the caller
            // can continue from there if this agent is lost.
            conversation do_step();

            HPX_DEFINE_COMPONENT_ACTION(agent, do_step)

            // HPX needs the rest for the migration: it serializes the agent,
            // creates a copy on the other locality, and deletes this one. The
            // copy has no Tensix core, see kernels_.
            agent(agent const&) = default;
            agent(agent&&) = default;
            agent& operator=(agent const&) = default;
            agent& operator=(agent&&) = default;

            template <typename Archive>
            void serialize(Archive& ar, unsigned)
            {
                // clang-format off
                ar & conversation_ & model_;
                // clang-format on
            }

        private:
            conversation conversation_;
            hpx::id_type model_;

            // Runs the kernels of the tools, on a Tensix core of this
            // locality that the agent has to itself. Not serialized: when the
            // agent moves or is parked, HPX destroys it here, which gives the
            // core back to the pool of this locality. On the new locality the
            // first call takes a core there.
            kernel_runner kernels_;
        };
    }    // namespace server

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
    };
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::agent::do_step_action, agents_agent_do_step_action)
