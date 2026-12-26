//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include <hpx/config.hpp>
#include <hpx/modules/naming_base.hpp>

#include "agents/conversation.hpp"

#include <cstddef>
#include <memory>
#include <string>

namespace agents {

    // A language model that chooses the next call of a tool.
    //
    // It runs in the HPX engine of llama.cpp (tools/hpx-continuous-batch-gate
    // of the branch hpx-engine of TheHPXProject/llama.cpp): one HPX task that
    // decodes the requests of all agents together, so that many agents share
    // one copy of the model. A request returns a future, and the agent that
    // waits for it is suspended without using a core.
    //
    // For each request, the conversation is turned into a chat with the tools,
    // with the chat template of the model. The reply of the model is parsed
    // into a call of a tool. Nothing constrains the reply yet: a call that
    // doesn't fit becomes an error step, which the model sees the next time.
    //
    // With sessions, the engine keeps the cache of each agent's conversation
    // after a step, and the next step of that agent prefills only what is
    // new. That needs a prompt that continues the previous prompt and its
    // reply, see with_generation_prompts in language_model.cpp.
    //
    // With a KV store (kv_store.hpp), the engine sends it a part of each
    // conversation's cache after each step, and the model claims the store
    // when it is created, so that only it writes there from then on. A
    // conversation this model hasn't seen yet, which a model before it had
    // (with a hub created again, or after the model's locality was lost),
    // is imported from the store's parts before its first request here.
    //
    // The interface doesn't show llama.cpp, so that only the file that
    // implements it needs llama.cpp's headers.
    class language_model
    {
    public:
        // \param path     the model, a GGUF file
        // \param places   the number of requests the engine decodes together
        // \param threads  the number of llama.cpp's compute threads
        // \param grammar  whether the replies follow the grammar of the
        //                 template, which allows only valid calls
        // \param sessions whether the cache of each conversation is kept
        //                 between its steps
        // \param kept     the conversations whose caches are kept beyond
        //                 the places: the engine has places + kept sequences,
        //                 of which at most places decode at a time; at most
        //                 llama.cpp's 256 in all, fewer kept ones otherwise
        // \param prefix_stats  a file for a measurement of the prefill that
        //                 sessions save, one line for each request; empty:
        //                 none
        // \param kv_unified whether all conversations share one cache, in
        //                 which each can grow as long as there are free
        //                 cells, instead of a stream of kv_cells / sequences
        //                 cells for each sequence. A request whose prompt
        //                 and reply don't fit next to the others makes the
        //                 engine evict conversations that don't decode,
        //                 least recently used first; with the KV store each
        //                 goes there first and its next request imports it.
        // \param kv_cells the cells of the cache in all; 0: 4096 for each
        //                 sequence, places + kept
        // \param kv_store the KV store, see above; invalid: none. Needs
        //                 sessions.
        language_model(std::string const& path, std::size_t places, int threads,
            bool grammar = false, bool sessions = true, std::size_t kept = 0,
            std::string const& prefix_stats = {}, bool kv_unified = false,
            std::size_t kv_cells = 0,
            hpx::id_type const& kv_store = hpx::invalid_id);

        // stops the engine, and frees the model
        ~language_model();

        language_model(language_model const&) = delete;
        language_model(language_model&&) = delete;
        language_model& operator=(language_model const&) = delete;
        language_model& operator=(language_model&&) = delete;

        // Asks the model for the next call of a tool. A reply that isn't a
        // call gives a call without a name, which run_tool reports as an
        // error.
        tool_call next_call(conversation const& c);

        // The conversation has its outcome: the KV store forgets it, and
        // takes none of its parts that are still on their way (a newer owner
        // keeps it). Throws if the store refuses.
        void end(conversation const& c);

    private:
        struct impl;
        std::unique_ptr<impl> impl_;
        bool use_grammar_;
        bool use_sessions_;
    };
}    // namespace agents
