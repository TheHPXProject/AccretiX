//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The program: reads questions with known answers, lets the agents answer them,
// and compares. It is started on several localities with hpxrun.py. hpx_main
// runs only on the first one, the host; the others wait for agents.

#include <hpx/hpx_init.hpp>

#include "agents/hub.hpp"
#include "model/model.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

    // A line of the file: question | right answer | accepted error. The agents
    // only get the question.
    struct task
    {
        std::string question;
        double right;
        double error;
    };

    // Leaves out empty lines, and comments, which start with #
    std::vector<task> read_tasks(std::string const& name)
    {
        std::ifstream in(name);
        std::vector<task> tasks;
        for (std::string line; std::getline(in, line); /**/)
        {
            auto const second = line.rfind('|');
            auto const first = line.rfind('|', second - 1);
            if (line.empty() || line[0] == '#' || first == std::string::npos)
                continue;
            tasks.push_back(
                {line.substr(0, line.find_last_not_of(" |", first) + 1),
                    std::stod(line.substr(first + 1)),
                    std::stod(line.substr(second + 1))});
        }
        return tasks;
    }
}    // namespace

int hpx_main(hpx::program_options::variables_map& vm)
{
    auto const tasks = read_tasks(vm["questions"].as<std::string>());
    if (tasks.empty())
    {
        std::printf("no questions\n");
        hpx::finalize();
        return 1;
    }

    agents::hub_options options;
    options.agents = vm["agents"].as<std::size_t>();
    options.move_every = vm["move-every"].as<std::size_t>();
    options.park_every = vm["park-every"].as<std::size_t>();
    options.lose_every = vm["lose-every"].as<std::size_t>();

    // The model lives here, next to the hub. All agents share it: a language
    // model if a model file is given, otherwise the scripted replacement.
    std::string const model_file = vm["model-file"].as<std::string>();
    agents::model const m = model_file.empty() ?
        agents::model(hpx::new_<agents::server::model>(hpx::find_here(),
            vm["places"].as<std::size_t>(),
            vm["think-us"].as<std::int64_t>())) :
        agents::model(hpx::new_<agents::server::model>(hpx::find_here(),
            model_file, vm["places"].as<std::size_t>(),
            vm["model-threads"].as<int>(), vm["model-grammar"].as<bool>()));

    std::vector<std::string> questions;
    for (task const& t : tasks)
        questions.push_back(t.question);

    hpx::chrono::high_resolution_timer const timer;
    auto const outcomes = agents::answer_questions(questions, m, options);
    double const seconds = timer.elapsed();

    // Print the questions with the answers, and count.
    std::size_t right = 0, moved = 0, parked = 0, restored = 0;
    std::map<std::string, std::size_t> reasons;    // for lost agents
    std::map<std::uint32_t, std::size_t> steps;    // on each locality
    for (std::size_t i = 0; i != tasks.size(); ++i)
    {
        auto const& c = outcomes[i].history;
        bool const ok = c.is_done() &&
            std::abs(c.answer() - tasks[i].right) <= tasks[i].error;
        if (c.is_done())
        {
            std::printf("%s\n    %.2f%s\n", c.question.c_str(), c.answer(),
                ok ? "" : ", this is wrong");
        }
        else
        {
            std::printf("%s\n    no answer\n", c.question.c_str());
        }

        right += ok ? 1 : 0;
        moved += outcomes[i].moved;
        parked += outcomes[i].parked;
        restored += outcomes[i].restored;
        for (std::string const& reason : outcomes[i].reasons)
            ++reasons[reason];
        for (agents::step const& s : c.steps)
            ++steps[s.locality];
    }

    std::printf("%zu of %zu right, %zu requests to the model, %zu moves, %zu "
                "parked, %zu restored, %.3f s\nsteps on each locality:",
        right, tasks.size(), m.get_requests(), moved, parked, restored,
        seconds);
    for (auto const& [locality, n] : steps)
        std::printf(" %u: %zu", locality, n);
    std::printf("\n");
    for (auto const& [reason, n] : reasons)
        std::printf("lost %zu times: %s\n", n, reason.c_str());

    // 0 only if all answers are right, for the tests
    hpx::finalize();
    return right == tasks.size() ? 0 : 1;
}

int main(int argc, char* argv[])
{
    using namespace hpx::program_options;

    options_description desc("hpx-agents [options]");
    // clang-format off
    desc.add_options()
        ("questions", value<std::string>()->default_value("questions/heat.txt"),
         "file with a question, its answer and the accepted error in each line")
        ("agents", value<std::size_t>()->default_value(16),
         "number of agents that work at the same time")
        ("places", value<std::size_t>()->default_value(4),
         "number of requests the model works on at the same time")
        ("think-us", value<std::int64_t>()->default_value(1000),
         "time the scripted model thinks about a request, in microseconds")
        ("model-file", value<std::string>()->default_value(""),
         "a language model (GGUF) instead of the scripted one, needs a build "
         "with HPX_DEMO_WITH_LLAMA")
        ("model-threads", value<int>()->default_value(8),
         "the number of compute threads of the language model")
        ("model-grammar", value<bool>()->default_value(false),
         "whether the language model may only write valid calls of tools; "
         "it then can't write arithmetic into an argument, which it "
         "prefers for differences")
        ("move-every", value<std::size_t>()->default_value(0),
         "agents move to another locality after so many steps")
        ("park-every", value<std::size_t>()->default_value(0),
         "agents are stored and created again after so many steps")
        ("lose-every", value<std::size_t>()->default_value(0),
         "agents are lost after so many steps, to test that they continue");
    // clang-format on

    hpx::init_params params;
    params.desc_cmdline = desc;
    return hpx::init(argc, argv, params);
}
