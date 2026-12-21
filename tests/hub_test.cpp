//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// A hub that stays: questions come one by one, from several clients at the same
// time, and it ends in an orderly way. With the scripted model.

#include <hpx/hpx.hpp>
#include <hpx/hpx_main.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/definition.hpp"
#include "agents/hub.hpp"
#include "model/model.hpp"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

    // The same rod for all questions, whose answers are known
    // (see questions/heat.txt)
    std::string const rod =
        "The left end has 50 degrees, the right end 0, and the rest starts at "
        "0. ";
    std::string const question =
        rod + "What is the temperature of point 10 after 200 steps?";
    constexpr double right = 15.7614;

    bool is_right(agents::outcome const& o)
    {
        return o.history.is_done() &&
            std::abs(o.history.answer() - right) <= 0.01;
    }

    agents::model new_model(std::int64_t think_us = 0)
    {
        return hpx::new_<agents::model>(
            hpx::find_here(), std::size_t(4), think_us);
    }

    // Each client asks its next question once it has the last answer. There are
    // more clients than agents.
    void test_clients()
    {
        agents::hub_options options;
        options.kind = agents::rod_definition().kind();
        options.agents = 3;
        options.move_every = 2;
        agents::hub hub(new_model(100), options);

        std::vector<hpx::future<std::size_t>> clients;
        for (std::size_t i = 0; i != 8; ++i)
        {
            clients.push_back(hpx::async([&hub]() {
                std::size_t n = 0;
                for (std::size_t q = 0; q != 5; ++q)
                    n += is_right(hub.ask(question).get()) ? 1 : 0;
                return n;
            }));
        }
        for (auto& c : clients)
            HPX_TEST_EQ(c.get(), std::size_t(5));
        hub.finish();
    }

    // The kind of the agent comes with the question, or the model decides
    void test_kinds()
    {
        agents::hub hub(new_model(), agents::hub_options{});

        agents::agent_kind const rod_kind = agents::rod_definition().kind();
        agents::outcome const chosen = hub.ask(question, rod_kind).get();
        HPX_TEST(is_right(chosen));
        HPX_TEST(chosen.routing.steps.empty());

        agents::outcome const decided = hub.ask(question).get();
        HPX_TEST(is_right(decided));
        HPX_TEST(!decided.routing.steps.empty());
        HPX_TEST_EQ(decided.history.kind.name, rod_kind.name);

        // A question that nobody understands doesn't harm the next one
        agents::outcome const unknown = hub.ask("Hello?", rod_kind).get();
        HPX_TEST(!is_right(unknown));
        HPX_TEST(is_right(hub.ask(question).get()));
    }

    // finish() waits for the answers, but not for whoever holds the futures,
    // and no question is taken after it.
    void test_finish()
    {
        agents::hub_options options;
        options.kind = agents::rod_definition().kind();
        options.agents = 2;
        agents::model const m = new_model(1000);
        agents::hub hub(m, options);

        std::vector<hpx::future<agents::outcome>> held;
        for (std::size_t i = 0; i != 4; ++i)
        {
            held.push_back(hub.ask(question));
            hub.ask(question);    // nobody waits for this one
        }
        hub.finish();

        // All eight were answered, with three requests each: the simulation,
        // the value, and the answer
        HPX_TEST_EQ(m.get_requests(), std::size_t(8 * 3));
        for (auto& f : held)
            HPX_TEST(is_right(f.get()));

        HPX_TEST_THROW(hub.ask(question), hpx::exception);
        hub.finish();    // does nothing more
    }

    // The future can live longer than the hub
    void test_destroyed()
    {
        agents::hub_options options;
        options.kind = agents::rod_definition().kind();
        auto hub = std::make_unique<agents::hub>(new_model(1000), options);
        hpx::future<agents::outcome> f = hub->ask(question);
        hub.reset();
        HPX_TEST(is_right(f.get()));
    }
}    // namespace

int main()
{
    test_clients();
    test_kinds();
    test_finish();
    test_destroyed();
    return hpx::util::report_errors();
}
