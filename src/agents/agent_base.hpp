//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// What all agents have in common, whatever they do: their state can be saved,
// so that they can be created again, and they can be stopped. Whoever watches
// over agents needs to know only this class, not the kinds of agents.
//
// This is the common part of agents that ask the model (see agent.hpp), and of
// those that offer a service to others.

#pragma once

#include <hpx/hpx.hpp>

#include "agents/buffer.hpp"
#include "agents/conversation.hpp"

#include <utility>
#include <vector>

namespace agents {

    // The state of an agent of any kind, for instance for a file. A later
    // program may read it, so it has the version of the agent: only an agent
    // of the same kind and version can be created from it.
    struct saved_state
    {
        agent_kind kind;

        // in a form that only this kind knows; a buffer, since the output
        // archive grows it while writing, and a received state is copied
        // into it right after it is resized
        buffer<char> data;
    };

    // Turns the state of an agent into bytes, and back. The state must not
    // refer to components: they are gone when it is read by a later program.
    template <typename State>
    saved_state to_saved_state(agent_kind kind, State const& state)
    {
        saved_state s{std::move(kind), {}};
        hpx::serialization::output_archive archive(s.data);
        archive << state;
        return s;
    }

    template <typename State>
    State from_saved_state(saved_state const& s)
    {
        State state;
        hpx::serialization::input_archive archive(s.data, s.data.size());
        archive >> state;
        return state;
    }

    namespace server {

        // Actions can't be virtual. So the actions are here, once for all
        // kinds, and call functions that each kind implements.
        //
        // All agents can migrate. Migrating, parking and creating need the type
        // of the component where they are called, so they aren't here.
        class agent_base
          : public hpx::components::abstract_base_migration_support<
                hpx::components::abstract_component_base<agent_base>>
        {
        public:
            agent_base() = default;
            virtual ~agent_base() = default;

            // An agent that moves is serialized, and created from that on the
            // other locality. This class has no state of its own.
            agent_base(agent_base&&) noexcept {}
            agent_base& operator=(agent_base&&) noexcept
            {
                return *this;
            }

            template <typename Archive>
            void serialize(Archive&, unsigned)
            {
            }

            // All that is needed to create the agent again if it is lost. It
            // can be called at any time, also while the agent works: it gives
            // the state after the last thing that the agent has finished.
            saved_state save() const
            {
                return do_save();
            }

            // Ends the work of the agent here, and gives back what it holds on
            // its locality. Waits for what the agent is doing at the moment.
            // To be called before the agent is moved or deleted, or before its
            // locality ends. The state stays, and can be saved or moved; an
            // agent that has moved works again.
            void stop()
            {
                do_stop();
            }

            HPX_DEFINE_COMPONENT_ACTION(agent_base, save)
            HPX_DEFINE_COMPONENT_ACTION(agent_base, stop)

        private:
            virtual saved_state do_save() const = 0;
            virtual void do_stop() = 0;
        };
    }    // namespace server

    // The client: refers to an agent of any kind, wherever it is
    class agent_base
      : public hpx::components::client_base<agent_base, server::agent_base>
    {
        using base_type =
            hpx::components::client_base<agent_base, server::agent_base>;

    public:
        agent_base() = default;
        agent_base(hpx::future<hpx::id_type>&& id)
          : base_type(std::move(id))
        {
        }
        explicit agent_base(hpx::id_type const& id)
          : base_type(id)
        {
        }

        hpx::future<saved_state> save() const
        {
            return hpx::async<server::agent_base::save_action>(this->get_id());
        }
        hpx::future<void> stop() const
        {
            return hpx::async<server::agent_base::stop_action>(this->get_id());
        }
    };
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::agent_base::save_action, agents_agent_base_save_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::agent_base::stop_action, agents_agent_base_stop_action)
