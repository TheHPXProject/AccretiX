//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Offers the agents as tools over MCP (the Model Context Protocol) to programs
// on this machine. The MCP server (server.cpp) is such a program: it starts
// AccretiX, and passes on the calls of its own clients.
//
// There is a tool ask_<name>_agent for each kind of agent, and the tool ask,
// for which the model decides the kind. Each takes a question as a text. Its
// result is the answer as a text, and as structured content with the kind of
// the agent, the number of its steps, and how often an agent was lost.

#pragma once

#include "agents/hub.hpp"

#include <string>

namespace agents::mcp {

    // The environment variable with the token that every request has to bring
    // (as a bearer token): the other users of this machine can reach the
    // endpoint, too. It isn't an option of the command line, which they can
    // read.
    inline constexpr char const token_variable[] = "ACCRETIX_MCP_TOKEN";

    // Serves MCP over HTTP on 127.0.0.1, on a port that the system chooses,
    // until the standard input of this program ends. So it ends together with
    // the program that has started it, however that ends. Returns once all
    // calls have their results.
    //
    // Runs on an HPX thread. The network is served by an OS thread outside of
    // HPX's worker threads, the questions are asked on HPX threads.
    //
    // \param h             answers the questions
    // \param address_file  gets the URL, once requests are accepted
    // \param token         what the requests have to bring, not empty
    //
    // Throws std::exception if it can't listen, can't write the file, or if
    // the standard input is neither a pipe nor a terminal.
    void serve(hub_provider& provider, std::string const& address_file,
        std::string const& token);
}    // namespace agents::mcp
