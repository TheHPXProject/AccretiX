//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>
#include <hpx/modules/synchronization.hpp>

#include "agents/agent_factory.hpp"
#include "agents/definition.hpp"
#include "agents/router.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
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

    namespace {

        // All kinds of agents the runtime has loaded: the plugins whose names
        // have agent_plugin_prefix (agent_factory.hpp).
        struct loaded_kinds
        {
            // The sections are sorted by their names, so the order is the
            // same on all localities that have the same plugins (the router
            // lists them in this order).
            std::vector<definition const*> definitions;

            // by the names of the kinds
            std::map<std::string, std::shared_ptr<agent_factory_base>,
                std::less<>>
                factories;
        };

        loaded_kinds load_kinds()
        {
            loaded_kinds kinds;

            // Without any plugin, the configuration has no section
            // hpx.plugins, and get_section throws instead of returning
            // nullptr.
            hpx::util::section const& config = hpx::get_runtime().get_config();
            if (!config.has_section("hpx.plugins"))
                return kinds;
            hpx::util::section const* plugins =
                config.get_section("hpx.plugins");

            std::string_view const prefix = agent_plugin_prefix;
            for (auto const& [name, section] : plugins->get_sections())
            {
                if (name.compare(0, prefix.size(), prefix) != 0)
                    continue;

                // A disabled plugin has no factory: its kind isn't there. The
                // runtime loaded all plugins when it started; this only looks
                // at those with the prefix.
                hpx::error_code ec(hpx::throwmode::lightweight);
                if (!hpx::get_plugin_factory(name, ec))
                    continue;

                // A plugin with the prefix that isn't a kind of agents is an
                // error of whoever built it: this throws bad_plugin_type.
                auto factory =
                    hpx::get_plugin_factory<agent_factory_base>(name);

                // the program finds a kind's factory by the kind's name
                definition const& d = factory->get_definition();
                if (name.substr(prefix.size()) != d.name)
                {
                    throw std::runtime_error("the plugin '" + name +
                        "' has the agent '" + d.name +
                        "', which needs the plugin name '" +
                        std::string(prefix) + d.name + "'");
                }
                // The router's name is taken: the hub and the model would
                // take such an agent's conversation for the router's.
                if (std::string_view(d.name) == router_name)
                {
                    throw std::runtime_error("the plugin '" + name +
                        "' has the agent '" + d.name +
                        "', a name the routing has (router.hpp)");
                }
                kinds.definitions.push_back(&d);
                kinds.factories.emplace(d.name, std::move(factory));
            }
            return kinds;
        }

        // Once, when it is first needed: the runtime loads the plugins when
        // it starts, and doesn't load others later.
        //
        // Not as the initializer of a static variable: the runtime's lookup of
        // a plugin takes a lock that can suspend this HPX thread, and another
        // HPX thread on the same worker that waited for the initialization of
        // the static would block the worker's OS thread. hpx::call_once
        // suspends the HPX threads that wait instead.
        loaded_kinds const& all_kinds()
        {
            static hpx::once_flag loaded;
            static std::optional<loaded_kinds> kinds;
            hpx::call_once(loaded, [] { kinds = load_kinds(); });
            return *kinds;
        }
    }    // namespace

    std::vector<definition const*> const& all_definitions()
    {
        return all_kinds().definitions;
    }

    agent_factory_base const& get_agent_factory(agent_kind const& kind)
    {
        // checks the name and the version
        get_definition(kind);

        // The router has a definition, but isn't a plugin. No agent is
        // created for it: the hub runs it (see router.hpp).
        auto const& factories = all_kinds().factories;
        auto const it = factories.find(kind.name);
        if (it == factories.end())
        {
            throw std::runtime_error(
                "this program can't create agents '" + kind.name + "'");
        }
        return *it->second;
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
