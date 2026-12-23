//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The model decides which kind of agent a question is for, before there is an
// agent. This is a conversation like that of an agent, with a definition of its
// own: it has a tool for each kind, and the first valid call is the decision.
// So the model component needs nothing new for it, and an agent's model only
// ever sees the tools of its own kind.

#pragma once

#include "agents/conversation.hpp"
#include "agents/definition.hpp"

#include <hpx/functional/function.hpp>

#include <string>

namespace agents {

    // Has a tool ask_<name>_agent without parameters for each of
    // all_definitions(), with the description of that kind. It isn't one of
    // them, as it answers no questions.
    definition const& router_definition();

    // The name of the routing's definition, which no kind of agents may have.
    // Without router_definition(), whose tools come from all_definitions():
    // the discovery of the kinds checks it while it fills those.
    inline constexpr char const router_name[] = "router";

    // Asks the model until it makes a valid decision, but only a few times. It
    // sees the errors of the calls before.
    //
    // \param ask  asks the model for the next call
    conversation route(std::string const& question,
        hpx::function<tool_call(conversation const&)> const& ask);

    // The kind of agent that the model has decided for, or nullptr if there was
    // no valid decision
    definition const* get_decision(conversation const& routing);
}    // namespace agents
