//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include <hpx/hpx.hpp>

#include "model/language_model.hpp"

// llama.cpp: the model and its chat templates
#include "chat.h"
#include "common.h"
#include "json.h"
#include "llama.h"

// the HPX engine of llama.cpp
#include "engine.h"
#include "types.h"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace agents {

    namespace {

        // The tools as the model sees them. Their parameters are in the order
        // of the arguments of tool_call (see tools.hpp). The texts are those
        // of the trial of small models in the study (chapter 17), so that the
        // results can be compared.
        struct parameter
        {
            char const* name;
            char const* type;
            char const* description;
        };

        struct tool
        {
            char const* name;
            char const* description;
            std::vector<parameter> parameters;
        };

        std::vector<tool> const tools = {
            {"run_simulation",
                "Simulates a heated rod with points 0 to 20. The two ends "
                "keep their temperature. Returns the id of the result.",
                {{"left", "number", "temperature of point 0"},
                    {"right", "number", "temperature of point 20"},
                    {"initial", "number",
                        "temperature of all other points at step 0"}}},
            {"read_value",
                "Reads the temperature of one point at one time step from a "
                "result.",
                {{"result", "integer", "id of the result"},
                    {"point", "integer", "0 to 20, the middle is 10"},
                    {"step", "integer", "time step, 0 to 2000"}}},
            {"find_step",
                "Finds the first time step at which one point of a result "
                "reaches a temperature.",
                {{"result", "integer", "id of the result"},
                    {"point", "integer", "0 to 20, the middle is 10"},
                    {"temperature", "number", "the temperature to reach"}}},
            {"answer", "Gives the final answer to the question.",
                {{"value", "number", "the answer"}}},
        };

        char const* const system_prompt =
            "You answer questions about a heated rod. Use one tool at a "
            "time. First run a simulation, then read values from its result, "
            "then call answer. Never guess a temperature.";

        // what the model is told after a reply that isn't a call of a tool
        char const* const reminder =
            "Continue with a tool. If you know the result, call answer.";

        // the most tokens of one reply: enough for one call of a tool
        constexpr std::int32_t max_reply_tokens = 256;

        tool const* find_tool(std::string const& name)
        {
            for (tool const& t : tools)
            {
                if (name == t.name)
                    return &t;
            }
            return nullptr;
        }

        // the tools as llama.cpp's chat templates take them: with a JSON
        // schema of their parameters
        std::vector<common_chat_tool> chat_tools()
        {
            std::vector<common_chat_tool> result;
            for (tool const& t : tools)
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
        std::string to_arguments(tool_call const& call)
        {
            common_json arguments = common_json::object();
            if (tool const* t = find_tool(call.name))
            {
                for (std::size_t i = 0;
                    i != t->parameters.size() && i != call.arguments.size();
                    ++i)
                {
                    arguments[t->parameters[i].name] = call.arguments[i];
                }
            }
            return arguments.dump();
        }

        // The arguments of a call of the model, in the order of the
        // parameters. A missing or wrong argument is not a number, which
        // run_tool reports.
        std::vector<double> from_arguments(
            tool const& t, std::string const& text)
        {
            double const missing = std::numeric_limits<double>::quiet_NaN();
            std::vector<double> result(t.parameters.size(), missing);

            common_json const arguments = common_json::parse_no_throw(text);
            if (!arguments.is_object())
                return result;

            for (std::size_t i = 0; i != t.parameters.size(); ++i)
            {
                char const* name = t.parameters[i].name;
                if (!arguments.contains(name))
                    continue;

                common_json const& value = arguments.at(name);
                if (value.is_number())
                {
                    result[i] = value.get<double>();
                }
                else if (value.is_string())
                {
                    // models sometimes quote numbers
                    try
                    {
                        result[i] = std::stod(value.get<std::string>());
                    }
                    catch (std::exception const&)
                    {
                    }
                }
            }
            return result;
        }

        // The arguments of a reply that isn't valid JSON, because the model
        // wrote arithmetic where a number should be: {"value": 45.46 - 12.74}.
        // The intent is clear, so a number, or two numbers with one of + - * /
        // between them, is taken as the value of an argument. Anything else
        // stays not a number.
        std::vector<double> from_expressions(
            tool const& t, std::string const& text)
        {
            double const missing = std::numeric_limits<double>::quiet_NaN();
            std::vector<double> result(t.parameters.size(), missing);

            // a number, and optionally an operator and a second number
            std::string const number = R"((-?\d+(?:\.\d+)?))";
            std::string const operation =
                R"((?:\s*([-+*/])\s*)" + number + ")?";
            for (std::size_t i = 0; i != t.parameters.size(); ++i)
            {
                std::regex const argument("\"" +
                    std::string(t.parameters[i].name) + R"("\s*:\s*)" + number +
                    operation);

                std::smatch m;
                if (!std::regex_search(text, m, argument))
                    continue;

                double const a = std::stod(m[1].str());
                if (!m[2].matched)
                {
                    result[i] = a;
                    continue;
                }

                double const b = std::stod(m[3].str());
                switch (m[2].str()[0])
                {
                case '+':
                    result[i] = a + b;
                    break;
                case '-':
                    result[i] = a - b;
                    break;
                case '*':
                    result[i] = a * b;
                    break;
                default:
                    result[i] = b != 0 ? a / b : missing;
                    break;
                }
            }
            return result;
        }

        // What a tool gave back, as the model sees it: the same keys as in
        // the trial of small models
        std::string to_result(step const& s)
        {
            common_json result = common_json::object();
            if (!s.error.empty())
                result["error"] = s.error;
            else if (s.call.name == "run_simulation")
                result["result"] = s.result;
            else if (s.call.name == "read_value")
                result["temperature"] = std::round(s.result * 100) / 100;
            else if (s.call.name == "find_step")
                result["step"] = s.result;
            else
                result["value"] = s.result;
            return result.dump();
        }

        // The conversation as messages of a chat: the question, and for each
        // step the call of the model and the result of the tool
        std::vector<common_chat_msg> to_messages(conversation const& c)
        {
            std::vector<common_chat_msg> messages;

            common_chat_msg system;
            system.role = "system";
            system.content = system_prompt;
            messages.push_back(std::move(system));

            common_chat_msg user;
            user.role = "user";
            user.content = c.question;
            messages.push_back(std::move(user));

            for (std::size_t i = 0; i != c.steps.size(); ++i)
            {
                step const& s = c.steps[i];

                // a reply that wasn't a call
                if (s.call.name.empty())
                {
                    common_chat_msg assistant;
                    assistant.role = "assistant";
                    messages.push_back(std::move(assistant));

                    common_chat_msg again;
                    again.role = "user";
                    again.content = reminder;
                    messages.push_back(std::move(again));
                    continue;
                }

                std::string const id = "call_" + std::to_string(i);

                common_chat_msg assistant;
                assistant.role = "assistant";
                assistant.tool_calls.push_back(
                    {s.call.name, to_arguments(s.call), id});
                messages.push_back(std::move(assistant));

                common_chat_msg result;
                result.role = "tool";
                result.tool_name = s.call.name;
                result.tool_call_id = id;
                result.content = to_result(s);
                messages.push_back(std::move(result));
            }
            return messages;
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
        std::vector<common_chat_tool> tools = chat_tools();

        // the engine, and the HPX task that runs it
        std::optional<engine> decoder;
        hpx::future<void> running;

        std::atomic<std::int32_t> next_request{0};

        ~impl()
        {
            if (decoder)
            {
                // ends once the requests that are left are done
                decoder->request_shutdown();
                if (running.valid())
                    running.wait();
                decoder.reset();
            }
            if (context != nullptr)
                llama_free(context);
            if (model != nullptr)
                llama_model_free(model);
        }
    };

    language_model::language_model(std::string const& path,
        std::size_t const places, int const threads, bool const grammar)
      : impl_(std::make_unique<impl>())
      , use_grammar_(grammar)
    {
        init_llama();

        impl_->model = llama_model_load_from_file(
            path.c_str(), llama_model_default_params());
        if (impl_->model == nullptr)
            throw std::runtime_error("can't load the model " + path);

        // The context of an agent grows with each step: room for about 4000
        // tokens each. A request is decoded as a whole, so the batch has to
        // hold the prompts of all places.
        auto const n_places = static_cast<std::int32_t>(places);
        constexpr std::int32_t tokens_per_place = 4096;

        llama_context_params params = llama_context_default_params();
        params.n_ctx = static_cast<std::uint32_t>(n_places * tokens_per_place);
        params.n_batch =
            static_cast<std::uint32_t>(n_places * tokens_per_place);
        params.n_seq_max = static_cast<std::uint32_t>(n_places);
        params.n_threads = threads;
        params.n_threads_batch = threads;
        impl_->context = llama_init_from_model(impl_->model, params);
        if (impl_->context == nullptr)
            throw std::runtime_error("can't create a context for " + path);

        impl_->vocab = llama_model_get_vocab(impl_->model);
        impl_->templates = common_chat_templates_init(impl_->model, "");

        // A long-running engine: the agents submit their requests while it
        // runs. It has a place for each request it decodes at the same time.
        static std::vector<waiting_request> no_waiting_requests;

        engine_options options;
        options.lib.ctx = impl_->context;
        options.lib.vocab = impl_->vocab;
        options.lib.n_vocab = llama_vocab_n_tokens(impl_->vocab);
        options.lib.batch_capacity = n_places * tokens_per_place;
        options.lib.n_seq_max = n_places;
        options.lib.initial_idle_slots = n_places;
        options.lib.keep_alive = true;
        options.preload.prompt_tokens = nullptr;
        options.preload.budgets = {};
        options.preload.waiting_queue = &no_waiting_requests;
        options.gate_test.cancel_after = -1;
        options.gate_test.max_decode_iters = 0;

        impl_->decoder.emplace(std::move(options));
        impl_->running = hpx::async([this] { impl_->decoder->run(); });
    }

    language_model::~language_model() = default;

    tool_call language_model::next_call(conversation const& c)
    {
        // the chat, with the tools, as the template of the model writes it
        common_chat_templates_inputs inputs;
        inputs.messages = to_messages(c);
        inputs.tools = impl_->tools;
        inputs.tool_choice = COMMON_CHAT_TOOL_CHOICE_REQUIRED;
        inputs.parallel_tool_calls = false;
        inputs.enable_thinking = false;
        inputs.add_generation_prompt = true;

        common_chat_session session(
            impl_->templates.get(), impl_->vocab, inputs);

        submit_request request;
        request.request_id = impl_->next_request++;
        request.prompt_tokens = common_tokenize(impl_->vocab,
            session.prompt().str(), /*add_special=*/false,
            /*parse_special=*/true);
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

        // the reply, parsed with the parser that belongs to the template
        common_chat_input reply;
        for (llama_token const token : result.generated_tokens)
        {
            if (llama_vocab_is_eog(impl_->vocab, token))
                break;
            reply.append(
                common_token_to_piece(impl_->vocab, token, true), token);
        }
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
            static std::regex const named(R"re("name"\s*:\s*"([a-z_]+)")re");
            if (std::regex_search(reply.text, name, named))
            {
                if (tool const* t = find_tool(name[1].str()))
                {
                    return {t->name, from_expressions(*t, reply.text)};
                }
            }
            return {};
        }

        if (message.tool_calls.empty())
            return {};

        common_chat_tool_call const& call = message.tool_calls.front();
        tool const* t = find_tool(call.name);
        if (t == nullptr)
            return {call.name, {}};
        return {call.name, from_arguments(*t, call.arguments)};
    }
}    // namespace agents
