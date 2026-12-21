//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The script that takes the place of a language model for the questions that need
// both agents (questions/both.txt)

#pragma once

#include "agents/conversation.hpp"

namespace agents {

    // The next call of a tool of agents/coordinator.cpp. The questions that it
    // gives the other agents are those that their scripts know. A question that
    // it doesn't know itself gets the answer 0.
    tool_call choose_next_coordinator_call(conversation const& c);
}    // namespace agents
