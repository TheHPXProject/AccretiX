//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// What all agents have in common (agent_base.hpp), with an agent for the rod and
// the scripted model: an agent can be saved through the base class at any time,
// and one created from that gives the same answer. A stopped agent does no more
// steps, but still has its state.

#include <hpx/hpx.hpp>
#include <hpx/hpx_main.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/agent.hpp"
#include "agents/agent_base.hpp"
#include "agents/conversation.hpp"
#include "agents/definition.hpp"
#include "agents/heat_agents.hpp"
#include "model/model.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>

namespace {

    agents::conversation new_conversation()
    {
        // the script needs about ten steps for this kind of question
        return {agents::rod_definition().kind(),
            "The left end has 90 degrees, the right end 0, and the rest starts "
            "at 0. After how many steps does the middle reach 20 degrees?",
            {}};
    }

    agents::agent new_agent(agents::model const& m)
    {
        return hpx::new_<agents::agent>(
            hpx::find_here(), new_conversation(), m.get_id());
    }

    double finish(agents::agent const& a)
    {
        agents::conversation c;
        for (int i = 0; i != 50 && !c.is_done(); ++i)
            c = a.do_step().get();
        HPX_TEST(c.is_done());
        return c.is_done() ? c.answer() : -1;
    }

    template <typename F>
    bool throws(F&& f)
    {
        try
        {
            f();
        }
        catch (std::exception const&)
        {
            return true;
        }
        return false;
    }

    // An agent saved after any number of steps, and lost then
    void test_save(agents::model const& m)
    {
        double const expected = finish(new_agent(m));

        for (std::size_t steps = 0; steps != 6; ++steps)
        {
            agents::saved_state s;
            {
                agents::agent const a = new_agent(m);
                for (std::size_t i = 0; i != steps; ++i)
                    a.do_step().get();

                // through the base class, without knowing what it is
                s = agents::agent_base(a.get_id()).save().get();
            }

            HPX_TEST_EQ(s.kind.name, std::string("rod"));
            HPX_TEST_EQ(s.kind.version, agents::rod_definition().version);
            HPX_TEST_EQ(
                agents::from_saved_state<agents::conversation>(s).steps.size(),
                steps);

            agents::agent const again = agents::restore_agent(s, m.get_id());
            HPX_TEST_EQ(finish(again), expected);
        }
    }

    // A state of another version isn't even read
    void test_other_version(agents::model const& m)
    {
        agents::saved_state s =
            agents::agent_base(new_agent(m).get_id()).save().get();
        ++s.kind.version;
        s.data.clear();
        HPX_TEST(throws([&] { agents::restore_agent(s, m.get_id()).get(); }));
    }

    // Saving doesn't wait for a step, stopping does
    void test_while_working()
    {
        // a model that thinks for 200 ms
        agents::model const slow = hpx::new_<agents::model>(
            hpx::find_here(), std::size_t(1), std::int64_t(200000));
        agents::agent const a = new_agent(slow);
        agents::agent_base const base(a.get_id());

        hpx::future<agents::conversation> step = a.do_step();
        hpx::this_thread::sleep_for(std::chrono::milliseconds(50));

        agents::saved_state const s = base.save().get();
        HPX_TEST(!step.is_ready());
        HPX_TEST(
            agents::from_saved_state<agents::conversation>(s).steps.empty());

        base.stop().get();
        HPX_TEST_EQ(step.get().steps.size(), std::size_t(1));

        // no more steps, but the state is there
        HPX_TEST(throws([&] { a.do_step().get(); }));
        HPX_TEST_EQ(
            agents::from_saved_state<agents::conversation>(base.save().get())
                .steps.size(),
            std::size_t(1));
    }

    // The same with an agent that has moved to another locality. A stopped
    // agent works again once it has moved.
    void test_moved(agents::model const& m, hpx::id_type const& there)
    {
        double const expected = finish(new_agent(m));

        agents::agent const a = new_agent(m);
        a.do_step().get();
        agents::agent_base const base(a.get_id());
        base.stop().get();

        hpx::components::migrate<agents::server::agent>(a.get_id(), there)
            .get();
        agents::conversation const c = a.do_step().get();
        HPX_TEST_EQ(c.steps.size(), std::size_t(2));
        HPX_TEST_EQ(c.steps.back().locality,
            hpx::naming::get_locality_id_from_id(there));

        agents::saved_state const s = base.save().get();
        base.stop().get();
        HPX_TEST(throws([&] { a.do_step().get(); }));

        agents::agent const again = agents::restore_agent(s, m.get_id());
        HPX_TEST_EQ(finish(again), expected);
    }
}    // namespace

int main()
{
    agents::model const m = hpx::new_<agents::model>(
        hpx::find_here(), std::size_t(4), std::int64_t(0));

    test_save(m);
    test_other_version(m);
    test_while_working();
    for (hpx::id_type const& there : hpx::find_remote_localities())
        test_moved(m, there);
    return hpx::util::report_errors();
}
