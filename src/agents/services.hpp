//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// What the tools of an agent can use, besides the conversation. An agent has one
// of these for its whole life on a locality. It isn't sent when the agent moves.

#pragma once

#include "agents/conversation.hpp"
#include "tools/tools.hpp"

#include <hpx/functional/function.hpp>
#include <hpx/future.hpp>

#include <optional>
#include <string>

namespace agents {

    struct services
    {
        // runs the kernels of the simulations
        kernel_runner kernels;

        // Asks an agent of the given kind, and returns its answer, or nothing if
        // it had none. An exception means that the hub can't be reached. Empty
        // if there are no other agents to ask.
        hpx::function<hpx::future<std::optional<double>>(
            std::string const& question, agent_kind const& kind)>
            ask;
    };
}    // namespace agents
