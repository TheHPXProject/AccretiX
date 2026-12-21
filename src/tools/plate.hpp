//  Copyright (c) 2026 TheHPXProject
//
//  SPDX-License-Identifier: BSL-1.0
//  Distributed under the Boost Software License, Version 1.0. (See accompanying
//  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

// The second simulation that the agents explore: a heated square plate. Its four
// edges keep their temperatures, and the heat spreads between them from step to
// step.
//
// Each step is one hpx::for_each_n over all points. The same code runs on the
// CPUs and on a Tensix core, only the execution policy and the vector are
// others, and it gives the same bits (tests/tensix/plate_test.cpp checks it).

#pragma once

#include <hpx/algorithm.hpp>
#include <hpx/execution.hpp>
#include <hpx/modules/iterator_support.hpp>

#include "tools/plate_kernel.hpp"
#include "tools/simulation.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace agents {

    // The sizes that a model can choose, in points along each edge. The larger
    // one is 192 KB in the memory of a Tensix core, of 1.5 MB.
    inline constexpr std::uint32_t min_plate_points = 8;
    inline constexpr std::uint32_t max_plate_points = 128;

    // Enough for the largest plate to come close to its final temperatures
    inline constexpr std::uint32_t plate_steps = 10000;

    // What the result of a simulation depends on
    struct plate
    {
        float upper;    // the temperatures of the edges, at all steps
        float lower;    // the corners belong to the upper and the lower one
        float left;
        float right;
        float initial;           // of all other points, at step 0
        std::uint32_t points;    // along each edge
    };

    namespace detail {

        // all points of the plate, row by row, with one value for the points
        // of each edge and one for the others
        inline std::vector<float> make_plate(plate const& p)
        {
            std::size_t const n = p.points;
            std::vector<float> values(n * n, p.initial);
            for (std::size_t i = 0; i != n; ++i)
            {
                values[i * n] = p.left;
                values[i * n + n - 1] = p.right;
            }
            std::fill_n(values.begin(), n, p.upper);
            std::fill_n(
                values.end() - static_cast<std::ptrdiff_t>(n), n, p.lower);
            return values;
        }
    }    // namespace detail

    // Runs the simulation of a plate from step 0, and calls visit(step, u) with
    // the temperatures u of all points at each step, until visit returns true
    // or all steps are done. As simulate for a rod does, it always gives the
    // same result for the same plate.
    //
    // \param policy   where the steps run
    // \param make     makes a vector for that place of a std::vector<float>
    template <typename Policy, typename Make, typename Visit>
    void simulate(
        plate const& p, Policy const& policy, Make const& make, Visit&& visit)
    {
        // the method is stable up to 0.25
        constexpr float k = 0.25f;

        std::vector<float> const start = detail::make_plate(p);
        auto a = make(start);
        auto b = make(start);
        auto const factors =
            make(detail::make_plate({0.0f, 0.0f, 0.0f, 0.0f, k, p.points}));

        auto const n = static_cast<std::ptrdiff_t>(p.points);
        auto* u = &a;
        auto* next = &b;
        for (std::uint32_t step = 0;; ++step)
        {
            if (visit(step, std::as_const(*u)) || step == plate_steps)
                return;

            // The rows between the upper and the lower edge, all as one loop.
            // It includes the points of the other two edges, whose factor is 0.
            auto const middle = std::as_const(*u).begin() + n;
            hpx::for_each_n(policy,
                hpx::util::zip_iterator(next->begin() + n, middle, middle - n,
                    middle + n, middle - 1, middle + 1, factors.begin() + n),
                n * (n - 2), heat_point{});
            std::swap(u, next);
        }
    }

    // How much a simulation has to calculate, see run_simulation
    constexpr std::uint64_t work_of(plate const& p, std::uint32_t const steps)
    {
        std::uint64_t const inner = p.points - 2;
        return inner * inner * steps;
    }

    ///////////////////////////////////////////////////////////////////////////
    // The simulations of the tools: for a policy and a make as above, their
    // results. Each has a number, for the statistics of where they ran.

    // The temperature of a point at a step
    struct plate_value_at
    {
        static constexpr std::uint32_t number = 1;

        plate p;
        std::uint32_t row;       // from the upper edge, less than p.points
        std::uint32_t column;    // from the left one
        std::uint32_t step;      // at most plate_steps

        template <typename Policy, typename Make>
        float operator()(Policy const& policy, Make const& make) const
        {
            float result = 0.0f;
            simulate(
                p, policy, make, [&](std::uint32_t const n, auto const& u) {
                    if (n != step)
                        return false;
                    result = u[std::size_t(row) * p.points + column];
                    return true;
                });
            return result;
        }

        std::uint64_t work() const
        {
            return work_of(p, step);
        }
    };

    // The first step at which a point has reached a temperature, from below or
    // from above
    struct plate_first_step
    {
        static constexpr std::uint32_t number = 2;

        plate p;
        std::uint32_t row;
        std::uint32_t column;
        float temperature;

        template <typename Policy, typename Make>
        found_step operator()(Policy const& policy, Make const& make) const
        {
            found_step result{0, 0};
            bool rising = false;
            simulate(
                p, policy, make, [&](std::uint32_t const n, auto const& u) {
                    float const value = u[std::size_t(row) * p.points + column];
                    if (n == 0)
                        rising = value <= temperature;
                    if (rising ? value >= temperature : value <= temperature)
                    {
                        result = {n, 1};
                        return true;
                    }
                    return false;
                });
            return result;
        }

        // at most: it isn't known before when the point reaches it
        std::uint64_t work() const
        {
            return work_of(p, plate_steps);
        }
    };

    // Runs one of them on the CPUs, on the thread that calls it
    template <typename Simulation>
    auto run_on_cpus(Simulation const& s)
    {
        return s(hpx::execution::unseq,
            [](std::vector<float> const& values) { return values; });
    }
}    // namespace agents
