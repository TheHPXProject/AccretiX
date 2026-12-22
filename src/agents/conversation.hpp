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

    // What kind of agent it is, and the version of that kind: the name and the
    // version of its definition (see definition.hpp). An agent keeps both for
    // its whole life. They are sent and saved with it, so that it is never
    // continued by a program that knows this kind in another version.
    struct agent_kind
    {
        std::string name;
        std::uint32_t version = 0;    // the first version is 1
    };

    // A call of a tool, as a model asks for it. Nothing is checked here, as a
    // real model can ask for anything. See run_tool in definition.hpp.
    struct tool_call
    {
        std::string name;    // see definition.hpp

        // The numbers and the texts, each in the order of the parameters of
        // the tool that take them
        std::vector<double> arguments;
        std::vector<std::string> texts = {};
    };

    // Where the kernel of a tool ran (see tools.hpp): the tools run_simulation
    // and answer have none, and neither has a call that isn't valid
    enum class kernel_side : std::uint8_t
    {
        none,
        cpus,      // the CPUs of the locality
        tensix,    // a Tensix core of the locality
    };

    // One step of an agent: what it did, and what came out. The model sees the
    // call and the result (or the error) when it chooses the next step.
    //
    // Where its kernel ran is a part of the step, so that the hub can count
    // the calls on each side from the conversations it has. They survive the
    // agent's moves, and a lost agent's steps are continued from there.
    struct step
    {
        tool_call call;
        double result = 0;
        std::string error;             // empty if the call was valid
        std::uint32_t locality = 0;    // where the agent was
        kernel_side kernel = kernel_side::none;
        std::uint8_t why = 0;    // agents::tensix::reason, if kernel isn't none
                                 // and AccretiX is built with Tensix cores
    };

    // The whole state of an agent: what kind it is, its question, and what it
    // has done so far.
    //
    // This is all that is needed to continue the work, on any locality and by a
    // new agent if the old one is lost. Data that can be calculated again, like
    // the results of simulations, isn't a part of it. This keeps it small.
    struct conversation
    {
        agent_kind kind;
        std::string question;
        std::vector<step> steps;

        // The hub numbers the questions it takes, from 1, in the order it gets
        // them. 0: not asked through a hub. A coordinator gives it with the
        // questions it asks itself (see question_key in hub.hpp).
        std::uint64_t number = 0;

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
