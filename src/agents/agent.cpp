//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>

#include "agents/agent.hpp"

#include "agents/definition.hpp"

#include <utility>

HPX_REGISTER_COMPONENT(
    hpx::components::component<agents::server::agent>, agents_agent)
HPX_REGISTER_ACTION(
    agents::server::agent::do_step_action, agents_agent_do_step_action)

namespace agents::server {

    conversation agent::do_step()
    {
        if (!conversation_.is_done())
        {
            // What this kind of agent can do. Checks the version, too: the
            // agent may come from another locality.
            definition const& d = get_definition(conversation_.kind);

            // Think. The model can be on another locality, and takes its time.
            // This thread is suspended meanwhile and uses no core, so many
            // agents can wait at the same time.
            tool_call call = agents::model(model_).ask(conversation_).get();

            // Act. The tool runs here, where the agent lives, and its kernel
            // on a Tensix core of this locality if it has one.
            step s = run_tool(d, conversation_, std::move(call), kernels_);

            // Remember, also where it was done.
            s.locality = hpx::get_locality_id();
            conversation_.steps.push_back(std::move(s));
        }
        return conversation_;
    }
}    // namespace agents::server
