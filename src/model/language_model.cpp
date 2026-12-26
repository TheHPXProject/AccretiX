//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>

#include "model/kv_store.hpp"
#include "model/language_model.hpp"
#include "model/session_parts_store.hpp"

#include "agents/definition.hpp"
#include "agents/router.hpp"

// llama.cpp: the model and its chat templates
#include "chat.h"
#include "common.h"
#include "json.h"
#include "llama.h"

// the HPX engine of llama.cpp
#include "engine.h"
#include "types.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <regex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    namespace {

        // what the model is told after a reply that isn't a call of a tool
        char const* const reminder =
            "Continue with a tool. If you know the result, call answer.";
        char const* const router_reminder = "Call one of the tools.";

        // the most tokens of one reply: enough for one call of a tool
        constexpr std::int32_t max_reply_tokens = 256;

        // the tools as llama.cpp's chat templates take them: with a JSON
        // schema of their parameters
        std::vector<common_chat_tool> chat_tools(definition const& d)
        {
            std::vector<common_chat_tool> result;
            for (tool const& t : d.tools)
            {
                common_json properties = common_json::object();
                common_json required = common_json::array();
                for (parameter const& p : t.parameters)
                {
                    common_json property = common_json::object();
                    property["type"] = p.type;
                    property["description"] = p.description;
                    properties[p.name] = property;
                    required.push_back(p.name);
                }

                common_json schema = common_json::object();
                schema["type"] = "object";
                schema["properties"] = properties;
                schema["required"] = required;

                result.push_back({t.name, t.description, schema.dump()});
            }
            return result;
        }

        // The arguments of a call as JSON, with the names of the parameters
        std::string to_arguments(definition const& d, tool_call const& call)
        {
            common_json arguments = common_json::object();
            if (tool const* t = d.find_tool(call.name))
            {
                auto number = call.arguments.begin();
                auto text = call.texts.begin();
                for (parameter const& p : t->parameters)
                {
                    if (p.is_text())
                    {
                        if (text != call.texts.end())
                            arguments[p.name] = *text++;
                    }
                    else if (number != call.arguments.end())
                    {
                        arguments[p.name] = *number++;
                    }
                }
            }
            return arguments.dump();
        }

        // A number of the arguments, or not a number if there is none
        double to_number(common_json const& value)
        {
            if (value.is_number())
                return value.get<double>();
            if (value.is_string())
            {
                // models sometimes quote numbers
                try
                {
                    return std::stod(value.get<std::string>());
                }
                catch (std::exception const&)
                {
                }
            }
            return std::numeric_limits<double>::quiet_NaN();
        }

        // The call with the arguments that the model gave, in the order of the
        // parameters. For a missing or wrong one the call has something that
        // isn't a number, or an empty text, which run_tool reports.
        tool_call from_arguments(tool const& t, std::string const& text)
        {
            common_json arguments = common_json::parse_no_throw(text);
            if (!arguments.is_object())
                arguments = common_json::object();

            tool_call call{t.name, {}};
            for (parameter const& p : t.parameters)
            {
                common_json const value = arguments.contains(p.name) ?
                    arguments.at(p.name) :
                    common_json();
                if (!p.is_text())
                    call.arguments.push_back(to_number(value));
                else if (value.is_string())
                    call.texts.push_back(value.get<std::string>());
                else
                    call.texts.emplace_back();
            }
            return call;
        }

        // The arguments of a reply that isn't valid JSON, because the model
        // wrote arithmetic where a number should be: {"value": 45.46 - 12.74}.
        // The intent is clear, so a number, or two numbers with one of + - * /
        // between them, is taken as the value of an argument. Anything else
        // stays not a number, and texts stay empty.
        tool_call from_expressions(tool const& t, std::string const& text)
        {
            double const missing = std::numeric_limits<double>::quiet_NaN();

            // a number, and optionally an operator and a second number
            std::string const number = R"((-?\d+(?:\.\d+)?))";
            std::string const operation =
                R"((?:\s*([-+*/])\s*)" + number + ")?";

            auto const evaluate = [&](parameter const& p) {
                std::regex const argument("\"" + std::string(p.name) +
                    R"("\s*:\s*)" + number + operation);

                std::smatch m;
                if (!std::regex_search(text, m, argument))
                    return missing;

                double const a = std::stod(m[1].str());
                if (!m[2].matched)
                    return a;

                double const b = std::stod(m[3].str());
                switch (m[2].str()[0])
                {
                case '+':
                    return a + b;
                case '-':
                    return a - b;
                case '*':
                    return a * b;
                default:
                    return b != 0 ? a / b : missing;
                }
            };

            tool_call call{t.name, {}};
            for (parameter const& p : t.parameters)
            {
                if (p.is_text())
                    call.texts.emplace_back();
                else
                    call.arguments.push_back(evaluate(p));
            }
            return call;
        }

        // What a tool gave back, as the model sees it. The definition of the
        // tool has the name of the result, and how it is rounded.
        std::string to_result(definition const& d, step const& s)
        {
            common_json result = common_json::object();
            if (!s.error.empty())
                result["error"] = s.error;
            else if (tool const* t = d.find_tool(s.call.name))
            {
                double const scale = std::pow(10, t->decimals);
                result[t->result_name] = t->decimals < 0 ?
                    s.result :
                    std::round(s.result * scale) / scale;
            }
            return result.dump();
        }

        // A reply as the model wrote it, and the call that was parsed from it
        struct reply_text
        {
            std::string text;    // empty: not to be used
            tool_call call;
        };

        // An argument that isn't a number is NaN, in both calls alike (a
        // rejected answer, for instance).
        bool same_call(tool_call const& a, tool_call const& b)
        {
            return a.name == b.name && a.texts == b.texts &&
                std::ranges::equal(a.arguments, b.arguments,
                    [](double const x, double const y) {
                        return x == y || (std::isnan(x) && std::isnan(y));
                    });
        }

        // The conversation as messages of a chat: the question, and for each
        // step the call of the model and the result of the tool
        // \param replies  the model's own text of the replies, by step, as far
        //                 as it is known; a step whose text isn't known, or
        //                 whose text belongs to another call (from a step that
        //                 was given up and asked again), is written as the
        //                 call that was parsed from it
        std::vector<common_chat_msg> to_messages(definition const& d,
            conversation const& c, std::vector<reply_text> const& replies)
        {
            std::vector<common_chat_msg> messages;

            common_chat_msg system;
            system.role = "system";
            system.content = d.instructions;
            messages.push_back(std::move(system));

            common_chat_msg user;
            user.role = "user";
            user.content = c.question;
            messages.push_back(std::move(user));

            for (std::size_t i = 0; i != c.steps.size(); ++i)
            {
                step const& s = c.steps[i];

                // The reply as the model wrote it, so that the prompt
                // continues the previous prompt and its reply (see
                // with_generation_prompts). The template writes the
                // arguments of a parsed call in its own way: 0.0 where the
                // model wrote 0, for instance.
                std::string const* const text = i < replies.size() &&
                        !replies[i].text.empty() &&
                        same_call(replies[i].call, s.call) ?
                    &replies[i].text :
                    nullptr;

                // a reply that wasn't a call
                if (s.call.name.empty())
                {
                    common_chat_msg assistant;
                    assistant.role = "assistant";
                    if (text != nullptr)
                        assistant.content = *text;
                    messages.push_back(std::move(assistant));

                    common_chat_msg again;
                    again.role = "user";
                    again.content =
                        d.find_tool("answer") ? reminder : router_reminder;
                    messages.push_back(std::move(again));
                    continue;
                }

                std::string const id = "call_" + std::to_string(i);

                common_chat_msg assistant;
                assistant.role = "assistant";
                if (text != nullptr)
                    assistant.content = *text;
                else
                    assistant.tool_calls.push_back(
                        {s.call.name, to_arguments(d, s.call), id});
                messages.push_back(std::move(assistant));

                common_chat_msg result;
                result.role = "tool";
                result.tool_name = s.call.name;
                result.tool_call_id = id;
                result.content = to_result(d, s);
                messages.push_back(std::move(result));
            }
            return messages;
        }

        // what tells the conversations apart, also in the engine's sessions
        std::string conversation_key(conversation const& c)
        {
            return c.kind.name + "#" + std::to_string(c.number) + "#" +
                c.question;
        }

        // whether a token is a control token (for Qwen3 <|im_end|>)
        bool is_control(llama_vocab const* vocab, llama_token const token)
        {
            return (llama_vocab_get_attr(vocab, token) &
                       (LLAMA_TOKEN_ATTR_CONTROL | LLAMA_TOKEN_ATTR_UNKNOWN)) !=
                0;
        }

        // whether a text holds a control token
        bool has_control_token(
            llama_vocab const* vocab, std::string const& text)
        {
            return std::ranges::any_of(
                common_tokenize(vocab, text, /*add_special=*/false,
                    /*parse_special=*/true),
                [vocab](llama_token const token) {
                    return is_control(vocab, token);
                });
        }

        // Whether texts tokenized one by one give the tokens of the whole
        // text, up to where they meet: a BPE vocabulary that doesn't put a
        // space before each text tokenized by itself. A SentencePiece
        // vocabulary with a space prefix does, and so does a BPE vocabulary
        // whose GGUF sets the metaspace prepend scheme "first", which
        // llama.h doesn't expose: a text tokenized by itself shows it.
        bool tokenizes_parts_alike(llama_vocab const* vocab)
        {
            if (llama_vocab_type(vocab) != LLAMA_VOCAB_TYPE_BPE)
                return false;
            std::vector<llama_token> const tokens = common_tokenize(
                vocab, "x", /*add_special=*/false, /*parse_special=*/false);
            if (tokens.empty())
                return false;
            // a space, or U+2581 where the vocabulary doesn't escape spaces
            std::string const piece =
                common_token_to_piece(vocab, tokens.front());
            return !piece.starts_with(' ') &&
                !piece.starts_with("\xE2\x96\x81");
        }

        // The prompt as tokens. The template's own text holds special tokens
        // (for Qwen3 <|im_start|>). The texts of the messages (the question,
        // the results of tools and the model's replies) are marked as input:
        // a control token spelled out in one of them is tokenized as plain
        // text, as llama.cpp's server does it, so that a message can't end
        // its turn or start another. Tokens that aren't control tokens, like
        // <tool_call>, are kept, as the model writes them in its replies.
        //
        // Tokenized part by part, a prompt splits tokens where a message and
        // the template's text meet (the "." at the end of a message and the
        // "\n\n" after it, which are one token in the whole text), so the
        // model would see texts tokenized as it never saw them in training.
        // A prompt whose messages hold no control token is therefore
        // tokenized as a whole, as before; only a prompt with one is
        // tokenized part by part.
        //
        // Only with a vocabulary that tokenizes parts alike (BPE without a
        // prepended space: Qwen, Llama 3): one that puts a space before each
        // text tokenized by itself would change the messages. With one that
        // does, a prompt is tokenized as a whole, as before this, and a
        // control token spelled out in a message stays a control token.
        std::vector<llama_token> tokenize_prompt(
            llama_vocab const* vocab, common_chat_prompt const& prompt)
        {
            if (!tokenizes_parts_alike(vocab) ||
                std::ranges::none_of(
                    prompt.parts, [vocab](common_chat_prompt_part const& part) {
                        return part.is_input() &&
                            has_control_token(vocab, part.text);
                    }))
            {
                return common_tokenize(vocab, prompt.str(),
                    /*add_special=*/false, /*parse_special=*/true);
            }

            std::vector<llama_token> result;
            for (common_chat_prompt_part const& part : prompt.parts)
            {
                for (llama_token const token :
                    common_tokenize(vocab, part.text, /*add_special=*/false,
                        /*parse_special=*/true))
                {
                    if (part.is_input() && is_control(vocab, token))
                    {
                        std::ranges::copy(
                            common_tokenize(vocab,
                                llama_vocab_get_text(vocab, token),
                                /*add_special=*/false,
                                /*parse_special=*/false),
                            std::back_inserter(result));
                    }
                    else
                    {
                        result.push_back(token);
                    }
                }
            }
            return result;
        }

        // The prompt as the model saw it when it wrote the replies in it.
        //
        // The generation prompt that ends a prompt can be more than the
        // beginning of a reply in the history: with thinking off, Qwen3's
        // template ends the prompt with an empty think block, but writes the
        // replies in the history without it. A prompt then differs from the
        // previous prompt and its reply before the end of the previous
        // prompt, and the engine trims and prefills all that follows. Here
        // each reply in the history begins with the whole generation prompt
        // again, so that a prompt continues the previous one and its reply.
        //
        // The beginning of a reply is the longest beginning of the generation
        // prompt that the history has (for Qwen3: <|im_start|>assistant\n),
        // at least two tokens long, so that it isn't the beginning of every
        // message. With a vocabulary that tokenizes parts alike, the texts of
        // the messages can't hold it, as tokenize_prompt tokenizes control
        // tokens in them as plain text; with another one a message can, and
        // the rest of the generation prompt is inserted there as well.
        // Nothing changes if the history has no reply yet, or if its replies
        // have the whole generation prompt already.
        std::vector<llama_token> with_generation_prompts(
            std::vector<llama_token> const& prompt,
            std::vector<llama_token> const& generation)
        {
            if (generation.size() < 3 || prompt.size() < generation.size() ||
                !std::equal(
                    generation.rbegin(), generation.rend(), prompt.rbegin()))
            {
                return prompt;
            }
            auto const history_end =
                prompt.end() - static_cast<std::ptrdiff_t>(generation.size());

            auto const lengths =
                std::views::iota(std::size_t(2), generation.size()) |
                std::views::reverse;
            auto const longest =
                std::ranges::find_if(lengths, [&](std::size_t const n) {
                    return std::search(prompt.begin(), history_end,
                               generation.begin(),
                               generation.begin() +
                                   static_cast<std::ptrdiff_t>(n)) !=
                        history_end;
                });
            if (longest == lengths.end())
                return prompt;

            std::span<llama_token const> const head =
                std::span(generation).first(*longest);
            std::span<llama_token const> const rest =
                std::span(generation).subspan(*longest);

            std::vector<llama_token> result;
            result.reserve(prompt.size() + 16 * rest.size());
            auto from = prompt.begin();
            while (true)
            {
                auto const at =
                    std::search(from, history_end, head.begin(), head.end());
                result.insert(result.end(), from, at);
                if (at == history_end)
                    break;

                auto const after =
                    at + static_cast<std::ptrdiff_t>(head.size());
                result.insert(result.end(), head.begin(), head.end());
                bool const has_rest = static_cast<std::size_t>(
                                          history_end - after) >= rest.size() &&
                    std::equal(rest.begin(), rest.end(), after);
                if (!has_rest)
                    result.insert(result.end(), rest.begin(), rest.end());
                from = after;
            }
            result.insert(result.end(), history_end, prompt.end());
            return result;
        }

        // llama.cpp's backend is set up once per process
        void init_llama()
        {
            static std::once_flag once;
            std::call_once(once, [] {
                common_init();
                llama_backend_init();
            });
        }
    }    // namespace

    struct language_model::impl
    {
        llama_model* model = nullptr;
        llama_context* context = nullptr;
        llama_vocab const* vocab = nullptr;
        common_chat_templates_ptr templates;

        // the engine, and the HPX task that runs it
        std::optional<engine> decoder;
        hpx::future<void> running;

        std::atomic<std::int32_t> next_request{0};

        // With sessions: the text of each reply of each agent's conversation,
        // by step, until the agent answers
        hpx::mutex replies_mutex;
        std::map<std::string, std::vector<reply_text>> replies;

        // A measurement of the prefill that sessions of the engine would
        // save, if a file is given for it: for each request, the
        // longest common prefix with the tokens the engine would have kept
        // of the previous request of the same conversation.
        struct previous_request
        {
            std::size_t number = 0;    // of the conversation, from 1
            std::size_t prompt = 0;    // the tokens of its prompt
            std::vector<llama_token> kept;
        };
        std::FILE* prefix_stats = nullptr;
        bool prefix_stats_failed = false;
        long long prefix_model = 0;    // ms since the epoch, at creation
        hpx::mutex prefix_mutex;
        std::map<std::string, previous_request> previous;

        void record_prefix(conversation const& c,
            std::vector<llama_token> const& prompt,
            request_result const& result);

        // With a KV store: the store, this model's owner epoch there, the
        // conversations this model's engine has seen (asked or imported) and
        // still holds, each with its import, which a request of it waits for,
        // how many it imported, and how many the engine evicted
        std::optional<kv_store> store;
        std::uint64_t owner = 0;
        hpx::mutex known_mutex;
        std::map<std::string, hpx::shared_future<void>> known;
        std::atomic<std::size_t> imported{0};
        std::atomic<std::size_t> imported_tokens{0};
        std::atomic<std::size_t> import_failed{0};
        std::atomic<std::size_t> evicted{0};

        void restore(std::string const& key);
        void forget(std::string const& key);

        ~impl()
        {
            if (prefix_stats != nullptr)
                std::fclose(prefix_stats);
            if (decoder)
            {
                // ends once the requests that are left are done
                decoder->request_shutdown();
                if (running.valid())
                    running.wait();
                decoder.reset();
            }
            if (store)
            {
                std::printf("language model: %zu conversations imported from "
                            "the KV store (%zu tokens), %zu imports failed, "
                            "%zu conversations evicted to it\n",
                    imported.load(), imported_tokens.load(),
                    import_failed.load(), evicted.load());
            }
            if (context != nullptr)
                llama_free(context);
            if (model != nullptr)
                llama_model_free(model);
        }
    };

    language_model::language_model(std::string const& path,
        std::size_t const places, int const threads, bool const grammar,
        bool const sessions, std::size_t const kept,
        std::string const& prefix_stats, bool const kv_unified,
        std::size_t const kv_cells, hpx::id_type const& kv_store_id)
      : impl_(std::make_unique<impl>())
      , use_grammar_(grammar)
      , use_sessions_(sessions)
    {
        // llama.cpp's limit (256): the conversations beyond it are evicted
        // from their sequences as without kept ones
        std::size_t const max_sequences = llama_max_parallel_sequences();
        if (places == 0 || places > max_sequences)
        {
            throw std::invalid_argument(hpx::util::format(
                "the language model needs 1 to {} places, not {}",
                max_sequences, places));
        }

        init_llama();

        impl_->model = llama_model_load_from_file(
            path.c_str(), llama_model_default_params());
        if (impl_->model == nullptr)
            throw std::runtime_error("can't load the model " + path);

        // The context of an agent grows with each step: room for about 4000
        // tokens each. A request is decoded as a whole, so the batch has to
        // hold the prompts of all places. The sequences beyond the places
        // only keep the caches of conversations between their steps: no
        // more than places requests decode at a time, as model::ask lets
        // only so many in.
        auto const n_places = static_cast<std::int32_t>(places);
        auto const n_sequences = static_cast<std::int32_t>(
            places + (std::min) (kept, max_sequences - places));
        constexpr std::int32_t tokens_per_place = 4096;

        // The cache has a stream of n_ctx / n_seq_max cells for each
        // sequence, or, unified, one stream of n_ctx cells that all
        // sequences share. Either is allocated as a whole here.
        if (kv_cells > std::numeric_limits<std::uint32_t>::max())
        {
            throw std::invalid_argument(hpx::util::format(
                "the language model's cache can't have {} cells", kv_cells));
        }
        llama_context_params params = llama_context_default_params();
        params.n_ctx = kv_cells != 0 ?
            static_cast<std::uint32_t>(kv_cells) :
            static_cast<std::uint32_t>(n_sequences * tokens_per_place);
        params.kv_unified = kv_unified;
        params.n_batch =
            static_cast<std::uint32_t>(n_places * tokens_per_place);
        params.n_seq_max = static_cast<std::uint32_t>(n_sequences);
        params.n_threads = threads;
        params.n_threads_batch = threads;
        impl_->context = llama_init_from_model(impl_->model, params);
        if (impl_->context == nullptr)
            throw std::runtime_error("can't create a context for " + path);

        impl_->vocab = llama_model_get_vocab(impl_->model);
        impl_->templates = common_chat_templates_init(impl_->model, "");

        if (!prefix_stats.empty())
        {
            // appended: a hub that is created again creates the model again
            impl_->prefix_stats = std::fopen(prefix_stats.c_str(), "a");
            if (impl_->prefix_stats == nullptr)
                throw std::runtime_error("can't write " + prefix_stats);
            std::fseek(impl_->prefix_stats, 0, SEEK_END);
            if (std::ftell(impl_->prefix_stats) == 0 &&
                (std::fputs("model\tconversation\tstep\tprompt\tkept\t"
                            "matched\tprevious_prompt\treuse\tprefill\t"
                            "prefill_session\tengine\tkept_after\t"
                            "prompt_after\n",
                     impl_->prefix_stats) < 0 ||
                    std::fflush(impl_->prefix_stats) != 0))
            {
                throw std::runtime_error("can't write " + prefix_stats);
            }

            // tells apart the models of one run, as a hub that is created
            // again creates the model again: the time it was created
            impl_->prefix_model = static_cast<long long>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch())
                    .count());
        }

        // A long-running engine: the agents submit their requests while it
        // runs. It has a place for each request it decodes at the same time.
        static std::vector<waiting_request> no_waiting_requests;

        engine_options options;
        options.lib.ctx = impl_->context;
        options.lib.vocab = impl_->vocab;
        options.lib.n_vocab = llama_vocab_n_tokens(impl_->vocab);
        options.lib.batch_capacity = n_places * tokens_per_place;
        options.lib.n_seq_max = n_sequences;
        options.lib.initial_idle_slots = n_sequences;
        options.lib.keep_alive = true;
        options.preload.prompt_tokens = nullptr;
        options.preload.budgets = {};
        options.preload.waiting_queue = &no_waiting_requests;
        options.gate_test.cancel_after = -1;
        options.gate_test.max_decode_iters = 0;

        // After each step, the engine sends what the step added to a
        // conversation's cache to the store, with this model's owner epoch.
        // A part the store refuses makes the engine send the conversation
        // from its beginning the next time.
        if (kv_store_id)
        {
            if (!sessions)
            {
                throw std::invalid_argument(
                    "the KV store needs the sessions of the language model");
            }
            impl_->store.emplace(kv_store_id);
            impl_->owner = impl_->store->claim().get();
            options.lib.part_sink = [store = *impl_->store,
                                        owner = impl_->owner](
                                        session_part part) {
                return store.add_part(std::move(part), owner)
                    .then([](hpx::future<session_parts_store::added>&& f) {
                        f.get();
                    });
            };

            // A conversation the engine evicts for room in its cache, and
            // that the store then holds whole, is imported from there by
            // its next request; one the store doesn't hold is prefilled.
            // The engine's run waits for these calls, before the decoder
            // goes.
            options.lib.evict_sink = [impl = impl_.get()](
                                         std::string key, bool const stored) {
                if (stored)
                    impl->forget(key);
            };
        }

        impl_->decoder.emplace(std::move(options));
        impl_->running = hpx::async([this] { impl_->decoder->run(); });
    }

    language_model::~language_model() = default;

    namespace {

        // a few tokens as text, on one line
        std::string some_text(llama_vocab const* vocab,
            std::vector<llama_token> const& tokens, std::size_t from)
        {
            std::string text;
            auto const end =
                tokens.begin() + std::min(tokens.size(), from + 12);
            std::for_each(tokens.begin() + std::min(tokens.size(), from), end,
                [&](llama_token const token) {
                    text += common_token_to_piece(vocab, token, true);
                });
            std::ranges::replace(text, '\n', '|');
            std::ranges::replace(text, '\t', ' ');
            return text;
        }
    }    // namespace

    // What the engine would do with a session for each conversation, as it
    // decides in admit_one: it keeps the prompt and the reply of a request,
    // without the last token of the reply, which never enters the cache. A
    // request that continues what is kept exactly prefills only the rest.
    // One that shares only a prefix with it does the same if the prefix
    // has at least 32 tokens (k_lcp_min_tokens), after the rest of what is
    // kept is trimmed. Otherwise it prefills its whole prompt. This assumes
    // that what is kept is never evicted.
    void language_model::impl::record_prefix(conversation const& c,
        std::vector<llama_token> const& prompt, request_result const& result)
    {
        std::vector<llama_token> const& generated = result.generated_tokens;
        constexpr std::size_t lcp_min_tokens = 32;

        std::string const key = conversation_key(c);

        std::lock_guard<hpx::mutex> lock(prefix_mutex);
        auto [it, first] = previous.try_emplace(key);
        previous_request& p = it->second;
        if (first)
            p.number = previous.size();

        auto const mismatch = std::ranges::mismatch(p.kept, prompt);
        auto const matched = static_cast<std::size_t>(
            std::distance(p.kept.begin(), mismatch.in1));

        char const* reuse = "none";
        std::size_t prefill_session = prompt.size();
        if (!first && matched != 0 && matched < prompt.size())
        {
            if (matched == p.kept.size())
            {
                reuse = "exact";
                prefill_session = prompt.size() - matched;
            }
            else if (matched >= lcp_min_tokens)
            {
                reuse = "prefix";
                prefill_session = prompt.size() - matched;
            }
            else
            {
                reuse = "short";
            }
        }

        int const written = std::fprintf(prefix_stats,
            "%lld\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%s\t%zu\t%zu\t%s\t%s\t%s\n",
            prefix_model, p.number, c.steps.size(), prompt.size(),
            p.kept.size(), matched, p.prompt, reuse, prompt.size(),
            prefill_session, admission_source_name(result.admission_src),
            some_text(vocab, p.kept, matched).c_str(),
            some_text(vocab, prompt, matched).c_str());
        if ((written < 0 || std::fflush(prefix_stats) != 0) &&
            !prefix_stats_failed)
        {
            // The measurement is incomplete, the reply is still valid.
            prefix_stats_failed = true;
            std::fputs("language model: the measurement of the prefill ("
                       "--model-prefix-stats) can't be written, it is "
                       "incomplete from here\n",
                stderr);
        }

        p.prompt = prompt.size();
        p.kept = prompt;
        p.kept.insert(p.kept.end(), generated.begin(), generated.end());
        if (!generated.empty())
            p.kept.pop_back();
    }

    namespace {

        // the call of a tool in a reply, parsed with the parser that belongs
        // to the template
        //
        // \param calls  the number of calls the parser found in the reply; in
        //               a reply that it can't read, the number of tools named
        tool_call parse_reply(definition const& d, common_chat_session& session,
            common_chat_input const& reply, std::size_t& calls)
        {
            calls = 1;
            common_chat_msg message;
            try
            {
                message = session.finish(reply);
            }
            catch (std::exception const&)
            {
                // Not a valid call, for instance arithmetic where a number should
                // be ({"value": 45.46 - 12.74}). If it names a tool, it is a call
                // with an argument that isn't a number: the model sees that error
                // and can give the number itself.
                std::smatch name;
                static std::regex const named(
                    R"re("name"\s*:\s*"([a-z_]+)")re");
                calls = static_cast<std::size_t>(std::max<std::ptrdiff_t>(1,
                    std::distance(std::sregex_iterator(reply.text.begin(),
                                      reply.text.end(), named),
                        std::sregex_iterator())));
                if (std::regex_search(reply.text, name, named))
                {
                    if (tool const* t = d.find_tool(name[1].str()))
                    {
                        return from_expressions(*t, reply.text);
                    }
                }
                return {};
            }

            calls = message.tool_calls.size();
            if (message.tool_calls.empty())
                return {};

            common_chat_tool_call const& call = message.tool_calls.front();
            tool const* t = d.find_tool(call.name);
            if (t == nullptr)
                return {call.name, {}};
            return from_arguments(*t, call.arguments);
        }
    }    // namespace

    // Imports a conversation from the KV store before this model's first
    // request of it, if the store has parts of it: a model before this one
    // had the conversation. One that fails to import is prefilled, as
    // without the store.
    void language_model::impl::restore(std::string const& key)
    {
        // A request of a conversation whose import is under way waits for it
        // (an agent that replaced one that was given up)
        hpx::promise<void> imported_here;
        {
            std::unique_lock<hpx::mutex> lock(known_mutex);
            auto const [it, first] = known.try_emplace(key);
            if (!first)
            {
                hpx::shared_future<void> const pending = it->second;
                lock.unlock();
                pending.wait();
                return;
            }
            it->second = imported_here.get_future().share();
        }
        auto const done = hpx::experimental::scope_exit(
            [&imported_here]() { imported_here.set_value(); });
        try
        {
            std::vector<session_part> parts = store->parts(key).get();
            if (parts.empty())
                return;
            std::uint32_t const tokens = parts.back().header.to;
            decoder->import_parts(key, std::move(parts)).get();
            ++imported;
            imported_tokens += tokens;
        }
        catch (session_exists_error const&)
        {
            // The engine has the conversation's cache again: a request
            // came between its eviction and the report of it.
        }
        catch (std::exception const& e)
        {
            ++import_failed;
            std::fprintf(stderr,
                "language model: can't import %s from the KV store: %s\n",
                key.c_str(), e.what());
        }
    }

    // A conversation the engine evicted: its next request imports it from
    // the store. One whose import is under way stays: the import brings it
    // back. A request that came between the eviction and this report finds
    // the conversation in the engine, and the import finds it there too;
    // one evicted again before its request is prefilled.
    void language_model::impl::forget(std::string const& key)
    {
        ++evicted;
        std::lock_guard<hpx::mutex> lock(known_mutex);
        if (auto const it = known.find(key);
            it != known.end() && it->second.is_ready())
        {
            known.erase(it);
        }
    }

    tool_call language_model::next_call(conversation const& c)
    {
        definition const& d = get_definition(c.kind);

        // The router asks once for each question: its cache isn't kept.
        bool const keep = use_sessions_ && c.kind.name != router_name;
        std::string const key = keep ? conversation_key(c) : std::string();
        std::vector<reply_text> replies;
        if (keep)
        {
            std::lock_guard<hpx::mutex> lock(impl_->replies_mutex);
            if (auto const it = impl_->replies.find(key);
                it != impl_->replies.end())
            {
                replies = it->second;
            }
        }

        // the chat, with the tools, as the template of the model writes it
        common_chat_templates_inputs inputs;
        inputs.messages = to_messages(d, c, replies);
        inputs.tools = chat_tools(d);
        inputs.tool_choice = COMMON_CHAT_TOOL_CHOICE_REQUIRED;
        inputs.parallel_tool_calls = false;
        inputs.enable_thinking = false;
        inputs.add_generation_prompt = true;

        common_chat_session session(
            impl_->templates.get(), impl_->vocab, inputs);

        if (keep && impl_->store)
            impl_->restore(key);

        submit_request request;
        request.request_id = impl_->next_request++;
        request.prompt_tokens = tokenize_prompt(impl_->vocab, session.prompt());

        if (keep)
        {
            request.prompt_tokens =
                with_generation_prompts(request.prompt_tokens,
                    common_tokenize(impl_->vocab, session.generation_prompt(),
                        /*add_special=*/false, /*parse_special=*/true));
            request.session_id = key;
        }
        std::vector<llama_token> prompt;
        if (impl_->prefix_stats != nullptr)
            prompt = request.prompt_tokens;
        request.decode_budget = max_reply_tokens;

        // The grammar of the template allows only valid calls of the tools.
        // A lazy grammar applies only after a trigger, which the engine
        // doesn't support; such a reply stays unconstrained. The grammar
        // starts after the generation prompt, which is fed to it first.
        common_params_sampling constraints;
        session.apply_sampling(constraints);
        if (use_grammar_ && !constraints.grammar_lazy &&
            !constraints.grammar.grammar.empty())
        {
            request.sampling.grammar = constraints.grammar.grammar;
            request.sampling.grammar_prefix = common_tokenize(impl_->vocab,
                session.generation_prompt(), /*add_special=*/false,
                /*parse_special=*/true);
        }

        // The agent waits here without using a core, while the engine
        // decodes its request together with those of other agents.
        request_result const result =
            impl_->decoder->submit_request(std::move(request)).result.get();
        if (impl_->prefix_stats != nullptr)
            impl_->record_prefix(c, prompt, result);

        // the reply, up to its end
        common_chat_input reply;
        for (llama_token const token : result.generated_tokens)
        {
            if (llama_vocab_is_eog(impl_->vocab, token))
                break;
            reply.append(
                common_token_to_piece(impl_->vocab, token, true), token);
        }
        std::size_t calls = 0;
        tool_call call = parse_reply(d, session, reply, calls);

        // Only the first call of a reply runs. A reply with several calls is
        // written into the history as that call, not as its text: with the
        // text, the model sees calls without results, and takes the one
        // result for all (it answered with the first of two temperatures
        // it had asked for at once).
        // An answer that run_tool accepts ends the agent: one number.
        bool const answers = keep && call.name == "answer" &&
            call.arguments.size() == 1 && std::isfinite(call.arguments[0]);
        if (keep)
        {
            std::lock_guard<hpx::mutex> lock(impl_->replies_mutex);
            if (answers)
            {
                impl_->replies.erase(key);
            }
            else
            {
                // A step that was given up can end after the steps that
                // followed it; to_messages uses a text only with its call.
                std::vector<reply_text>& texts = impl_->replies[key];
                if (texts.size() < c.steps.size() + 1)
                    texts.resize(c.steps.size() + 1);
                texts[c.steps.size()] = {
                    calls <= 1 ? reply.text : std::string(), call};
            }
        }

        return call;
    }

    void language_model::end(conversation const& c)
    {
        if (!use_sessions_ || c.kind.name == router_name || !impl_->store)
            return;
        impl_->store->erase(conversation_key(c), impl_->owner).get();
    }
}    // namespace agents
