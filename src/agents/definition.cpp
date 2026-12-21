//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "agents/definition.hpp"

#include "agents/router.hpp"

#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace agents {

    agent_kind definition::kind() const
    {
        return {name, version};
    }

    tool const* definition::find_tool(std::string_view const name) const
    {
        for (tool const& t : tools)
        {
            if (name == t.name)
                return &t;
        }
        return nullptr;
    }

    tool answer_tool()
    {
        return {"answer", "Gives the final answer to the question.",
            {{"value", "number", "the answer"}}, "value", -1,
            [](conversation const&, step& s, kernel_runner&) {
                s.result = s.call.arguments[0];
            }};
    }

    // A new definition is added here
    std::vector<definition const*> const& all_definitions()
    {
        static std::vector<definition const*> const all = {
            &rod_definition(), &plate_definition()};
        return all;
    }

    definition const* find_definition(std::string_view const name)
    {
        for (definition const* d : all_definitions())
        {
            if (name == d->name)
                return d;
        }
        return nullptr;
    }

    definition const& get_definition(agent_kind const& kind)
    {
        definition const* d = kind.name == router_definition().name ?
            &router_definition() :
            find_definition(kind.name);
        if (d == nullptr)
        {
            throw std::runtime_error(
                "this program has no agent '" + kind.name + "'");
        }
        if (d->version != kind.version)
        {
            throw std::runtime_error("the agent '" + kind.name +
                "' has version " + std::to_string(kind.version) +
                ", but this program has version " + std::to_string(d->version));
        }
        return *d;
    }

    step run_tool(definition const& d, conversation const& c, tool_call call,
        kernel_runner& kernels)
    {
        step s;
        s.call = std::move(call);

        // not a number or infinite: no tool can use that
        for (double const value : s.call.arguments)
        {
            if (!std::isfinite(value))
            {
                s.error = "an argument is not a number";
                return s;
            }
        }

        tool const* t = d.find_tool(s.call.name);
        if (t == nullptr || t->parameters.size() != s.call.arguments.size())
        {
            s.error = "there is no tool " + s.call.name +
                " with this number of arguments";
            return s;
        }

        t->run(c, s, kernels);
        return s;
    }
}    // namespace agents
