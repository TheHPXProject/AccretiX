//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The model that all agents share. It is a component on one locality, and agents
// ask it from anywhere. As it stays where it is, requests take the direct way,
// other than messages to agents (see hub.cpp).
//
// This model follows a script. It stands in for a language model, so that
// everything else can be tested with the same result each time. A real one has
// to offer the same interface.

#pragma once

#include <hpx/hpx.hpp>

#include "agents/conversation.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace agents {

    // What a model does: look at the conversation, and choose the next call of
    // a tool. The script knows no more than a real model does: the text of the
    // question, and the earlier steps with their results.
    tool_call choose_next_call(conversation const& c);

    class language_model;    // see language_model.hpp

    namespace server {

        // The model that all agents share. It is either the scripted
        // replacement (choose_next_call), or a language model in the HPX
        // engine of llama.cpp, if the program was built with it.
        //
        // It supports migration, so that it can be created with
        // hpx::named_target: its id is managed on locality 0, wherever it
        // lives, and the agents keep it when the model moves (to the card)
        // or is replaced. Moving it isn't implemented yet.
        struct model
          : hpx::components::migration_support<
                hpx::components::component_base<model>>
        {
            model() = default;

            // \param places    the number of requests it works on at the same
            //                  time, the others wait
            // \param think_us  how long it thinks about each one, in
            //                  microseconds
            model(std::size_t places, std::int64_t think_us);

            // A language model instead of the script, if the program was
            // built with llama.cpp (ACCRETIX_WITH_LLAMA)
            //
            // \param path     the model, a GGUF file
            // \param places   the number of requests it decodes together
            // \param threads  the number of llama.cpp's compute threads
            // \param grammar  whether the replies follow the grammar of the
            //                 template
            // \param sessions whether the cache of each conversation is
            //                 kept between its steps
            // \param kept     the conversations whose caches are kept
            //                 beyond the places
            // \param prefix_stats  a file for the measurement of the prefill
            //                 that sessions save; empty: none
            // \param kv_unified whether all conversations share one cache
            //                 instead of one stream for each sequence
            // \param kv_cells the cells of the cache in all; 0: 4096 for
            //                 each sequence
            // \param kv_store the KV store (kv_store.hpp) that gets a part
            //                 of each conversation's cache after each step
            //                 (a model with a store serves one hub, see
            //                 create_hub) and restores the conversations
            //                 this model doesn't know; invalid: none. Needs
            //                 sessions.
            model(std::string const& path, std::size_t places, int threads,
                bool grammar, bool sessions, std::size_t kept,
                std::string const& prefix_stats, bool kv_unified,
                std::size_t kv_cells,
                hpx::id_type const& kv_store = hpx::invalid_id);

            ~model();

            // Chooses the next step for an agent. Waits for a free place first,
            // like a request to a real model. The waiting thread is suspended
            // and uses no core.
            tool_call ask(conversation const& c);

            // The conversation has its outcome, the hub won't ask for it
            // again: the language model's KV store forgets it. Nothing for
            // the script.
            void end(conversation const& c);

            // how many requests it has answered so far
            std::size_t get_requests() const;

            HPX_DEFINE_COMPONENT_ACTION(model, ask)
            HPX_DEFINE_COMPONENT_ACTION(model, end)
            HPX_DEFINE_COMPONENT_ACTION(model, get_requests)

        private:
            hpx::counting_semaphore_var<> places_{1};
            std::shared_ptr<language_model> language_model_;
            std::chrono::microseconds think_time_{0};
            std::atomic<std::size_t> requests_{0};
        };
    }    // namespace server

    // The client: refers to a model on any locality, and can be copied freely
    class model : public hpx::components::client_base<model, server::model>
    {
        using base_type = hpx::components::client_base<model, server::model>;

    public:
        model() = default;
        model(hpx::future<hpx::id_type>&& id)
          : base_type(std::move(id))
        {
        }
        explicit model(hpx::id_type const& id)
          : base_type(id)
        {
        }

        hpx::future<tool_call> ask(conversation const& c) const
        {
            return hpx::async<server::model::ask_action>(this->get_id(), c);
        }
        hpx::future<void> end(conversation const& c) const
        {
            return hpx::async<server::model::end_action>(this->get_id(), c);
        }
        std::size_t get_requests() const
        {
            return hpx::async<server::model::get_requests_action>(
                this->get_id())
                .get();
        }
    };
}    // namespace agents

HPX_REGISTER_ACTION_DECLARATION(
    agents::server::model::ask_action, agents_model_ask_action)
HPX_REGISTER_ACTION_DECLARATION(
    agents::server::model::end_action, agents_model_end_action)
HPX_REGISTER_ACTION_DECLARATION(agents::server::model::get_requests_action,
    agents_model_get_requests_action)
