//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// What makes one kind of agent different from another: its instructions, and
// the tools it has. All agents that ask the model are the same component (see
// agent.hpp), and each has one of these definitions. So a new kind of agent is
// a new definition, and needs no new component.
//
// Definitions are compiled into the program, so they are the same on all
// localities. Only their names and versions are sent or saved, never the
// functions.

#pragma once

#include "agents/conversation.hpp"
#include "agents/services.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace agents {

    // A parameter of a tool, as the model sees it. The type is one of JSON
    // schema: "number", "integer" or "string".
    struct parameter
    {
        char const* name;
        char const* type;
        char const* description;

        // whether it takes a text, otherwise it takes a number
        bool is_text() const;
    };

    // A tool: what the model reads about it, and the function that runs it.
    // The names, descriptions and types are what MCP (the Model Context
    // Protocol) needs to describe a tool, too.
    struct tool
    {
        char const* name;
        char const* description;

        // in the order of tool_call::arguments and tool_call::texts
        std::vector<parameter> parameters;

        // What the result is called when the model gets it, and to how many
        // decimals it is rounded then (negative: not at all). The agent keeps
        // the exact value.
        char const* result_name;
        int decimals;

        // Runs the tool: sets the result or the error of the step, whose call
        // has the right number of arguments, all of them finite, and of texts,
        // none of them empty. The conversation has the steps before this one.
        //
        // A wrong call must not throw: the model sees the error, and can try
        // again.
        void (*run)(conversation const& c, step& s, services& available);
    };

    // A kind of agent
    struct definition
    {
        // Identifies the definition, also in saved conversations
        char const* name;

        // From 1. Increased with every change that an agent with an older
        // conversation can't go on with, for instance if a tool gets other
        // parameters or its result another meaning. Every agent carries it
        // (agent_kind), and is only continued with the same version.
        std::uint32_t version;

        // What the agent can do. For others: whoever chooses an agent for a
        // question reads this. The agent's own model doesn't. It should say
        // how to recognize such a question by more than one word: with "a
        // heated rod" alone, a model gave questions about a bar to the plate.
        char const* description;

        // Tells the agent's own model what to do
        char const* instructions;

        std::vector<tool> tools;

        // Whether its tools ask other agents. Such an agent mostly waits for
        // them, so the hub doesn't count it among those that work at the same
        // time: it would take the places of the agents it waits for.
        bool coordinates = false;

        // The name and the version, for the conversations of new agents
        agent_kind kind() const;

        // The tool with this name, or nullptr
        tool const* find_tool(std::string_view name) const;
    };

    // The tool that ends an agent. All agents need it, as conversation::is_done
    // looks for it.
    tool answer_tool();

    // The agent for the heated rod, see rod.cpp
    definition const& rod_definition();

    // The agent for the heated plate, see plate.cpp
    definition const& plate_definition();

    // The agent for questions that need several of the others, which it asks, see
    // coordinator.cpp
    definition const& coordinator_definition();

    // All kinds of agents that answer questions, and the one with this name, or
    // nullptr
    std::vector<definition const*> const& all_definitions();
    definition const* find_definition(std::string_view name);

    // The definition of an agent, or that of the routing (router.hpp). Throws
    // std::runtime_error if this program has none with this name, or has it in
    // another version. The hub doesn't catch that (it isn't an hpx::exception),
    // as a new agent on another locality wouldn't help: it ends the program with
    // this message.
    definition const& get_definition(agent_kind const& kind);

    // Runs the tool that the model has asked for, and returns the step with its
    // result.
    //
    // A wrong call doesn't throw, as it isn't an error of the program. It gives
    // a step with an error text. The model sees that and can try again.
    //
    // \param d          the definition of the agent, which has the tool
    // \param c          the conversation so far
    // \param available  what the tool can use
    step run_tool(definition const& d, conversation const& c, tool_call call,
        services& available);
}    // namespace agents
