//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The agent that asks others: with the scripted model it divides all questions
// of both.txt right, its agents give the right partial answers, and it makes the
// right answer of them. The hub is replaced by a function that runs the other
// agents here.
//
//   coordinator_test --questions=<both.txt>

#include <hpx/hpx.hpp>
#include <hpx/hpx_init.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/definition.hpp"
#include "agents/heat_agents.hpp"
#include "agents/router.hpp"
#include "agents/services.hpp"
#include "model/model.hpp"

#include <cmath>
#include <cstddef>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace agents;

namespace {

    struct task
    {
        std::string question;
        double answer = 0;
        double accepted_error = 0;
        double rod = 0;
        double plate = 0;
    };

    std::vector<task> read_tasks(std::string const& file)
    {
        std::vector<task> tasks;
        std::ifstream in(file);
        task next;
        for (std::string line; std::getline(in, line); /**/)
        {
            // the partial answers are in the comment before the question
            if (line[0] == '#')
            {
                std::istringstream(line.substr(1)) >> next.rod >> next.plate;
                continue;
            }
            std::size_t const a = line.find('|');
            std::size_t const b = line.find('|', a + 1);
            next.question = line.substr(0, a - 1);
            next.answer = std::stod(line.substr(a + 1));
            next.accepted_error = std::stod(line.substr(b + 1));
            tasks.push_back(next);
        }
        return tasks;
    }

    // what an agent does, with the scripted model
    conversation run(definition const& d, std::string const& question,
        services& available, std::size_t const max_steps = 30)
    {
        conversation c{d.kind(), question, {}};
        while (!c.is_done() && c.steps.size() != max_steps)
            c.steps.push_back(run_tool(d, c, choose_next_call(c), available));
        return c;
    }

    // what the hub does with a question of an agent
    hpx::future<std::optional<double>> ask(
        std::string const& question, agent_kind const& kind)
    {
        return hpx::async([question, kind]() -> std::optional<double> {
            services available;
            conversation const c =
                run(get_definition(kind), question, available);
            if (c.is_done())
                return c.answer();
            return std::nullopt;
        });
    }

    void test_questions(std::vector<task> const& tasks)
    {
        HPX_TEST_EQ(tasks.size(), std::size_t(12));
        for (task const& t : tasks)
        {
            // the model gives it to the coordinator
            conversation const routing = route(t.question, &choose_next_call);
            HPX_TEST(get_decision(routing) == &coordinator_definition());

            services available;
            available.ask = &ask;
            conversation const c =
                run(coordinator_definition(), t.question, available);
            HPX_TEST(c.is_done());
            if (!c.is_done())
                continue;
            HPX_TEST_LTE(std::abs(c.answer() - t.answer), t.accepted_error);

            // both agents were asked once
            HPX_TEST_EQ(c.steps.size(), std::size_t(3));
            HPX_TEST_EQ(c.steps[0].call.name, std::string("ask_rod_agent"));
            HPX_TEST_EQ(c.steps[1].call.name, std::string("ask_plate_agent"));
            HPX_TEST_LTE(std::abs(c.steps[0].result - t.rod), 0.01);
            HPX_TEST_LTE(std::abs(c.steps[1].result - t.plate), 0.01);
        }
    }

    void test_errors()
    {
        definition const& d = coordinator_definition();
        HPX_TEST(d.coordinates);
        HPX_TEST(!rod_definition().coordinates);

        conversation const c{d.kind(), "", {}};
        tool_call const call{"ask_rod_agent", {}, {"How warm is it?"}};

        // no hub
        services available;
        HPX_TEST(!run_tool(d, c, call, available).error.empty());

        // the other agent finds no answer: the model sees that
        available.ask = [](std::string const&, agent_kind const&) {
            return hpx::make_ready_future(std::optional<double>());
        };
        HPX_TEST(!run_tool(d, c, call, available).error.empty());

        // it was asked, but without a question
        HPX_TEST(!run_tool(d, c, {"ask_rod_agent", {}, {""}}, available)
                .error.empty());

        // the hub is lost: that isn't an error of the model
        available.ask = [](std::string const&, agent_kind const&) {
            return hpx::make_exceptional_future<std::optional<double>>(
                std::runtime_error("lost"));
        };
        HPX_TEST_THROW(run_tool(d, c, call, available), std::runtime_error);

        // it can't ask itself
        HPX_TEST(d.find_tool("ask_coordinator_agent") == nullptr);
    }
}    // namespace

int hpx_main(hpx::program_options::variables_map& vm)
{
    test_questions(read_tasks(vm["questions"].as<std::string>()));
    test_errors();
    return hpx::finalize();
}

int main(int argc, char* argv[])
{
    hpx::program_options::options_description desc("coordinator_test");
    desc.add_options()("questions",
        hpx::program_options::value<std::string>()->required(),
        "the file with the questions");

    hpx::init_params params;
    params.desc_cmdline = desc;
    HPX_TEST_EQ(hpx::init(argc, argv, params), 0);
    return hpx::util::report_errors();
}
