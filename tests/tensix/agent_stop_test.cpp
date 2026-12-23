//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// An agent takes a Tensix core at its first call of a kernel, and gives it back
// when it is stopped: another agent can have the core then. In ttsim, with a
// pool of one core and the scripted model.

#include <hpx/hpx.hpp>
#include <hpx/hpx_init.hpp>
#include <hpx/modules/async_tensix.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/agent.hpp"
#include "agents/agent_base.hpp"
#include "agents/conversation.hpp"
#include "agents/definition.hpp"
#include "agents/heat_agents.hpp"
#include "model/model.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace htx = hpx::tensix::experimental;

namespace agents::tensix {

    // The tools ask this for each kernel. In place of the one of setup.cpp,
    // which looks at the options of the demonstrator: here, all kernels run on
    // the Tensix core, if the agent has one.
    bool force_tensix()
    {
        return true;
    }
}    // namespace agents::tensix

namespace {

    agents::agent new_agent(agents::model const& m)
    {
        // the script reads one value, so the second step runs a kernel
        agents::conversation c{agents::rod_definition().kind(),
            "The left end has 50 degrees, the right end 0, and the rest starts "
            "at 0. What is the temperature of point 10 after 200 steps?",
            {}};
        return hpx::new_<agents::agent>(
            hpx::find_here(), std::move(c), m.get_id());
    }

    // Simulates the rod and reads a value. Returns where the kernel ran.
    agents::kernel_side read_value(agents::agent const& a)
    {
        a.do_step().get();
        agents::conversation const c = a.do_step().get();
        HPX_TEST_EQ(c.steps.size(), std::size_t(2));
        HPX_TEST(c.steps.back().error.empty());
        return c.steps.back().kernel;
    }

    void test_stop(std::string const& ttsim)
    {
        htx::pool_options options;
        options.where = htx::pool_options::kind::ttsim;
        options.ttsim_library = ttsim;
        options.share = {{1, 2}};
        options.max_cores = 1;
        htx::set_local_pool(std::make_shared<htx::core_pool>(options));

        {
            agents::model const m = hpx::new_<agents::model>(
                hpx::find_here(), std::size_t(4), std::int64_t(0));

            agents::agent const first = new_agent(m);
            HPX_TEST(read_value(first) == agents::kernel_side::tensix);

            // the first agent has the only core
            agents::agent const second = new_agent(m);
            HPX_TEST(read_value(second) == agents::kernel_side::cpus);

            // The first agent still exists, but has given back the core
            agents::agent_base(first.get_id()).stop().get();
            agents::agent const third = new_agent(m);
            HPX_TEST(read_value(third) == agents::kernel_side::tensix);

            // and has nothing left to give back
            agents::agent_base(first.get_id()).stop().get();
            HPX_TEST_EQ(htx::get_local_pool()->counts().leases, std::size_t(2));
            HPX_TEST_EQ(
                htx::get_local_pool()->counts().retired, std::size_t(0));

            agents::agent_base(third.get_id()).stop().get();
        }

        // the pool stops its core here, on this HPX thread
        htx::set_local_pool(nullptr);
    }
}    // namespace

int hpx_main(hpx::program_options::variables_map& vm)
{
    test_stop(vm["ttsim"].as<std::string>());
    return hpx::finalize();
}

int main(int argc, char* argv[])
{
    hpx::program_options::options_description desc("agent_stop_test");
    // clang-format off
    desc.add_options()
        ("ttsim", hpx::program_options::value<std::string>()->required(),
         "libttsim_bh.so");
    // clang-format on

    hpx::init_params params;
    params.desc_cmdline = desc;
    HPX_TEST_EQ(hpx::init(hpx_main, argc, argv, params), 0);
    return hpx::util::report_errors();
}
