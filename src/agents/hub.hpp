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

#include <hpx/hpx.hpp>

#include "agents/conversation.hpp"
#include "agents/localities.hpp"
#include "model/model.hpp"

#include <cstddef>
#include <memory>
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

    // Answers questions as long as it exists. For each one it creates an agent,
    // and looks after it until the answer is there. Questions can come at any
    // time and from several threads, for instance of different clients.
    class hub
    {
    public:
        // options.started has to exist longer than the hub.
        hub(model const& m, hub_options const& options);

        // Waits for all questions, see finish(). Errors are lost here.
        ~hub();

        hub(hub const&) = delete;
        hub& operator=(hub const&) = delete;

        // Takes a question, and returns at once. If options.agents agents are
        // at work already, the question waits until one of them has ended.
        //
        // \param kind  the kind of the agent, for instance if the client has
        //              chosen it. Empty: the model decides
        //
        // The question is answered also if the returned future is dropped.
        // Throws once finish() was called.
        hpx::future<outcome> ask(std::string question, agent_kind kind);

        // The same, with the kind of the options
        hpx::future<outcome> ask(std::string question);

        // Takes no more questions, and waits for those that it has, and for
        // localities that leave or start. Throws the first error of the latter,
        // for instance if a new locality didn't start.
        void finish();

    private:
        struct state;

        // The threads that answer the questions own it as well, so it is still
        // there when the last one of them ends
        std::shared_ptr<state> state_;
    };

    // Lets a hub answer all questions, and waits until it is done. The outcomes
    // have the same order as the questions.
    std::vector<outcome> answer_questions(
        std::vector<std::string> const& questions, model const& m,
        hub_options const& options);
}    // namespace agents
