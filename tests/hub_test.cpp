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
#include "agents/heat_agents.hpp"
#include "agents/hub.hpp"
#include "model/model.hpp"

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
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

    // Runs on another locality, and stands for an agent that asks the hub
    bool ask_from_here(hpx::id_type const& hub)
    {
        return is_right(agents::hub(hub).ask(question).get());
    }
}    // namespace

HPX_PLAIN_ACTION(ask_from_here, ask_from_here_action)

namespace {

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
        options.agents = 3;
        options.move_every = 2;
        agents::hub const hub = agents::create_hub(new_model(100), options);
        agents::agent_kind const kind = agents::rod_definition().kind();

        std::vector<hpx::future<std::size_t>> clients;
        for (std::size_t i = 0; i != 8; ++i)
        {
            clients.push_back(hpx::async([hub, kind]() {
                std::size_t n = 0;
                for (std::size_t q = 0; q != 5; ++q)
                    n += is_right(hub.ask(question, kind).get()) ? 1 : 0;
                return n;
            }));
        }
        for (auto& c : clients)
            HPX_TEST_EQ(c.get(), std::size_t(5));
        hub.finish().get();
    }

    // The kind of the agent comes with the question, or the model decides
    void test_kinds()
    {
        agents::hub const hub =
            agents::create_hub(new_model(), agents::hub_options{});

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
        hub.finish().get();
    }

    // finish() waits for the answers, but not for whoever holds the futures,
    // and no question is taken after it.
    void test_finish()
    {
        agents::hub_options options;
        options.agents = 2;
        agents::model const m = new_model(1000);
        agents::hub const hub = agents::create_hub(m, options);
        agents::agent_kind const kind = agents::rod_definition().kind();

        std::vector<hpx::future<agents::outcome>> held;
        for (std::size_t i = 0; i != 4; ++i)
        {
            held.push_back(hub.ask(question, kind));
            // nobody waits for this one
            hub.ask(question, kind);
        }

        // The questions may still be on their way to the hub, which takes none
        // after finish(). So wait until each has made all its requests to the
        // model: the simulation, the value, and the answer.
        while (m.get_requests() != 8 * 3)
            hpx::this_thread::yield();
        hub.finish().get();

        for (auto& f : held)
            HPX_TEST(is_right(f.get()));

        HPX_TEST_THROW(hub.ask(question, kind).get(), hpx::exception);
        hub.finish().get();    // does nothing more
    }

    // A question of a coordinator is asked only once while the coordinator's
    // own question is open
    void test_keys()
    {
        agents::model const m = new_model(20000);    // 20 ms for each request
        agents::hub const hub = agents::create_hub(m, agents::hub_options{});
        agents::agent_kind const kind = agents::rod_definition().kind();

        // Stands for the coordinator's question: a search with many steps
        hpx::future<agents::outcome> owner = hub.ask(rod +
                "After how many steps does the middle reach 20 "
                "degrees?",
            kind);

        // The hub numbers the questions from 1, in the order they reach it.
        // The asks are actions, which may overtake each other, so wait until
        // the owner has its number: it has one once its agent has asked the
        // model.
        while (m.get_requests() == 0)
            hpx::this_thread::sleep_for(std::chrono::milliseconds(1));
        agents::question_key const key{1, "ask_rod_agent: point 10"};
        hpx::future<agents::outcome> first = hub.ask(question, kind, key);
        hpx::future<agents::outcome> again = hub.ask(question, kind, key);
        agents::outcome const a = first.get();
        agents::outcome const b = again.get();
        HPX_TEST(is_right(a) && is_right(b));
        HPX_TEST_EQ(a.history.number, b.history.number);

        // Asked once: the owner is still open
        HPX_TEST(!owner.is_ready());
        HPX_TEST_EQ(hub.ask(question, kind, key).get().history.number,
            a.history.number);

        // Once the owner has its answer, the key is forgotten
        agents::outcome const o = owner.get();
        HPX_TEST_EQ(o.history.number, std::uint64_t(1));
        HPX_TEST(o.history.is_done());
        HPX_TEST_NEQ(hub.ask(question, kind, key).get().history.number,
            a.history.number);

        // A key of an owner that isn't open is ignored
        agents::question_key const unknown{1000, "anything"};
        HPX_TEST_NEQ(hub.ask(question, kind, unknown).get().history.number,
            hub.ask(question, kind, unknown).get().history.number);

        hub.finish().get();
    }

    // Questions numbered by whoever asks keep their numbers; the hub numbers
    // the others after them
    void test_numbered()
    {
        agents::hub_options options;
        options.numbered = 3;
        agents::model const m = new_model(20000);    // 20 ms for each request
        agents::hub const hub = agents::create_hub(m, options);
        agents::agent_kind const kind = agents::rod_definition().kind();

        // A search with many steps, open once its agent has asked the model
        // (as the owner in test_keys)
        hpx::future<agents::outcome> third = hub.ask(rod +
                "After how many steps does the middle reach 20 "
                "degrees?",
            kind, {}, 3);
        while (m.get_requests() == 0)
            hpx::this_thread::sleep_for(std::chrono::milliseconds(1));

        // The number of an open question, or not one of the numbered ones
        HPX_TEST_THROW(hub.ask(question, kind, {}, 3).get(), hpx::exception);
        HPX_TEST_THROW(hub.ask(question, kind, {}, 4).get(), hpx::exception);

        agents::outcome const unnumbered = hub.ask(question, kind).get();
        HPX_TEST(is_right(unnumbered));
        HPX_TEST_EQ(unnumbered.history.number, std::uint64_t(4));

        agents::outcome const t = third.get();
        HPX_TEST(t.history.is_done());
        HPX_TEST_EQ(t.history.number, std::uint64_t(3));

        // A numbered conversation is asked once on each hub, also once it
        // has ended
        HPX_TEST_THROW(hub.ask(question, kind, {}, 3).get(), hpx::exception);
        HPX_TEST_EQ(hub.ask(question, kind, {}, 1).get().history.number,
            std::uint64_t(1));

        hub.finish().get();

        // All numbers are numbered ones: none is left for the hub
        agents::hub_options all;
        all.numbered = std::numeric_limits<std::uint64_t>::max();
        agents::hub const full = agents::create_hub(m, all);
        try
        {
            full.ask(question, kind).get();
            HPX_TEST(false);
        }
        catch (hpx::exception const& e)
        {
            HPX_TEST(agents::is_refused_question(e));
        }
        full.finish().get();
    }

    // A kind that the hub doesn't know is an error of the one who asks
    void test_wrong_kind()
    {
        agents::hub const hub =
            agents::create_hub(new_model(), agents::hub_options{});
        HPX_TEST_THROW(hub.ask(question, agents::agent_kind{"pipe", 1}).get(),
            hpx::exception);
        agents::agent_kind other_version = agents::rod_definition().kind();
        ++other_version.version;
        HPX_TEST_THROW(hub.ask(question, other_version).get(), hpx::exception);
        HPX_TEST(is_right(hub.ask(question).get()));
        hub.finish().get();
    }

    // The future can live longer than the hub
    void test_destroyed()
    {
        agents::hub hub =
            agents::create_hub(new_model(1000), agents::hub_options{});
        hpx::future<agents::outcome> f =
            hub.ask(question, agents::rod_definition().kind());
        hub = agents::hub();
        HPX_TEST(is_right(f.get()));
    }

    // Asks the hub from another locality
    void test_remote()
    {
        agents::hub const hub =
            agents::create_hub(new_model(), agents::hub_options{});
        for (hpx::id_type const& where : hpx::find_remote_localities())
        {
            hpx::future<bool> f =
                hpx::async(ask_from_here_action(), where, hub.get_id());
            HPX_TEST(f.get());
        }
        hub.finish().get();
    }
}    // namespace

int main()
{
    test_clients();
    test_kinds();
    test_finish();
    test_keys();
    test_numbered();
    test_wrong_kind();
    test_destroyed();
    test_remote();

    // Every hub releases its agents: no name of one is left
    HPX_TEST_EQ(agents::count_agent_names(), std::size_t(0));
    return hpx::util::report_errors();
}
