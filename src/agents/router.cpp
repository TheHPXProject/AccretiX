//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "agents/router.hpp"

#include "agents/services.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

namespace agents {

    namespace {

        // how often the model is asked for a question
        constexpr std::size_t max_tries = 3;

        // the names of the tools, in the order of all_definitions()
        std::vector<std::string> const& tool_names()
        {
            static std::vector<std::string> const names = [] {
                auto const& all = all_definitions();
                std::vector<std::string> result;
                std::transform(all.begin(), all.end(),
                    std::back_inserter(result), [](definition const* d) {
                        return "ask_" + std::string(d->name) + "_agent";
                    });
                return result;
            }();
            return names;
        }

        std::vector<tool> make_tools()
        {
            auto const& all = all_definitions();
            std::vector<tool> tools;
            std::transform(all.begin(), all.end(), tool_names().begin(),
                std::back_inserter(tools),
                [](definition const* d, std::string const& name) {
                    // the call is the decision, there is nothing to run
                    return tool{name.c_str(), d->description, {}, "result", -1,
                        [](conversation const&, step&, services&) {}};
                });
            return tools;
        }
    }    // namespace

    definition const& router_definition()
    {
        static definition const router = {router_name, 1,
            "Decides which agent a question is for.",

            "Each question is answered by one of several agents. Don't answer "
            "it yourself. Call the tool of the agent that can answer it.",

            make_tools()};
        return router;
    }

    conversation route(std::string const& question,
        hpx::function<tool_call(conversation const&)> const& ask)
    {
        definition const& router = router_definition();
        conversation c{router.kind(), question, {}};
        services available;    // not used by the tools
        while (get_decision(c) == nullptr && c.steps.size() != max_tries)
            c.steps.push_back(run_tool(router, c, ask(c), available));
        return c;
    }

    definition const* get_decision(conversation const& routing)
    {
        if (routing.steps.empty() || !routing.steps.back().error.empty())
            return nullptr;

        auto const& names = tool_names();
        auto const it = std::find(
            names.begin(), names.end(), routing.steps.back().call.name);
        return it == names.end() ? nullptr :
                                   all_definitions()[it - names.begin()];
    }
}    // namespace agents
