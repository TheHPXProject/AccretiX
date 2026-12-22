//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "agents/definition.hpp"

#include "agents/router.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace agents {

    bool parameter::is_text() const
    {
        return std::string_view(type) == "string";
    }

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
            [](conversation const&, step& s, services&) {
                s.result = s.call.arguments[0];
            }};
    }

    // A new definition is added here
    std::vector<definition const*> const& all_definitions()
    {
        static std::vector<definition const*> const all = {
            &rod_definition(), &plate_definition(), &coordinator_definition()};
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
        services& available)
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

        // empty is what a model has left out
        if (std::any_of(s.call.texts.begin(), s.call.texts.end(),
                [](std::string const& text) { return text.empty(); }))
        {
            s.error = "a text is missing";
            return s;
        }

        // the right number of texts and of numbers
        auto const fits = [&s](tool const& t) {
            auto const texts =
                static_cast<std::size_t>(std::count_if(t.parameters.begin(),
                    t.parameters.end(), std::mem_fn(&parameter::is_text)));
            return s.call.texts.size() == texts &&
                s.call.arguments.size() == t.parameters.size() - texts;
        };

        tool const* t = d.find_tool(s.call.name);
        if (t == nullptr || !fits(*t))
        {
            s.error = "there is no tool " + s.call.name +
                " with this number of arguments";
            return s;
        }

        t->run(c, s, available);
        return s;
    }
}    // namespace agents
