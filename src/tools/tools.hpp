//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// What the tools of the agents need to run their kernels. An agent runs its
// tools on the locality it lives on, so the work is done where the agent is.
// The tools themselves are in the definitions of the agents, see
// agents/definition.hpp.

#pragma once

#include "agents/conversation.hpp"
#include "agents/export_definitions.hpp"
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
    class ACCRETIX_EXPORT kernel_runner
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
}    // namespace agents
