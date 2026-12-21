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

#include "agents/conversation.hpp"
#include "agents/definition.hpp"

#include <cstddef>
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
        agents::kernel_runner kernels;

        auto const error = [&](agents::tool_call const& call) {
            return agents::run_tool(rod, c, call, kernels).error;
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
}    // namespace

int main()
{
    test_definitions();
    test_versions();
    test_serialization();
    test_wrong_calls();
    return hpx::util::report_errors();
}
