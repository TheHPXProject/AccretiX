//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The hub runs on the host. It creates an agent for each question, asks it for
// one step after the other, and collects the answers.
//
// After each step it has a copy of the agent's state. So it can continue the
// work with a new agent if one is lost, for instance because its locality has
// ended.

#pragma once

#include "agents/conversation.hpp"
#include "agents/localities.hpp"
#include "model/model.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace agents {

    // The last six are for tests, and show what the design can do.
    struct hub_options
    {
        agent_kind kind;                // of all agents, see definition.hpp;
                                        // empty: the model decides for each
                                        // question, see router.hpp
        std::size_t agents = 16;        // that work at the same time
        std::size_t max_steps = 30;     // of an agent, before it gives up
        std::size_t move_every = 0;     // steps, 0: agents don't move
        std::size_t park_every = 0;     // steps, 0: agents aren't parked
        std::size_t lose_every = 0;     // steps, 0: no agent is lost
        std::size_t kill_every = 0;     // steps of all agents together, 0: no
                                        // started locality is killed
        std::size_t leave_every = 0;    // steps of all agents together, 0: no
                                        // started locality leaves
        bool replace_gone = false;      // start a new locality for each one
                                        // that is gone

        // The localities the hub has started. If there are any, agents live
        // only on those of them that are still there. Without any, on all
        // other localities that HPX knows, for instance those of hpxrun.py.
        localities const* started = nullptr;
    };

    // What has become of a question
    struct outcome
    {
        conversation history;      // all steps, and the answer if there is one
        conversation routing;      // how the model decided for its kind, if it
                                   // was asked. Without a valid decision there
                                   // is no agent
        std::size_t moved = 0;     // how often its agent has moved
        std::size_t parked = 0;    // how often it was in the storage
        std::size_t restored = 0;    // how often a new agent had to continue
        std::size_t cleared = 0;     // how often it left a locality that
                                     // was about to leave

        // why the agents were lost, one for each time. Without this, the hub
        // would hide all errors by continuing with a new agent.
        std::vector<std::string> reasons;
    };

    // Creates an agent for each question, and waits until all have ended. The
    // outcomes have the same order as the questions.
    std::vector<outcome> answer_questions(
        std::vector<std::string> const& questions, model const& m,
        hub_options const& options);
}    // namespace agents
