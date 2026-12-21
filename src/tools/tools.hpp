//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The tools that a model can call. An agent runs them on the locality it lives
// on, so the work is done where the agent is.

#pragma once

#include "agents/conversation.hpp"
#include "tools/simulation.hpp"

#include <memory>

namespace agents {

    // Runs the kernels of the tools (simulation.hpp), and records in the step
    // where each one ran.
    //
    // Built with Tensix cores (ACCRETIX_HAVE_TENSIX), it runs them through a
    // choosing_executor, on a Tensix core of this locality where the hint
    // chooses one. It takes the core at its first call from the pool of the
    // locality, and keeps it until it is destroyed: an agent holds it in a
    // member that isn't serialized, so the core goes back to the pool when the
    // agent moves. Without a free core it tries again at the next call; a core
    // that failed is given up, and the next call takes another one.
    //
    // Without Tensix cores, the kernels run here.
    class kernel_runner
    {
    public:
        kernel_runner();
        ~kernel_runner();

        // A copy has no core: cores aren't shared between agents
        kernel_runner(kernel_runner const&);
        kernel_runner(kernel_runner&&) noexcept;
        kernel_runner& operator=(kernel_runner const&);
        kernel_runner& operator=(kernel_runner&&) noexcept;

        float run(value_at const& k, step& s);
        found_step run(first_step const& k, step& s);

    private:
        struct executor;    // the choosing_executor, if it has been made
        std::unique_ptr<executor> executor_;
    };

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
    // \param c        the conversation so far, for the simulations the agent
    //                 has run
    // \param kernels  runs the kernels of read_value and find_step
    step run_tool(
        conversation const& c, tool_call call, kernel_runner& kernels);
}    // namespace agents
