//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "mcp/endpoint.hpp"

#include "agents/definition.hpp"
#include "agents/hub.hpp"

#include <hpx/hpx.hpp>
#include <hpx/modules/algorithms.hpp>
#include <hpx/modules/format.hpp>

#include <boost/asio.hpp>
#include <mcp/core/async.hpp>
#include <mcp/mcp.hpp>
#include <mcp/transport/http_session_manager.hpp>
#include <openssl/crypto.h>

#include <array>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace agents::mcp {

    namespace {

        namespace asio = boost::asio;

        // What the client gets for a question
        ::mcp::CallToolResult make_result(outcome const& o)
        {
            conversation const& c = o.history;
            if (c.kind.name.empty())
            {
                return ::mcp::make_tool_error_result(
                    "no kind of agent was found for this question");
            }
            if (!o.failure.empty())
            {
                return ::mcp::make_tool_error_result(hpx::util::format(
                    "the {} agent has no answer: {}", c.kind.name, o.failure));
            }
            if (!c.is_done())
            {
                return ::mcp::make_tool_error_result(
                    hpx::util::format("the {} agent has no answer after {} "
                                      "steps",
                        c.kind.name, c.steps.size()));
            }

            // JSON writes a number with all the digits it needs
            nlohmann::json const answer = c.answer();
            ::mcp::CallToolResult result =
                ::mcp::make_tool_text_result(answer.dump());
            result.structuredContent =
                nlohmann::json{{"answer", answer}, {"agent", c.kind.name},
                    {"steps", c.steps.size()}, {"lost_agents", o.restored}};
            return result;
        }

        // Asks the hub, and waits for the answer. Retries on transport/locality
        // loss by waiting for the manager to publish a newer hub.
        nlohmann::json get_answer(
            hub_provider& provider, agent_kind kind, std::string question)
        {
            constexpr int max_retries = 3;
            for (int attempt = 0; attempt <= max_retries; ++attempt)
            {
                auto [gen, h] = provider.current();
                try
                {
                    outcome const o = h.ask(question, kind).get();
                    for (std::string const& reason : o.reasons)
                        std::printf("lost an agent: %s\n", reason.c_str());
                    return make_result(o);
                }
                catch (hpx::exception const& e)
                {
                    if (attempt == max_retries)
                        return ::mcp::make_tool_error_result(e.what());
                    auto next = provider.wait_for_newer(gen);
                    if (!next)
                        return ::mcp::make_tool_error_result(
                            "hub is shutting down");
                }
                catch (std::exception const& e)
                {
                    return ::mcp::make_tool_error_result(e.what());
                }
            }
            return ::mcp::make_tool_error_result("hub unavailable");
        }

        // Asks the hub on an HPX thread, one of tasks. The coroutine waits
        // without blocking the thread that serves the network, and goes on
        // there.
        ::mcp::Task<nlohmann::json> ask(hpx::experimental::task_group& tasks,
            hub_provider& provider, agent_kind kind, std::string question)
        {
            auto start = [&](auto handler) {
                // the work guard keeps the network's thread running until the
                // result is there
                auto const executor = asio::get_associated_executor(handler);
                tasks.run(hpx::annotated_function(
                    [&provider, kind = std::move(kind),
                        question = std::move(question),
                        guard = asio::make_work_guard(executor),
                        handler = std::move(handler)]() mutable {
                        // released before the task ends, not together with it: the
                        // network may be gone then
                        auto const network = std::move(guard);
                        asio::post(network.get_executor(),
                            [handler = std::move(handler),
                                result = get_answer(provider, std::move(kind),
                                    std::move(question))]() mutable {
                                std::move(handler)(std::move(result));
                            });
                    },
                    "answer question over MCP"));
            };
            co_return co_await asio::async_initiate<
                decltype(asio::use_awaitable), void(nlohmann::json)>(
                std::move(start), asio::use_awaitable);
        }

        // Adds a tool that gives questions to agents of the given kind. An
        // empty kind: the model decides.
        void add_tool(::mcp::Server& server,
            hpx::experimental::task_group& tasks, hub_provider& provider,
            agent_kind kind, std::string name, std::string description)
        {
            ::mcp::Tool tool;
            tool.name = std::move(name);
            tool.description = std::move(description);
            tool.inputSchema = {{"type", "object"},
                {"properties",
                    {{"question",
                        {{"type", "string"}, {"minLength", 1},
                            {"description",
                                "The whole question, with all numbers it "
                                "needs. The agent knows nothing else."}}}}},
                {"required", {"question"}}};
            server.add_raw_tool(tool,
                [&tasks, &provider, kind = std::move(kind)](
                    nlohmann::json const& arguments)
                    -> ::mcp::Task<nlohmann::json> {
                    return ask(tasks, provider, kind,
                        arguments.at("question").get<std::string>());
                });
        }

        void add_tools(::mcp::Server& server,
            hpx::experimental::task_group& tasks, hub_provider& provider)
        {
            for (definition const* d : all_definitions())
            {
                add_tool(server, tasks, provider, d->kind(),
                    hpx::util::format("ask_{}_agent", d->name), d->description);
            }
            add_tool(server, tasks, provider, {}, "ask",
                "Answers a question that any of the agents can answer, and "
                "chooses the agent for it");
        }

        // Writes the file at once: whoever waits for it never sees a part
        void write_file(std::string const& name, std::string const& text)
        {
            std::string const unfinished = name + ".new";
            std::ofstream file(unfinished);
            file << text << '\n';
            file.close();
            if (!file)
            {
                throw std::runtime_error(
                    hpx::util::format("can't write {}", unfinished));
            }
            std::filesystem::rename(unfinished, name);
        }

        // Reads what comes, and ignores it, until there is nothing more
        ::mcp::Task<void> wait_for_end(asio::posix::stream_descriptor& input)
        {
            std::array<char, 256> ignored;
            ssize_t n = 0;
            do
            {
                co_await input.async_wait(
                    asio::posix::stream_descriptor::wait_read,
                    asio::use_awaitable);
                n = ::read(
                    input.native_handle(), ignored.data(), ignored.size());
            } while (n > 0);
        }
    }    // namespace

    void serve(hub_provider& provider, std::string const& address_file,
        std::string const& token)
    {
        if (token.empty())
        {
            throw std::invalid_argument(
                hpx::util::format("{} is not set", token_variable));
        }

        // the tasks use the network until they end, and are waited for below
        asio::io_context network(1);
        hpx::experimental::task_group tasks;

        ::mcp::Server server("accretix", "1.0.0");
        add_tools(server, tasks, provider);

        // listens from here on
        ::mcp::StreamableHttpSessionManager endpoint(
            network.get_executor(), "127.0.0.1", 0, server);
        endpoint.set_bearer_token_validator([&token](std::string_view given) {
            return given.size() == token.size() &&
                CRYPTO_memcmp(given.data(), token.data(), token.size()) == 0;
        });

        // a copy of the descriptor, as Asio closes its own
        asio::posix::stream_descriptor input(
            network, ::fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0));

        // The first error of any part, or the end of the input, ends all
        std::exception_ptr error;
        auto const end = [&](std::exception_ptr const& e) {
            if (!error)
                error = e;
            boost::system::error_code ignored;
            input.close(ignored);
            endpoint.close();
        };
        asio::co_spawn(network, endpoint.listen(), end);
        asio::co_spawn(network, wait_for_end(input), end);

        write_file(address_file,
            hpx::util::format("http://127.0.0.1:{}/mcp", endpoint.port()));

        // Ends once nothing is left to do: no connection, and no call without
        // its result
        hpx::future<void> served =
            hpx::run_as_os_thread([&] { network.run(); });
        served.wait();
        tasks.wait();
        served.get();
        if (error)
            std::rethrow_exception(error);
    }
}    // namespace agents::mcp
