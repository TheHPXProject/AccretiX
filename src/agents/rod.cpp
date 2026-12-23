//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The agent that answers questions about a heated rod. Its simulation, and the
// kernels that run on the CPUs or on a Tensix core, are in simulation.hpp.

#include "agents/definition.hpp"
#include "agents/heat_agents.hpp"

#include "tools/simulation.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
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
                    // the simulation computes in float, see simulation.hpp
                    auto const& a = s.call.arguments;
                    rods.push_back(rod{static_cast<float>(a[0]),
                        static_cast<float>(a[1]), static_cast<float>(a[2])});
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

        // Nothing is calculated yet, the rod only gets a number. The same rod
        // always gives the same temperatures, so read_value can calculate them
        // when they are needed.
        void run_simulation(conversation const& c, step& s, services&)
        {
            s.result = static_cast<double>(get_rods(c).size());
        }

        void read_value(conversation const& c, step& s, services& available)
        {
            auto const& a = s.call.arguments;
            auto const rods = get_rods(c);
            if (!is_index(a[0], rods.size()))
                s.error = "there is no such result";
            else if (!is_index(a[1], rod_points))
                s.error = "there is no such point";
            else if (!is_index(a[2], rod_steps + 1))
                s.error = "there is no such step";
            else
            {
                value_at const kernel{rods[static_cast<std::size_t>(a[0])],
                    static_cast<std::uint32_t>(a[1]),
                    static_cast<std::uint32_t>(a[2])};
                s.result = available.kernels.run(kernel, s);
            }
        }

        // The first step at which the point has reached the temperature, from
        // below or from above. A model can't search for it well by reading
        // values one by one.
        void find_step(conversation const& c, step& s, services& available)
        {
            auto const& a = s.call.arguments;
            auto const rods = get_rods(c);
            if (!is_index(a[0], rods.size()))
                s.error = "there is no such result";
            else if (!is_index(a[1], rod_points))
                s.error = "there is no such point";
            else
            {
                first_step const kernel{rods[static_cast<std::size_t>(a[0])],
                    static_cast<std::uint32_t>(a[1]), static_cast<float>(a[2])};
                found_step const r = available.kernels.run(kernel, s);
                if (r.found)
                    s.result = static_cast<double>(r.step);
                else
                    s.error = "the point doesn't reach this temperature";
            }
        }
    }    // namespace

    // The texts stay the same from one model to the next, so that the results
    // of different models can be compared.
    definition const& rod_definition()
    {
        static definition const rod = {"rod", 1,
            "Answers questions about the temperatures along something long and "
            "thin, such as a rod, whose two ends, left and right, keep their "
            "temperature. A point has one number. How warm a point is after "
            "some steps, and when it reaches a temperature.",

            "You answer questions about a heated rod. Use one tool at a "
            "time. First run a simulation, then read values from its result, "
            "then call answer. Never guess a temperature.",

            {{"run_simulation",
                 "Simulates a heated rod with points 0 to 20. The two ends "
                 "keep their temperature. Returns the id of the result.",
                 {{"left", "number", "temperature of point 0"},
                     {"right", "number", "temperature of point 20"},
                     {"initial", "number",
                         "temperature of all other points at step 0"}},
                 "result", -1, &run_simulation},
                {"read_value",
                    "Reads the temperature of one point at one time step from "
                    "a result.",
                    {{"result", "integer", "id of the result"},
                        {"point", "integer", "0 to 20, the middle is 10"},
                        {"step", "integer", "time step, 0 to 2000"}},
                    "temperature", 2, &read_value},
                {"find_step",
                    "Finds the first time step at which one point of a result "
                    "reaches a temperature.",
                    {{"result", "integer", "id of the result"},
                        {"point", "integer", "0 to 20, the middle is 10"},
                        {"temperature", "number", "the temperature to reach"}},
                    "step", -1, &find_step},
                answer_tool()}};
        return rod;
    }
}    // namespace agents
