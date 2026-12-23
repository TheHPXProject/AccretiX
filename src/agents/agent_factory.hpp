//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// Every kind of agent is a plugin of HPX, in a shared library of its own or
// together with other kinds. The runtime loads the plugins it finds at startup
// (the sections [hpx.plugins.<name>] of its configuration), on every locality.
// So the program can be extended with new kinds of agents without building it
// again.
//
// A kind is registered with ACCRETIX_REGISTER_AGENT, once in its library; a
// library calls HPX_REGISTER_PLUGIN_MODULE_DYNAMIC() once, whatever the number
// of kinds in it:
//
//     HPX_REGISTER_PLUGIN_MODULE_DYNAMIC()
//     ACCRETIX_REGISTER_AGENT(agents::rod_definition, rod)
//
// This registers the factory below as the plugin accretix_agent_rod. Its
// section in the configuration also has the name, the version and the
// description of the kind (see agent_config_data), taken from its definition.

#pragma once

#include <hpx/hpx.hpp>
#include <hpx/modules/plugin_factories.hpp>
#include <hpx/preprocessor/cat.hpp>
#include <hpx/preprocessor/expand.hpp>

#include "agents/agent.hpp"
#include "agents/conversation.hpp"
#include "agents/definition.hpp"
#include "agents/export_definitions.hpp"

#include <string>
#include <type_traits>
#include <utility>

namespace agents {

    // The prefix of the plugin names of all kinds of agents. The names of the
    // plugins of HPX are all in one section, hpx.plugins: the prefix keeps
    // those of the agents apart from the others, and lets the program find all
    // kinds (all_definitions()).
    inline constexpr char const agent_plugin_prefix[] = "accretix_agent_";

    // The factory of one kind of agents, as the program sees it. The program
    // and the libraries of the kinds cast the factories to it
    // (hpx::get_plugin_factory), so its type information has to be the same
    // in all of them: it is exported from the library of the agents, and
    // imported by the others.
    struct ACCRETIX_EXPORT agent_factory_base
      : hpx::plugins::plugin_factory_base
    {
        // defined in agent_factory.cpp, so that the type information of this
        // class is emitted there, once
        ~agent_factory_base() override;

        // The kind: its instructions and its tools. The tools are functions in
        // the library of the kind, which stays loaded while the program runs.
        virtual definition const& get_definition() const = 0;

        // Creates an agent of this kind, as hpx::new_ does: where says on which
        // locality, and which locality manages its name (an agent can
        // migrate, so its name is managed by one locality wherever it lives,
        // see hub.cpp). The type of the agent is known only in the library of
        // its kind, which is why this is a virtual function. new_ calls the
        // locality that gets the agent with an action of that type: that
        // locality has loaded the same library.
        //
        // \param where  the locality of the agent, and the one naming it
        // \param c      the conversation the agent starts with, or continues
        // \param model  the model it asks
        // \param hub    the hub that watches over it, if any
        virtual hpx::future<hpx::id_type> create(
            hpx::named_target_distribution_policy const& where, conversation c,
            hpx::id_type const& model, hpx::id_type const& hub) const = 0;
    };

    // The factory of a kind, given by the function that returns its
    // definition. Agent is the component it creates: by default the agent that
    // asks the model (agent.hpp), which all kinds with a definition share. A
    // kind with a component of its own passes it instead. The hub drives every
    // agent with the actions of server::agent (its steps, moves and parking),
    // so such a component derives from server::agent, not only from
    // server::agent_base, is registered as derived from it, and is
    // constructible from the same arguments.
    //
    // The tools of a kind, as all tools, must give the same result and have
    // no other effect when a step is done again: the hub does the last step
    // of an agent once more if its locality is lost before the hub has its
    // result (see hub.cpp).
    template <definition const& (*Definition)(), typename Agent = server::agent>
    struct agent_factory : agent_factory_base
    {
        static_assert(std::is_base_of_v<server::agent, Agent>,
            "the hub drives every agent with the actions of server::agent");

        // the arguments the runtime creates every plugin factory with: the
        // global configuration, the section of this plugin, and whether the
        // section enables it (the runtime doesn't hand out disabled ones)
        agent_factory(
            hpx::util::section const*, hpx::util::section const*, bool)
        {
        }

        definition const& get_definition() const override
        {
            return Definition();
        }

        hpx::future<hpx::id_type> create(
            hpx::named_target_distribution_policy const& where, conversation c,
            hpx::id_type const& model, hpx::id_type const& hub) const override
        {
            return hpx::new_<Agent>(where, std::move(c), model, hub);
        }
    };

    // The factory of a kind of agents the runtime has loaded. Throws
    // std::runtime_error, as get_definition does, if there is none with this
    // name, or it has another version.
    ACCRETIX_EXPORT agent_factory_base const& get_agent_factory(
        agent_kind const& kind);

    namespace detail {

        // The entries of the plugin's section of the configuration that
        // describe its kind, one per line, from the definition: "kind", the
        // name; "version"; "description", in one line.
        ACCRETIX_EXPORT std::string agent_config_data(definition const& d);
    }    // namespace detail
}    // namespace agents

// The section of a kind's plugin describes the kind, so that it can be seen
// with --hpx:dump-config, also without a program that asks for it.
template <agents::definition const& (*Definition)(), typename Agent>
struct hpx::traits::plugin_config_data<agents::agent_factory<Definition, Agent>>
{
    static char const* call()
    {
        static std::string const data =
            agents::detail::agent_config_data(Definition());
        return data.c_str();
    }
};

// Registers a kind of agents, given by the function that returns its
// definition, as the plugin accretix_agent_<name>. The name is the name of the
// definition, so that the program finds the factory of a kind by its name. To
// be used at namespace scope, in a library that has defined HPX_PLUGIN_NAME
// (its name, as HPX's CMake functions do) and calls
// HPX_REGISTER_PLUGIN_MODULE_DYNAMIC() once.
#define ACCRETIX_REGISTER_AGENT(definition_function, name)                     \
    ACCRETIX_REGISTER_AGENT_COMPONENT(                                         \
        definition_function, ::agents::server::agent, name)                    \
    /**/

// The same for a kind with a component of its own
//
// Not tried yet: no kind has a component of its own so far, and nothing shows
// that a component registered in a plugin library is created on the started
// localities. The first such kind needs a test that does.
//
// The plugin name is pasted with ## by ACCRETIX_REGISTER_AGENT_ and by HPX's
// macros, and an argument that is pasted isn't expanded first. The inner
// HPX_PP_EXPAND expands the arguments, the name to one token
// (accretix_agent_<name>), before the outer one invokes the macro with them.
#define ACCRETIX_REGISTER_AGENT_COMPONENT(definition_function, Agent, name)    \
    HPX_PP_EXPAND(ACCRETIX_REGISTER_AGENT_ HPX_PP_EXPAND(                      \
        (definition_function, Agent, HPX_PP_CAT(accretix_agent_, name))))      \
    /**/

// The factory type has a comma, which would split it into two arguments of the
// macros of HPX: it gets a name of its own, as HPX does for parcelports.
//
// The registry writes the section of the plugin, with the entries of
// plugin_config_data for the factory type.
#define ACCRETIX_REGISTER_AGENT_(definition_function, Agent, plugin)           \
    using plugin##_factory_type =                                              \
        ::agents::agent_factory<&definition_function, Agent>;                  \
    HPX_REGISTER_PLUGIN_FACTORY_BASE(plugin##_factory_type, plugin)            \
    HPX_DEF_UNIQUE_PLUGIN_NAME(plugin##_factory_type, plugin)                  \
    template struct ::agents::agent_factory<&definition_function, Agent>;      \
    HPX_REGISTER_PLUGIN_REGISTRY_2(plugin##_factory_type, plugin)              \
    /**/
