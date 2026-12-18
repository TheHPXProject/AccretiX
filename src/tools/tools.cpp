//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

#include "tools/tools.hpp"

#include "tools/simulation.hpp"

#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace agents {

    namespace {

        // The rods that the agent has simulated, in the order of their numbers.
        // They are found in the conversation, so that the agent needs no other
        // state, and can continue on another locality.
        std::vector<rod> get_rods(conversation const& c)
        {
            std::vector<rod> rods;
            for (step const& s : c.steps)
            {
                if (s.call.name == "run_simulation" && s.error.empty())
                {
                    auto const& a = s.call.arguments;
                    rods.push_back(rod{a[0], a[1], a[2]});
                }
            }
            return rods;
        }

        // Models give all arguments as numbers. Is this one a valid index?
        bool is_index(double const value, std::size_t const size)
        {
            return value >= 0 && value < static_cast<double>(size) &&
                value == std::floor(value);
        }
    }    // namespace

    step run_tool(conversation const& c, tool_call call)
    {
        step s;
        s.call = std::move(call);

        // not a number or infinite: no tool can use that
        auto const& a = s.call.arguments;
        for (double const value : a)
        {
            if (!std::isfinite(value))
                s.error = "an argument is not a number";
        }
        if (!s.error.empty())
            return s;

        if (s.call.name == "run_simulation" && a.size() == 3)
        {
            // Nothing is calculated yet, the rod only gets a number. The same
            // rod always gives the same temperatures, so read_value can
            // calculate them when they are needed.
            s.result = static_cast<double>(get_rods(c).size());
        }
        else if (s.call.name == "read_value" && a.size() == 3)
        {
            auto const rods = get_rods(c);
            if (!is_index(a[0], rods.size()))
                s.error = "there is no such result";
            else if (!is_index(a[1], temperatures::points))
                s.error = "there is no such point";
            else if (!is_index(a[2], temperatures::steps + 1))
                s.error = "there is no such step";
            else
            {
                auto const u = simulate(rods[static_cast<std::size_t>(a[0])]);
                s.result = u(static_cast<std::size_t>(a[1]),
                    static_cast<std::size_t>(a[2]));
            }
        }
        else if (s.call.name == "find_step" && a.size() == 3)
        {
            // The first step at which the point has reached the temperature,
            // from below or from above. A model can't search for it well by
            // reading values one by one.
            auto const rods = get_rods(c);
            if (!is_index(a[0], rods.size()))
                s.error = "there is no such result";
            else if (!is_index(a[1], temperatures::points))
                s.error = "there is no such point";
            else
            {
                auto const u = simulate(rods[static_cast<std::size_t>(a[0])]);
                auto const point = static_cast<std::size_t>(a[1]);
                bool const rising = u(point, 0) <= a[2];

                s.error = "the point doesn't reach this temperature";
                for (std::size_t n = 0; n <= temperatures::steps; ++n)
                {
                    if (rising ? u(point, n) >= a[2] : u(point, n) <= a[2])
                    {
                        s.result = static_cast<double>(n);
                        s.error.clear();
                        break;
                    }
                }
            }
        }
        else if (s.call.name == "answer" && a.size() == 1)
        {
            s.result = a[0];
        }
        else
        {
            s.error = "there is no tool " + s.call.name +
                " with this number "
                "of arguments";
        }
        return s;
    }
}    // namespace agents
