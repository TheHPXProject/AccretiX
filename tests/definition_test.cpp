//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The definitions of the agents: they are complete, an agent is only continued
// with the name and the version that it was created with, and a wrong call of a
// tool gives an error that the model can read.

#include <hpx/hpx.hpp>
#include <hpx/hpx_main.hpp>
#include <hpx/modules/testing.hpp>

#include "agents/agent_factory.hpp"
#include "agents/conversation.hpp"
#include "agents/definition.hpp"
#include "agents/heat_agents.hpp"
#include "agents/router.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

    void test_definitions()
    {
        std::set<std::string> names;
        for (agents::definition const* d : agents::all_definitions())
        {
            HPX_TEST(names.insert(d->name).second);
            HPX_TEST_LT(0u, d->version);
            HPX_TEST(!std::string(d->description).empty());
            HPX_TEST(!std::string(d->instructions).empty());

            // without it, an agent could never end
            HPX_TEST(d->find_tool("answer") != nullptr);
            HPX_TEST(d->find_tool("no_such_tool") == nullptr);

            std::set<std::string> tools;
            for (agents::tool const& t : d->tools)
            {
                HPX_TEST(tools.insert(t.name).second);
                HPX_TEST(t.run != nullptr);
            }
        }
    }

    // The kinds of the plugin library accretix_heat are all found, in the
    // order of their plugin names, each with its factory. Without this, the
    // tests that go through all_definitions() would pass with no kinds at all.
    void test_plugins()
    {
        auto const& all = agents::all_definitions();
        std::vector<std::string> names;
        std::transform(all.begin(), all.end(), std::back_inserter(names),
            [](agents::definition const* d) { return std::string(d->name); });
        HPX_TEST(
            names == std::vector<std::string>({"coordinator", "plate", "rod"}));

        // the definitions the plugins give are those of the library itself,
        // which this test links
        for (agents::definition const* d : {&agents::coordinator_definition(),
                 &agents::plate_definition(), &agents::rod_definition()})
        {
            HPX_TEST(agents::find_definition(d->name) == d);
            HPX_TEST(
                &agents::get_agent_factory(d->kind()).get_definition() == d);
        }

        // the router has a definition, but no agents are created for it
        bool refused = false;
        try
        {
            agents::get_agent_factory(agents::router_definition().kind());
        }
        catch (std::runtime_error const&)
        {
            refused = true;
        }
        HPX_TEST(refused);
    }

    // true if this program refuses to continue an agent of this kind
    bool is_refused(agents::agent_kind const& kind)
    {
        try
        {
            agents::get_definition(kind);
        }
        catch (std::runtime_error const&)
        {
            return true;
        }
        return false;
    }

    void test_versions()
    {
        for (agents::definition const* d : agents::all_definitions())
        {
            HPX_TEST(&agents::get_definition(d->kind()) == d);

            // neither an older nor a newer version is continued
            HPX_TEST(is_refused({d->name, d->version - 1}));
            HPX_TEST(is_refused({d->name, d->version + 1}));
        }
        HPX_TEST(is_refused({"no_such_agent", 1}));

        // a conversation without a kind
        HPX_TEST(is_refused(agents::conversation{}.kind));
    }

    // The kind stays with an agent that moves or is parked
    void test_serialization()
    {
        agents::conversation c;
        c.kind = {"rod", 7};
        c.question = "How warm is it?";
        c.steps.push_back({{"answer", {42}}, 42, {}, 3});

        std::vector<char> buffer;
        hpx::serialization::output_archive out(buffer);
        out << c;

        agents::conversation r;
        hpx::serialization::input_archive in(buffer);
        in >> r;

        HPX_TEST_EQ(r.kind.name, std::string("rod"));
        HPX_TEST_EQ(r.kind.version, 7u);
        HPX_TEST_EQ(r.question, c.question);
        HPX_TEST(r.is_done());
        HPX_TEST_EQ(r.answer(), 42.0);
    }

    void test_wrong_calls()
    {
        agents::definition const& rod = agents::rod_definition();
        agents::conversation const c{rod.kind(), "", {}};
        agents::services available;

        auto const error = [&](agents::tool_call const& call) {
            return agents::run_tool(rod, c, call, available).error;
        };

        HPX_TEST(error({"run_simulation", {1, 2, 3}}).empty());

        // no such tool, a wrong number of arguments, not a number
        HPX_TEST(!error({"no_such_tool", {}}).empty());
        HPX_TEST(!error({"run_simulation", {1, 2}}).empty());
        HPX_TEST(!error({"answer", {std::numeric_limits<double>::quiet_NaN()}})
                .empty());

        // there is no simulation yet to read from
        HPX_TEST(!error({"read_value", {0, 1, 2}}).empty());
    }

    // A tool can take texts next to numbers, each in the order of its parameters
    void test_texts()
    {
        agents::definition const d = {"test", 1, "", "",
            {{"ask", "",
                {{"question", "string", ""}, {"tries", "integer", ""},
                    {"hint", "string", ""}},
                "length", -1,
                [](agents::conversation const&, agents::step& s,
                    agents::services&) {
                    s.result = s.call.arguments[0] *
                        static_cast<double>(
                            s.call.texts[0].size() + s.call.texts[1].size());
                }}}};
        agents::conversation const c{d.kind(), "", {}};
        agents::services available;
        auto const run = [&](agents::tool_call const& call) {
            return agents::run_tool(d, c, call, available);
        };

        agents::step const s = run({"ask", {2}, {"abc", "de"}});
        HPX_TEST(s.error.empty());
        HPX_TEST_EQ(s.result, 10.0);

        // a text less, a number less, an empty text
        HPX_TEST(!run({"ask", {2}, {"abc"}}).error.empty());
        HPX_TEST(!run({"ask", {}, {"abc", "de"}}).error.empty());
        HPX_TEST(!run({"ask", {2}, {"abc", ""}}).error.empty());

        // a text for a tool that takes none
        HPX_TEST(!agents::run_tool(
            agents::rod_definition(), c, {"answer", {42}, {"abc"}}, available)
                .error.empty());

        // the texts are sent with an agent
        agents::conversation const sent{d.kind(), "", {s}};
        std::vector<char> buffer;
        hpx::serialization::output_archive out(buffer);
        out << sent;

        agents::conversation received;
        hpx::serialization::input_archive in(buffer);
        in >> received;
        HPX_TEST(received.steps.at(0).call.texts == s.call.texts);
    }

    // The model decides which kind of agent a question is for
    void test_routing()
    {
        agents::definition const& router = agents::router_definition();
        HPX_TEST(&agents::get_definition(router.kind()) == &router);

        // it is no kind of agent that a question can be given to
        HPX_TEST(agents::find_definition(router.name) == nullptr);
        HPX_TEST_EQ(router.tools.size(), agents::all_definitions().size());

        // Gives these calls one after the other, the last one again and again
        auto const decide = [](std::vector<agents::tool_call> const& calls) {
            return agents::route("How warm is it?",
                [&calls, n = std::size_t(0)](
                    agents::conversation const& c) mutable {
                    HPX_TEST_EQ(c.steps.size(), n);
                    HPX_TEST_EQ(c.question, std::string("How warm is it?"));
                    return calls[(std::min) (n++, calls.size() - 1)];
                });
        };

        for (agents::definition const* d : agents::all_definitions())
        {
            agents::tool_call const right{
                "ask_" + std::string(d->name) + "_agent", {}};
            auto const at_once = decide({right});
            HPX_TEST(agents::get_decision(at_once) == d);
            HPX_TEST_EQ(at_once.steps.size(), std::size_t(1));

            // an unknown name and a reply without a call, then a valid one:
            // the model sees the errors
            auto const later = decide({{"ask_no_agent", {}}, {}, right});
            HPX_TEST(agents::get_decision(later) == d);
            HPX_TEST_EQ(later.steps.size(), std::size_t(3));
            HPX_TEST(!later.steps[0].error.empty());
            HPX_TEST(!later.steps[1].error.empty());
        }

        // never a valid one: no kind is chosen silently
        auto const never = decide({{"answer", {42}}});
        HPX_TEST(agents::get_decision(never) == nullptr);
        HPX_TEST_EQ(never.steps.size(), std::size_t(3));
        HPX_TEST(agents::get_decision(agents::conversation{}) == nullptr);
    }
}    // namespace

int main()
{
    test_plugins();
    test_definitions();
    test_versions();
    test_serialization();
    test_wrong_calls();
    test_texts();
    test_routing();
    return hpx::util::report_errors();
}
