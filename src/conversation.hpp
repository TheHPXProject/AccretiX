//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// What agents, models and tools exchange.
//
// All of these types are sent between localities. HPX can serialize them
// without further code, as they are aggregates: no constructors, no base
// classes, no private members. Keep them that way.

#pragma once

#include <hpx/hpx.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace agents {

    // A call of a tool, as a model asks for it. Nothing is checked here, as a
    // real model can ask for anything. See run_tool.
    struct tool_call
    {
        std::string name;                 // see tools.hpp
        std::vector<double> arguments;    // in the order of tools.hpp
    };

    // One step of an agent: what it did, and what came out. The model sees the
    // call and the result (or the error) when it chooses the next step.
    struct step
    {
        tool_call call;
        double result = 0;
        std::string error;             // empty if the call was valid
        std::uint32_t locality = 0;    // where the agent was
    };

    // The whole state of an agent: its question, and what it has done so far.
    //
    // This is all that is needed to continue the work, on any locality and by a
    // new agent if the old one is lost. Data that can be calculated again, like
    // the results of simulations, isn't a part of it. This keeps it small.
    struct conversation
    {
        std::string question;
        std::vector<step> steps;

        // The last step of an agent is a valid call of the tool "answer".
        bool is_done() const
        {
            return !steps.empty() && steps.back().error.empty() &&
                steps.back().call.name == "answer";
        }
        // only if is_done()
        double answer() const
        {
            return steps.back().result;
        }
    };
}    // namespace agents
