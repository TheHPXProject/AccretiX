//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The tools that a model can call. An agent runs them on the locality it lives
// on, so the work is done where the agent is.

#pragma once

#include "agents/conversation.hpp"

namespace agents {

    // Runs the tool that the model has asked for, and returns the step with its
    // result. The tools are:
    //
    // run_simulation(left, right, initial)   the number of the result, from 0
    // read_value(result, point, step)        a temperature
    // find_step(result, point, temperature)  the first step at which the
    //                                        point reaches the temperature
    // answer(value)                          the value, and ends the agent
    //
    // A wrong call doesn't throw, as it isn't an error of the program. It gives
    // a step with an error text. The model sees that and can try again.
    //
    // \param c  the conversation so far, for the simulations the agent has run
    step run_tool(conversation const& c, tool_call call);
}    // namespace agents
