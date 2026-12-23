//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The tools of the plate: the script answers all questions of plate.txt right on
// the CPUs, and those with small plates on a Tensix core (in ttsim) too, with
// the same answers. Wrong calls give an error text.
//
//   plate_tools_test --ttsim=<libttsim_bh.so> --questions=<plate.txt>

#include <hpx/init.hpp>
#include <hpx/modules/async_tensix.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/definition.hpp"
#include "agents/heat_agents.hpp"
#include "model/plate_script.hpp"
#include "tensix/setup.hpp"
#include "tools/tools.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace agents;
namespace htx = hpx::tensix::experimental;

namespace {

    // whether the simulations have to run on a Tensix core
    bool force = false;
}    // namespace

// For the program this is in setup.cpp, and set by --tensix.
bool agents::tensix::force_tensix()
{
    return force;
}

namespace {

    // what the agent does with a call of the model
    step run(conversation const& c, tool_call const& call)
    {
        services available;
        return run_tool(plate_definition(), c, call, available);
    }

    struct task
    {
        std::string question;
        double answer;
        double accepted_error;
    };

    std::vector<task> read_tasks(std::string const& file)
    {
        std::vector<task> tasks;
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);)
        {
            if (line.empty() || line[0] == '#')
                continue;
            std::size_t const a = line.find('|');
            std::size_t const b = line.find('|', a + 1);
            tasks.push_back({line.substr(0, a), std::stod(line.substr(a + 1)),
                std::stod(line.substr(b + 1))});
        }
        return tasks;
    }

    // what an agent does
    conversation answer(std::string const& question, bool const force_tensix)
    {
        force = force_tensix;
        conversation c{plate_definition().kind(), question, {}};
        while (!c.is_done() && c.steps.size() < 10)
        {
            c.steps.push_back(run(c, choose_next_plate_call(c)));
            HPX_TEST_EQ(c.steps.back().error, std::string());
        }
        HPX_TEST(c.is_done());
        return c;
    }

    bool uses(conversation const& c, kernel_side const side)
    {
        return std::any_of(c.steps.begin(), c.steps.end(),
            [&](step const& s) { return s.kernel == side; });
    }

    // without a pool, so on the CPUs
    void test_cpus(std::vector<task> const& tasks)
    {
        HPX_TEST_EQ(tasks.size(), 24u);
        for (task const& t : tasks)
        {
            conversation const c = answer(t.question, false);
            HPX_TEST_LTE(std::abs(c.answer() - t.answer), t.accepted_error);
            HPX_TEST(uses(c, kernel_side::cpus));
            HPX_TEST(!uses(c, kernel_side::tensix));
        }
    }

    void test_tensix(std::vector<task> const& tasks)
    {
        std::size_t small = 0;
        for (task const& t : tasks)
        {
            if (t.question.find("has 16 x 16 points") == std::string::npos)
                continue;
            ++small;
            conversation const c = answer(t.question, true);
            HPX_TEST_LTE(std::abs(c.answer() - t.answer), t.accepted_error);
            HPX_TEST_EQ(c.answer(), answer(t.question, false).answer());
            HPX_TEST(uses(c, kernel_side::tensix));
            HPX_TEST(!uses(c, kernel_side::cpus));
        }
        HPX_TEST_LTE(3u, small);
    }

    void test_errors()
    {
        conversation c{plate_definition().kind(), "", {}};
        auto const error = [&](tool_call const& call) {
            return run(c, call).error;
        };

        // the size
        for (double const points : {0.0, 7.0, 129.0, 16.5, -16.0, 1e30})
        {
            HPX_TEST_NEQ(
                error({"run_simulation", {1, 2, 3, 4, 5, points}}).find("8 to"),
                std::string::npos);
        }
        // a wrong call isn't a result
        c.steps.push_back(run(c, {"run_simulation", {1, 2, 3, 4, 5, 7}}));
        HPX_TEST_EQ(error({"read_value", {0, 1, 1, 1}}),
            std::string("there is no such result"));

        c.steps.push_back(run(c, {"run_simulation", {100, 0, 0, 0, 20, 8}}));
        HPX_TEST_EQ(c.steps.back().error, std::string());
        HPX_TEST_EQ(c.steps.back().result, 0.0);
        HPX_TEST_EQ(error({"read_value", {0, 0, 7, 10000}}), std::string());

        std::string const no_point = "there is no such point";
        HPX_TEST_EQ(error({"read_value", {0, 8, 1, 1}}), no_point);
        HPX_TEST_EQ(error({"read_value", {0, 1, 8, 1}}), no_point);
        HPX_TEST_EQ(error({"find_step", {0, 1, -1, 1}}), no_point);
        HPX_TEST_EQ(error({"read_value", {0, 1, 1, 10001}}),
            std::string("there is no such step"));
        HPX_TEST_EQ(error({"find_step", {0, 3, 3, 1000}}),
            std::string("the point doesn't reach this temperature"));
        HPX_TEST_EQ(error({"find_step",
                        {0, 3, 3, std::numeric_limits<double>::quiet_NaN()}}),
            std::string("an argument is not a number"));

        // the wrong number of arguments, also those of the rod's tools
        for (tool_call const& call : {tool_call{"run_simulation", {100, 0, 20}},
                 tool_call{"read_value", {0, 1, 1}}, tool_call{"answer", {}},
                 tool_call{"nothing", {}}})
        {
            HPX_TEST_NEQ(
                error(call).find("there is no tool"), std::string::npos);
        }
    }
}    // namespace

int hpx_main(hpx::program_options::variables_map& vm)
{
    auto const tasks = read_tasks(vm["questions"].as<std::string>());
    test_cpus(tasks);
    test_errors();
    {
        htx::pool_options options;
        options.where = htx::pool_options::kind::ttsim;
        options.ttsim_library = vm["ttsim"].as<std::string>();
        options.share = {{1, 2}};
        htx::set_local_pool(std::make_shared<htx::core_pool>(options));
        test_tensix(tasks);
        htx::set_local_pool(nullptr);
    }
    return hpx::local::finalize();
}

int main(int argc, char* argv[])
{
    using hpx::program_options::value;
    hpx::program_options::options_description desc("plate_tools_test");
    desc.add_options()("ttsim", value<std::string>()->required(),
        "libttsim_bh.so")("questions", value<std::string>()->required(),
        "the file with the questions");

    hpx::local::init_params params;
    params.desc_cmdline = desc;
    HPX_TEST_EQ(hpx::local::init(hpx_main, argc, argv, params), 0);
    return hpx::util::report_errors();
}
